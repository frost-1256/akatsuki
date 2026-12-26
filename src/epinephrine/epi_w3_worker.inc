// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - W-3 mailbox, in-flight ring and worker side (G0_GPU_SURVEY 9.21.96 / 9.21.97).
// Included by epi_wddm.cxx and by tools/smmu_test/w3_test.cxx. The includer provides EPI_WDDM, EPI_DMA_SUB,
// EPI_T / EPI_COUNT and three hooks:
//   EPI_W3_NOTIFY(W, Fence)      report DMA_COMPLETED for Fence and queue the DPC (serialized with the ISR only)
//   EPI_W3_SYNC(W, Fn, Ctx)      run Fn(Ctx) serialized with the ISR (DxgkCbSynchronizeExecution); NTSTATUS
//   EPI_W3_WAKE_WORKER(W)        wake the WDDM worker thread
//
// W-3b-2: up to EPI_W3_DEPTH jobs are in flight. The worker does the CPU work, publishes the job at Tail and goes on
// to the next submission without waiting. Jobs retire strictly in Seq order; every retire reports DMA_COMPLETED for
// the newest retired fence (dxgkrnl treats the earlier fences as complete). Retiring runs serialized with the ISR:
// in the ISR (EpiGpuIsr returned the fence page's Seq32), or inside EPI_W3_SYNC (owner Complete, drain, abort).
// Head moves only there and Tail only in the worker, so [Head, Tail) needs no lock at DIRQL.
// A drain retires everything in flight at once through the CPU engine; the CPU work is already done, so this is
// always correct. It runs on owner failure, mailbox Close, 1 s without progress, preemption and before any
// CPU-engine report (a CPU fence is never reported ahead of an in-flight one). A reset abandons the window unreported.

#define EPI_W3_DEPTH 8UL   // power of two
#define EPI_W3_TIMEOUT_100NS 10000000LL
struct EPI_W3_SLOT { EPI_W3_JOB Job; ULONGLONG SubmitAt; };
static KSPIN_LOCK g_W3Lock=0;
static BOOLEAN g_W3Open=FALSE, g_W3EverOpened=FALSE;
static BOOLEAN g_W3Failed=FALSE, g_W3NeedDrain=FALSE;   // under g_W3Lock: owner failure / Close seen
static EPI_W3_JOB g_W3FailJob={};
static EPI_W3_SLOT g_W3Ring[EPI_W3_DEPTH];
static volatile LONG g_W3Head=1, g_W3Tail=1;   // Seq of the oldest in-flight job / Seq of the next job
static LONG g_W3TakeSeq=1;                     // under g_W3Lock: next Seq the owner takes
static EPI_WDDM* volatile g_W3W=NULL;          // the worker's adapter while jobs can be in flight
static KEVENT g_W3Progress;                    // retire / failure / Close: wakes a worker waiting for room
static volatile LONG g_W3EventReady=0;
// Driver-load counters (ISR / worker, Interlocked), copied into WddmTrace v18 by EpiW3bCopy.
static struct { volatile LONG IrqFences,Dup,Unknown,LastIrqFence,InFlightMax,SumUs,MaxUs,LastRetired,Drained; } g_W3b={};

static __forceinline ULONG EpiW3Read(volatile LONG* p) { return (ULONG)InterlockedCompareExchange(p,0,0); }
static __forceinline VOID EpiW3Max(volatile LONG* p,LONG v)
{
    for (LONG old=*p; v>old; old=*p) { if (InterlockedCompareExchange(p,v,old)==old) { break; } }
}

// ---- retire (serialized with the ISR) ----
#define EPI_W3_BY_ISR   0   // EpiGpuIsr: fence page shows Seq F
#define EPI_W3_BY_OWNER 1   // owner Complete with FenceSeen == Seq F (W-3a style polling owner)
#define EPI_W3_BY_DRAIN 2   // everything in flight, reported through the CPU engine
#define EPI_W3_BY_ABORT 3   // everything in flight, not reported (reset, stop)
// Retires [Head, F] (By ISR/OWNER) or [Head, Tail) (DRAIN/ABORT). Returns the number of jobs retired.
static ULONG EpiW3Retire(ULONG F,ULONG By,ULONGLONG Now,ULONG GpuUs)
{
    EPI_WDDM* W=g_W3W;
    const ULONG t=EpiW3Read(&g_W3Tail);
    ULONG h=EpiW3Read(&g_W3Head), n=0;
    EPI_W3_SLOT* last=NULL;
    // A fence value at or beyond Tail was never published (corrupt page, stale trial): retire nothing.
    if (By<EPI_W3_BY_DRAIN && (LONG)(F-t)>=0) { return 0; }
    while (h!=t && (By>=EPI_W3_BY_DRAIN || (LONG)(F-h)>=0))
    {
        last=&g_W3Ring[h&(EPI_W3_DEPTH-1)];
        if (By!=EPI_W3_BY_ABORT && W!=NULL)
        {
            const ULONGLONG us=(Now>last->SubmitAt) ? (Now-last->SubmitAt+9)/10 : 0;   // 100 ns units, rounded up
            const LONG us32=(us>0x7FFFFFFFULL) ? 0x7FFFFFFF : (LONG)us;
            InterlockedExchangeAdd(&EPI_T(W,W3SumUs),us32); EpiW3Max(&EPI_T(W,W3MaxUs),us32);
            if (By==EPI_W3_BY_ISR) { InterlockedExchangeAdd(&g_W3b.SumUs,us32); EpiW3Max(&g_W3b.MaxUs,us32); }
        }
        ++h; ++n;
    }
    if (n==0) { return 0; }
    InterlockedExchange(&g_W3Head,(LONG)h);
    InterlockedExchange(&g_W3b.LastRetired,(LONG)(h-1));
    if (By==EPI_W3_BY_ABORT || W==NULL) { return n; }
    EPI_W3_JOB done=last->Job;
    done.Status=STATUS_SUCCESS;
    done.FenceSeen=(By==EPI_W3_BY_DRAIN) ? 0 : F;   // 0: not seen on the GPU, reported by the CPU engine
    done.GpuUs=(By==EPI_W3_BY_OWNER) ? GpuUs : 0;
    W->T.W3Last=done;
    EPI_W3_NOTIFY(W,done.SubmissionFenceId);
    for (ULONG i=0;i<n;++i)
    {
        if (By==EPI_W3_BY_DRAIN) { EPI_COUNT(W,W3Fallback); InterlockedIncrement(&g_W3b.Drained); }
        else { EPI_COUNT(W,W3Good); }
        if (By==EPI_W3_BY_ISR) { InterlockedIncrement(&g_W3b.IrqFences); }
    }
    if (By==EPI_W3_BY_ISR) { InterlockedExchange(&g_W3b.LastIrqFence,(LONG)done.SubmissionFenceId); }
    if (By==EPI_W3_BY_OWNER && GpuUs!=0)
    { InterlockedExchangeAdd(&EPI_T(W,W3GpuSumUs),(LONG)GpuUs); EpiW3Max(&EPI_T(W,W3GpuMaxUs),(LONG)GpuUs); }
    return n;
}

// DIRQL, from EpiWddmIsrRecord when EpiGpuIsr returned TRUE. Now = interrupt time at ISR entry.
static BOOLEAN EpiW3bIsr(_In_ const EPI_GPU_ISR_RESULT* R,ULONGLONG Now)
{
    if (EpiW3Retire(R->FenceSeq,EPI_W3_BY_ISR,Now,0)!=0) { return TRUE; }
    const ULONG last=EpiW3Read(&g_W3b.LastRetired);
    if (last!=0 && (LONG)(R->FenceSeq-last)<=0) { InterlockedIncrement(&g_W3b.Dup); }   // already retired
    else { InterlockedIncrement(&g_W3b.Unknown); }                                     // not published / trial
    return FALSE;
}

#define EPI_W3_EXPECT_RESET 0xFFFFFFFFUL   // with EPI_W3_BY_ABORT: also restart the window at Seq 1 (stop)
struct EPI_W3_SYNC_CTX { ULONG F, By, GpuUs, Expect; ULONGLONG Now; ULONG Retired; };
static BOOLEAN EpiW3RetireSync(PVOID Context)   // DIRQL inside EPI_W3_SYNC
{
    EPI_W3_SYNC_CTX* x=static_cast<EPI_W3_SYNC_CTX*>(Context);
    if (x->Expect==EPI_W3_EXPECT_RESET)
    {
        // Stop: no ISR runs while this executes, so the window and the adapter pointer change together.
        x->Retired=EpiW3Retire(0,EPI_W3_BY_ABORT,x->Now,0);
        g_W3W=NULL; InterlockedExchange(&g_W3Head,1); InterlockedExchange(&g_W3Tail,1);
        InterlockedExchange(&g_W3b.LastRetired,0);
        return TRUE;
    }
    // Expect != 0: a timeout drain, only if the oldest job is still the one that was found too old.
    if (x->Expect!=0 && EpiW3Read(&g_W3Head)!=x->Expect) { x->Retired=0; return TRUE; }
    x->Retired=EpiW3Retire(x->F,x->By,x->Now,x->GpuUs);
    return TRUE;
}
static ULONG EpiW3RetireSerialized(ULONG F,ULONG By,ULONG GpuUs,ULONG Expect)
{
    ULONG64 qpc=0;
    EPI_W3_SYNC_CTX x={F,By,GpuUs,Expect,KeQueryInterruptTimePrecise(&qpc),0};
    EPI_WDDM* W=g_W3W;
    if (W==NULL)
    {
        // No adapter: nothing was ever published in this session; only an abort can be asked for.
        if (By==EPI_W3_BY_ABORT) { EpiW3RetireSync(&x); }
        return x.Retired;
    }
    if (!NT_SUCCESS(EPI_W3_SYNC(W,EpiW3RetireSync,&x))) { return 0; }
    return x.Retired;
}

// DISPATCH_LEVEL, from the DPC (queued by every retire report, and by VSync): a worker waiting for room re-checks.
static VOID EpiW3bDpc()
{
    if (InterlockedCompareExchange(&g_W3EventReady,0,0)) { KeSetEvent(&g_W3Progress,0,FALSE); }
}

// ResetFromTimeout / ResetEngine: everything submitted counts as done; nothing in flight is reported afterwards.
static VOID EpiW3bCancel()
{
    EpiW3RetireSerialized(0,EPI_W3_BY_ABORT,0,0);
}

template <class T> static VOID EpiW3bCopy(_Inout_ T* Trace)
{
    Trace->W3bIrqFences=(ULONG)g_W3b.IrqFences; Trace->W3bIsrDup=(ULONG)g_W3b.Dup;
    Trace->W3bIsrUnknown=(ULONG)g_W3b.Unknown; Trace->W3bLastIrqFence=(ULONG)g_W3b.LastIrqFence;
    Trace->W3bInFlightMax=(ULONG)g_W3b.InFlightMax; Trace->W3bDrainFences=(ULONG)g_W3b.Drained;
    Trace->W3bSubmitToIrqSumUs=(ULONG)g_W3b.SumUs; Trace->W3bSubmitToIrqMaxUs=(ULONG)g_W3b.MaxUs;
}

// ---- mailbox (GPU owner side calls these) ----
VOID EpiW3Open()
{
    if (InterlockedCompareExchange(&g_W3EventReady,1,0)==0) { KeInitializeEvent(&g_W3Progress,SynchronizationEvent,FALSE); }
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    g_W3Open=TRUE; g_W3EverOpened=TRUE; KeReleaseSpinLock(&g_W3Lock,irql);
}
// Oldest published job that the owner has not taken yet (Seq order, one at a time, several may be outstanding).
// A job that a drain already retired can still be taken; its fence is then ignored (counted as Dup).
BOOLEAN EpiW3Take(EPI_W3_JOB* Job)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN take=g_W3Open && Job!=NULL && (LONG)(EpiW3Read(&g_W3Tail)-(ULONG)g_W3TakeSeq)>0;
    if (take) { *Job=g_W3Ring[(ULONG)g_W3TakeSeq&(EPI_W3_DEPTH-1)].Job; ++g_W3TakeSeq; }
    KeReleaseSpinLock(&g_W3Lock,irql); return take;
}
// Success (Status success, FenceSeen == Seq): retires every job up to Seq (a polling owner; an IRQ owner need not
// call it). Anything else: the owner failed; the worker drains through the CPU engine and disables W-3.
VOID EpiW3Complete(const EPI_W3_JOB* Job)
{
    if (Job==NULL) { return; }
    const ULONG seq=(ULONG)Job->Seq;
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN taken=g_W3Open && seq!=0 && (LONG)((ULONG)g_W3TakeSeq-seq)>0 && (LONG)(EpiW3Read(&g_W3Tail)-seq)>0;
    const BOOLEAN good=NT_SUCCESS(Job->Status) && Job->Status!=STATUS_PENDING && Job->FenceSeen==seq;
    if (taken && !good && !g_W3Failed)
    {
        g_W3Failed=TRUE; g_W3FailJob=*Job;
        if (NT_SUCCESS(g_W3FailJob.Status)) { g_W3FailJob.Status=STATUS_DATA_ERROR; }   // wrong fence value
    }
    EPI_WDDM* W=g_W3W;
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (!taken) { return; }
    if (good) { EpiW3RetireSerialized(seq,EPI_W3_BY_OWNER,Job->GpuUs,0); }
    else { KeSetEvent(&g_W3Progress,0,FALSE); if (W!=NULL) { EPI_W3_WAKE_WORKER(W); } }
}
// Owner detached: no more Take; the worker drains what is in flight through the CPU engine.
VOID EpiW3Close()
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN was=g_W3Open;
    g_W3Open=FALSE; if (was) { g_W3NeedDrain=TRUE; }
    EPI_WDDM* W=g_W3W;
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (!was) { return; }
    if (InterlockedCompareExchange(&g_W3EventReady,0,0)) { KeSetEvent(&g_W3Progress,0,FALSE); }
    if (W!=NULL) { EPI_W3_WAKE_WORKER(W); }
}

// ---- worker side ----
static VOID EpiW3Disable(_Inout_ EPI_WDDM* W,_In_ const EPI_W3_JOB* Bad)
{
    if (!W->T.W3Disabled) { W->T.W3LastBad=*Bad; InterlockedExchange(&EPI_T(W,W3Disabled),1); }
}
static __forceinline BOOLEAN EpiW3InFlight() { return EpiW3Read(&g_W3Tail)!=EpiW3Read(&g_W3Head); }

// Worker, at the start of every queue run and while waiting for room: owner failure, Close, no progress for 1 s.
static VOID EpiW3Service(_Inout_ EPI_WDDM* W)
{
    if (g_W3W!=W) { return; }   // nothing was published by this adapter
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN failed=g_W3Failed, drain=g_W3NeedDrain;
    const EPI_W3_JOB bad=g_W3FailJob;
    g_W3Failed=FALSE; g_W3NeedDrain=FALSE;
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (failed || drain)
    {
        EpiW3RetireSerialized(0,EPI_W3_BY_DRAIN,0,0);
        if (failed) { EpiW3Disable(W,&bad); }
        return;
    }
    const ULONG h=EpiW3Read(&g_W3Head);
    if (h==EpiW3Read(&g_W3Tail)) { return; }
    EPI_W3_SLOT oldest=g_W3Ring[h&(EPI_W3_DEPTH-1)];   // may be retiring right now: Expect re-checks under sync
    ULONG64 qpc=0;
    if (KeQueryInterruptTimePrecise(&qpc)-oldest.SubmitAt<(ULONGLONG)EPI_W3_TIMEOUT_100NS) { return; }
    if (EpiW3RetireSerialized(0,EPI_W3_BY_DRAIN,0,h)!=0)
    {
        oldest.Job.Status=STATUS_IO_TIMEOUT;
        EpiW3Disable(W,&oldest.Job);
    }
}

// Preemption and CPU-engine reports: nothing may stay in flight behind the fence that is reported next.
static VOID EpiW3Drain(_Inout_ EPI_WDDM* W)
{
    if (g_W3W==W && EpiW3InFlight()) { EpiW3RetireSerialized(0,EPI_W3_BY_DRAIN,0,0); }
}

// Called by the worker after EpiWddmExecute. TRUE: the job is in flight and is reported by a retire (the caller must
// not report it). FALSE: the caller reports the fence through the CPU engine now (in-flight jobs are drained first).
static BOOLEAN EpiW3Submit(_Inout_ EPI_WDDM* W,_In_ const EPI_DMA_SUB* S)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN opened=g_W3EverOpened;
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (!opened) { return FALSE; }   // no W-3 opt-in on this boot: CPU engine, not counted
    EpiW3Service(W);
    // Room: the ring also keeps jobs that a drain retired before the owner took them.
    for (;;)
    {
        if (W->T.W3Disabled) { EpiW3Drain(W); EPI_COUNT(W,W3Fallback); return FALSE; }
        KeAcquireSpinLock(&g_W3Lock,&irql);
        const BOOLEAN open=g_W3Open;
        const ULONG t=EpiW3Read(&g_W3Tail), h=EpiW3Read(&g_W3Head);
        const ULONG low=((LONG)((ULONG)g_W3TakeSeq-h)<0) ? (ULONG)g_W3TakeSeq : h;
        KeReleaseSpinLock(&g_W3Lock,irql);
        if (!open) { EpiW3Service(W); EpiW3Drain(W); EPI_COUNT(W,W3Fallback); return FALSE; }   // closed
        if (t-low<EPI_W3_DEPTH) { break; }
        if (t==h)
        {
            // Full of retired jobs the owner never took: the owner is stuck.
            EPI_W3_JOB bad=g_W3Ring[low&(EPI_W3_DEPTH-1)].Job; bad.Status=STATUS_DEVICE_BUSY;
            EpiW3Disable(W,&bad); EPI_COUNT(W,W3Fallback); return FALSE;
        }
        LARGE_INTEGER timeout; timeout.QuadPart=-EPI_W3_TIMEOUT_100NS;
        KeWaitForSingleObject(&g_W3Progress,Executive,KernelMode,FALSE,&timeout);
        EpiW3Service(W);
    }

    EPI_W3_SLOT slot={};
    slot.Job.RootPa=(S->RootSeg==0) ? S->RootOffset : 0;
    slot.Job.Generation=S->RootGeneration;
    slot.Job.SubmissionFenceId=S->Fence;
    slot.Job.Kind=S->Paging ? EPI_W3_KIND_PAGING : (S->Kind==EPI_DMA_PRESENT ? EPI_W3_KIND_PRESENT : EPI_W3_KIND_RENDER);
    slot.Job.Flags=0;       // no root switch, no IB
    slot.Job.Status=STATUS_PENDING;
    ULONG64 qpc=0;
    KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN open=g_W3Open;
    ULONG depth=0;
    if (open)
    {
        const ULONG t=EpiW3Read(&g_W3Tail);
        slot.Job.Seq=t;
        slot.SubmitAt=KeQueryInterruptTimePrecise(&qpc);
        g_W3W=W;
        g_W3Ring[t&(EPI_W3_DEPTH-1)]=slot;
        InterlockedExchange(&g_W3Tail,(LONG)(t+1));   // publish: the ISR and Take see the slot from here on
        depth=t+1-EpiW3Read(&g_W3Head);
    }
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (!open) { EpiW3Service(W); EpiW3Drain(W); EPI_COUNT(W,W3Fallback); return FALSE; }
    EpiW3Max(&g_W3b.InFlightMax,(LONG)depth);
    EPI_COUNT(W,W3Jobs);
    EpiGpuSessionWake();
    return TRUE;
}

// The worker is gone: abandon anything in flight and forget this adapter's opt-in (the next StartDevice's GPU owner
// opens again). Seq restarts at 1.
static VOID EpiW3ForgetAfterStop()
{
    if (g_W3W!=NULL) { EpiW3RetireSerialized(0,EPI_W3_BY_ABORT,0,EPI_W3_EXPECT_RESET); }
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    if (!g_W3Open) { g_W3EverOpened=FALSE; }
    g_W3Failed=FALSE; g_W3NeedDrain=FALSE;
    if (g_W3W==NULL)
    {
        // Nothing was published (or the reset above ran): no ISR can retire, Seq restarts at 1.
        InterlockedExchange(&g_W3Head,1); InterlockedExchange(&g_W3Tail,1);
        InterlockedExchange(&g_W3b.LastRetired,0);
        g_W3TakeSeq=1;
    }
    KeReleaseSpinLock(&g_W3Lock,irql);
}
