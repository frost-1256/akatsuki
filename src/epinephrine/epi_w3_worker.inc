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

// The worker is gone: forget this adapter's W-3a opt-in. The next StartDevice's GPU owner opens again.
static VOID EpiW3ForgetAfterStop()
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    if (!g_W3Open) { g_W3EverOpened=FALSE; }
    KeReleaseSpinLock(&g_W3Lock,irql);
    g_W3Seq=0;
}

// Section 9.21.96 W-3a. Called by the worker after EpiWddmExecute, before the fence is reported. The work is
// already done by the CPU, so every failure path just leaves the fence to the CPU engine (W3Fallback): a fence is
// never skipped. Returns after the CP wrote the fence, the job failed, or 1 s passed.
#define EPI_W3_TIMEOUT_100NS 10000000LL
static VOID EpiW3Fence(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN opened=g_W3EverOpened;
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (!opened) { return; }   // no W-3a opt-in on this boot: CPU engine, not counted
    if (W->T.W3Disabled) { EPI_COUNT(W,W3Fallback); return; }

    EPI_W3_REQUEST request={}; KeInitializeEvent(&request.Done,NotificationEvent,FALSE);
    request.Job.Seq=++g_W3Seq;
    request.Job.RootPa=(S->RootSeg==0) ? S->RootOffset : 0;
    request.Job.Generation=S->RootGeneration;
    request.Job.SubmissionFenceId=S->Fence;
    request.Job.Kind=S->Paging ? EPI_W3_KIND_PAGING : (S->Kind==EPI_DMA_PRESENT ? EPI_W3_KIND_PRESENT : EPI_W3_KIND_RENDER);
    request.Job.Flags=0;       // W-3a: no root switch, no IB
    request.Job.Status=STATUS_PENDING;
    KeAcquireSpinLock(&g_W3Lock,&irql);
    const BOOLEAN queued=g_W3Open && g_W3Request==NULL;
    if (queued) { g_W3Request=&request; g_W3Taken=FALSE; }
    KeReleaseSpinLock(&g_W3Lock,irql);
    if (!queued) { EPI_COUNT(W,W3Fallback); return; }   // mailbox closed (session stopped): CPU engine

    EPI_COUNT(W,W3Jobs);
    // Precise: KeQueryInterruptTime only advances per clock tick, so sub-tick waits read 0 (v129 on device).
    ULONG64 qpc=0;
    const ULONGLONG t0=KeQueryInterruptTimePrecise(&qpc);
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
    const ULONGLONG us=(KeQueryInterruptTimePrecise(&qpc)-t0+9)/10;   // 100 ns units, rounded up
    const ULONG us32=(us>0xFFFFFFFFULL) ? 0xFFFFFFFFUL : (ULONG)us;
    W->T.W3SumUs+=us32;
    if (us32>W->T.W3MaxUs) { W->T.W3MaxUs=us32; }
    const BOOLEAN good=NT_SUCCESS(request.Job.Status) && request.Job.Status!=STATUS_PENDING &&
                       request.Job.FenceSeen==(ULONG)request.Job.Seq;
    if (good)
    {
        W->T.W3GpuSumUs+=request.Job.GpuUs;
        if (request.Job.GpuUs>W->T.W3GpuMaxUs) { W->T.W3GpuMaxUs=request.Job.GpuUs; }
    }
    W->T.W3Last=request.Job;
    if (good) { EPI_COUNT(W,W3Good); return; }
    if (NT_SUCCESS(request.Job.Status)) { W->T.W3Last.Status=STATUS_DATA_ERROR; }   // wrong fence value
    if (!W->T.W3Disabled) { W->T.W3LastBad=W->T.W3Last; InterlockedExchange(&EPI_T(W,W3Disabled),1); }
    EPI_COUNT(W,W3Fallback);   // this fence is still reported, by the CPU engine
}
