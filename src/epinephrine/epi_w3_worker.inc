// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - W-3a mailbox and worker side (G0_GPU_SURVEY section 9.21.96).
// Included by epi_wddm.cxx (after EPI_WDDM, EPI_DMA_SUB and EPI_COUNT) and by tools/smmu_test/w3_test.cxx.

// Section 9.21.96 W-3a: same one-slot shape as W-2b. The worker publishes after the CPU work, wakes the owner and
// waits; a timeout withdraws the request under the lock, so a late Complete finds no request and writes nothing.
static KSPIN_LOCK g_W3Lock=0;
static BOOLEAN g_W3Open=FALSE, g_W3Taken=FALSE, g_W3EverOpened=FALSE;
struct EPI_W3_REQUEST { EPI_W3_JOB Job; KEVENT Done; };
static EPI_W3_REQUEST* g_W3Request=NULL;
static ULONGLONG g_W3Seq=0;   // WDDM worker only
VOID EpiW3Open()
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    g_W3Open=TRUE; g_W3EverOpened=TRUE; KeReleaseSpinLock(&g_W3Lock,irql);
}
BOOLEAN EpiW3Take(EPI_W3_JOB* Job)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN take=g_W3Open && g_W3Request!=NULL && !g_W3Taken;
    if (take) { *Job=g_W3Request->Job; g_W3Taken=TRUE; }
    KeReleaseSpinLock(&g_W3Lock,irql); return take;
}
VOID EpiW3Complete(const EPI_W3_JOB* Job)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    if (g_W3Request!=NULL && g_W3Taken && Job!=NULL && Job->Seq==g_W3Request->Job.Seq)
    {
        g_W3Request->Job=*Job;
        KeSetEvent(&g_W3Request->Done,0,FALSE);
        g_W3Request=NULL; g_W3Taken=FALSE;
    }
    KeReleaseSpinLock(&g_W3Lock,irql);
}
VOID EpiW3Close()
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    g_W3Open=FALSE;
    if (g_W3Request!=NULL)
    {
        g_W3Request->Job.Status=STATUS_CANCELLED;
        KeSetEvent(&g_W3Request->Done,0,FALSE);
        g_W3Request=NULL; g_W3Taken=FALSE;
    }
    KeReleaseSpinLock(&g_W3Lock,irql);
}

// ---- Section 9.21.97 W-3b-1: one in-flight slot, completed by the GPU ISR ----
// The includer defines EPI_W3B_NOTIFY(W, Fence): report DMA_COMPLETED for Fence from the ISR (DIRQL) and queue the DPC.
//
// The worker arms the slot (PENDING) under g_W3Lock before it publishes the job, so the CP cannot write the fence
// earlier. State packs the low 30 bits of Seq with a 2-bit state, so a stale ISR can never claim the next job's slot.
// Exactly one party moves a slot out of PENDING (InterlockedCompareExchange):
//   - the ISR, when the fence page shows Seq or later: ISR_DONE, and it reports the fence itself;
//   - the worker after its wait, or ResetFromTimeout / ResetEngine: WORKER_DONE (no ISR report after that).
// After an ISR report the DPC (EpiW3bDpc) wakes the worker and withdraws the request, so the owner does not have to
// call EpiW3Complete; a later Complete for that job finds no request and is ignored.
// Without an IRQ bit in the owner's packet no GPU interrupt comes and the W-3a path is unchanged.
#define EPI_W3B_FREE        0
#define EPI_W3B_PENDING     1
#define EPI_W3B_ISR_DONE    2
#define EPI_W3B_WORKER_DONE 3
#define EPI_W3B_SEQ_MASK    0x3FFFFFFFUL
static __forceinline LONG EpiW3bState(ULONGLONG Seq,LONG St) { return (LONG)((((ULONG)Seq&EPI_W3B_SEQ_MASK)<<2)|(ULONG)St); }
struct EPI_W3B_SLOT { volatile LONG State; volatile LONG IsrFence; UINT Fence; ULONGLONG SubmitAt; EPI_WDDM* W; };
static EPI_W3B_SLOT g_W3bSlot={};
// Driver-load counters (ISR / worker, Interlocked), copied into WddmTrace v18 by EpiW3bCopy.
static struct { volatile LONG IrqFences,Dup,Unknown,LastIrqFence,InFlightMax,SumUs,MaxUs; } g_W3b={};

// DIRQL, from EpiWddmIsrRecord when EpiGpuIsr returned TRUE. Now = interrupt time at ISR entry.
static BOOLEAN EpiW3bIsr(_In_ const EPI_GPU_ISR_RESULT* R,ULONGLONG Now)
{
    EPI_W3B_SLOT& s=g_W3bSlot;
    const LONG v=InterlockedCompareExchange(&s.State,0,0) ;   // full barrier: the fields below belong to v
    const ULONG seq=(ULONG)v>>2, seen=R->FenceSeq&EPI_W3B_SEQ_MASK;
    if ((v&3)==EPI_W3B_PENDING && ((seen-seq)&EPI_W3B_SEQ_MASK)<(EPI_W3B_SEQ_MASK>>1))
    {
        EPI_WDDM* w=s.W; const UINT fence=s.Fence; const ULONGLONG at=s.SubmitAt;
        InterlockedExchange(&s.IsrFence,(LONG)R->FenceSeq);
        if (InterlockedCompareExchange(&s.State,(v&~3)|EPI_W3B_ISR_DONE,v)==v)
        {
            EPI_W3B_NOTIFY(w,fence);
            InterlockedIncrement(&g_W3b.IrqFences);
            InterlockedExchange(&g_W3b.LastIrqFence,(LONG)fence);
            const ULONGLONG us=(Now>at) ? (Now-at+9)/10 : 0;
            const LONG us32=(us>0x7FFFFFFFULL) ? 0x7FFFFFFF : (LONG)us;
            InterlockedExchangeAdd(&g_W3b.SumUs,us32);
            for (LONG old=g_W3b.MaxUs; us32>old; old=g_W3b.MaxUs)
            { if (InterlockedCompareExchange(&g_W3b.MaxUs,us32,old)==old) { break; } }
            return TRUE;
        }
    }
    if ((v&3)!=EPI_W3B_PENDING && seen==seq && seq!=0) { InterlockedIncrement(&g_W3b.Dup); }
    else { InterlockedIncrement(&g_W3b.Unknown); }
    return FALSE;
}

// DISPATCH_LEVEL, from the DPC that the ISR report queued: wake the worker waiting for that job.
static VOID EpiW3bDpc()
{
    const LONG v=InterlockedCompareExchange(&g_W3bSlot.State,0,0);
    if ((v&3)!=EPI_W3B_ISR_DONE) { return; }
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    EPI_W3_REQUEST* r=g_W3Request;
    if (r!=NULL && EpiW3bState(r->Job.Seq,EPI_W3B_ISR_DONE)==v)
    {
        g_W3Request=NULL; g_W3Taken=FALSE;
        r->Job.Status=STATUS_SUCCESS; r->Job.FenceSeen=(ULONG)g_W3bSlot.IsrFence;
        KeSetEvent(&r->Done,0,FALSE);
    }
    KeReleaseSpinLock(&g_W3Lock,irql);
}

// ResetFromTimeout / ResetEngine: a job still on the GPU must not be reported by the ISR after the reset.
static VOID EpiW3bCancel()
{
    const LONG v=InterlockedCompareExchange(&g_W3bSlot.State,0,0);
    if ((v&3)==EPI_W3B_PENDING) { InterlockedCompareExchange(&g_W3bSlot.State,(v&~3)|EPI_W3B_WORKER_DONE,v); }
}

template <class T> static VOID EpiW3bCopy(_Inout_ T* Trace)
{
    Trace->W3bIrqFences=(ULONG)g_W3b.IrqFences; Trace->W3bIsrDup=(ULONG)g_W3b.Dup;
    Trace->W3bIsrUnknown=(ULONG)g_W3b.Unknown; Trace->W3bLastIrqFence=(ULONG)g_W3b.LastIrqFence;
    Trace->W3bInFlightMax=(ULONG)g_W3b.InFlightMax;
    Trace->W3bSubmitToIrqSumUs=(ULONG)g_W3b.SumUs; Trace->W3bSubmitToIrqMaxUs=(ULONG)g_W3b.MaxUs;
}

// The worker is gone: forget this adapter's W-3a opt-in. The next StartDevice's GPU owner opens again.
static VOID EpiW3ForgetAfterStop()
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    if (!g_W3Open) { g_W3EverOpened=FALSE; }
    KeReleaseSpinLock(&g_W3Lock,irql);
    g_W3Seq=0;
    InterlockedExchange(&g_W3bSlot.State,EPI_W3B_FREE);   // no job in flight once the worker has stopped
}

// Section 9.21.96 W-3a. Called by the worker after EpiWddmExecute, before the fence is reported. The work is
// already done by the CPU, so every failure path just leaves the fence to the CPU engine (W3Fallback): a fence is
// never skipped. Returns after the CP wrote the fence, the job failed, or 1 s passed.
// Returns TRUE when the GPU ISR has already reported this fence (W-3b-1): the caller must not report it again.
#define EPI_W3_TIMEOUT_100NS 10000000LL
static BOOLEAN EpiW3Fence(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN opened=g_W3EverOpened;
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (!opened) { return FALSE; }   // no W-3a opt-in on this boot: CPU engine, not counted
    if (W->T.W3Disabled) { EPI_COUNT(W,W3Fallback); return FALSE; }

    EPI_W3_REQUEST request={}; KeInitializeEvent(&request.Done,NotificationEvent,FALSE);
    request.Job.Seq=++g_W3Seq;
    request.Job.RootPa=(S->RootSeg==0) ? S->RootOffset : 0;
    request.Job.Generation=S->RootGeneration;
    request.Job.SubmissionFenceId=S->Fence;
    request.Job.Kind=S->Paging ? EPI_W3_KIND_PAGING : (S->Kind==EPI_DMA_PRESENT ? EPI_W3_KIND_PRESENT : EPI_W3_KIND_RENDER);
    request.Job.Flags=0;       // W-3a: no root switch, no IB
    request.Job.Status=STATUS_PENDING;
    // Precise: KeQueryInterruptTime only advances per clock tick, so sub-tick waits read 0 (v129 on device).
    ULONG64 qpc=0;
    const ULONGLONG t0=KeQueryInterruptTimePrecise(&qpc);
    const LONG pending=EpiW3bState(request.Job.Seq,EPI_W3B_PENDING);
    KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN queued=g_W3Open && g_W3Request==NULL;
    if (queued)
    {
        // W-3b-1: arm the in-flight slot before the owner can see the job (ISR reads it lock-free).
        g_W3bSlot.W=W; g_W3bSlot.Fence=S->Fence; g_W3bSlot.SubmitAt=t0;
        InterlockedExchange(&g_W3bSlot.IsrFence,0);
        InterlockedExchange(&g_W3bSlot.State,pending);
        g_W3Request=&request; g_W3Taken=FALSE;
    }
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (!queued) { EPI_COUNT(W,W3Fallback); return FALSE; }   // mailbox closed (session stopped): CPU engine
    if (g_W3b.InFlightMax<1) { InterlockedExchange(&g_W3b.InFlightMax,1); }   // W-3b-1: one job at a time

    EPI_COUNT(W,W3Jobs);
    EpiGpuSessionWake();
    LARGE_INTEGER timeout; timeout.QuadPart=-EPI_W3_TIMEOUT_100NS;
    NTSTATUS w=KeWaitForSingleObject(&request.Done,Executive,KernelMode,FALSE,&timeout);
    if (w==STATUS_TIMEOUT)
    {
        // Withdraw under the lock. If Complete/Close won the race, Done is set and Job is final.
        KeAcquireSpinLock(&g_W3Lock,&irql);
        if (g_W3Request==&request) { g_W3Request=NULL; g_W3Taken=FALSE; request.Job.Status=STATUS_IO_TIMEOUT; }
        KeReleaseSpinLock(&g_W3Lock,irql);
        if (request.Job.Status!=STATUS_IO_TIMEOUT)
        { KeWaitForSingleObject(&request.Done,Executive,KernelMode,FALSE,NULL); }
    }
    // Resolve the slot: if the ISR won, it has reported the fence; otherwise no ISR can report it any more.
    const BOOLEAN byIsr=(InterlockedCompareExchange(&g_W3bSlot.State,(pending&~3)|EPI_W3B_WORKER_DONE,pending)==
                         ((pending&~3)|EPI_W3B_ISR_DONE)) ? TRUE : FALSE;
    if (byIsr && (request.Job.Status==STATUS_PENDING || request.Job.Status==STATUS_IO_TIMEOUT))
    {
        // The DPC did not run before the wait ended (or the owner never completed): the CP wrote the fence anyway.
        request.Job.Status=STATUS_SUCCESS; request.Job.FenceSeen=(ULONG)g_W3bSlot.IsrFence;
    }
    const ULONGLONG us=(KeQueryInterruptTimePrecise(&qpc)-t0+9)/10;   // 100 ns units, rounded up
    const ULONG us32=(us>0xFFFFFFFFULL) ? 0xFFFFFFFFUL : (ULONG)us;
    W->T.W3SumUs+=us32;
    if (us32>W->T.W3MaxUs) { W->T.W3MaxUs=us32; }
    const BOOLEAN good=byIsr || (NT_SUCCESS(request.Job.Status) && request.Job.Status!=STATUS_PENDING &&
                                 request.Job.FenceSeen==(ULONG)request.Job.Seq);
    if (good)
    {
        W->T.W3GpuSumUs+=request.Job.GpuUs;
        if (request.Job.GpuUs>W->T.W3GpuMaxUs) { W->T.W3GpuMaxUs=request.Job.GpuUs; }
    }
    W->T.W3Last=request.Job;
    if (good) { EPI_COUNT(W,W3Good); return byIsr; }
    if (NT_SUCCESS(request.Job.Status)) { W->T.W3Last.Status=STATUS_DATA_ERROR; }   // wrong fence value
    if (!W->T.W3Disabled) { W->T.W3LastBad=W->T.W3Last; InterlockedExchange(&EPI_T(W,W3Disabled),1); }
    EPI_COUNT(W,W3Fallback);   // this fence is still reported, by the CPU engine
    return FALSE;
}
