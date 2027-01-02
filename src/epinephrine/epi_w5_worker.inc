// SPDX-License-Identifier: MIT
// W-5a worker side: mailbox and user-mode PM4 IB1 dispatch from WDDM SubmitCommandVirtual.
// Included by wddm/queue.inc and tools/smmu_test/w5_test.cxx.
// Includer provides: EPI_WDDM (with W5 trace), EPI_DMA_SUB, EpiVaResolve, EpiPtCacheFlush,
// EpiGpuSessionWake, KeQueryInterruptTimePrecise.

static KSPIN_LOCK g_W5Lock = 0;
static BOOLEAN    g_W5Open = FALSE;
static BOOLEAN    g_W5EverOpened = FALSE;
static BOOLEAN    g_W5Taken = FALSE;
struct EPI_W5_REQUEST { EPI_W5_JOB Job; KEVENT Done; };
static EPI_W5_REQUEST* g_W5Request = NULL;

VOID EpiW5Open(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    g_W5Open = TRUE;
    g_W5EverOpened = TRUE;
    KeReleaseSpinLock(&g_W5Lock, irql);
}

BOOLEAN EpiW5Take(EPI_W5_JOB* Job)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    const BOOLEAN take = g_W5Open && Job != NULL && g_W5Request != NULL && !g_W5Taken;
    if (take) { *Job = g_W5Request->Job; g_W5Taken = TRUE; }
    KeReleaseSpinLock(&g_W5Lock, irql);
    return take;
}

BOOLEAN EpiW5Waiting(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    const BOOLEAN waiting = g_W5Open && g_W5Request != NULL && !g_W5Taken;
    KeReleaseSpinLock(&g_W5Lock, irql);
    return waiting;
}

BOOLEAN EpiW5HasOpened(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    const BOOLEAN ever = g_W5EverOpened;
    KeReleaseSpinLock(&g_W5Lock, irql);
    return ever;
}

VOID EpiW5Complete(const EPI_W5_JOB* Job)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    if (g_W5Request != NULL && g_W5Taken)
    {
        g_W5Request->Job.Status = (Job != NULL && Job->Status != STATUS_PENDING) ? Job->Status : STATUS_UNSUCCESSFUL;
        g_W5Request->Job.GpuUs = (Job != NULL) ? Job->GpuUs : 0;
        g_W5Request->Job.CpProtect = (Job != NULL) ? Job->CpProtect : 0;
        g_W5Request->Job.FaultFsr = (Job != NULL) ? Job->FaultFsr : 0;
        g_W5Request->Job.FaultFsynr0 = (Job != NULL) ? Job->FaultFsynr0 : 0;
        g_W5Request->Job.FaultAddr = (Job != NULL) ? Job->FaultAddr : 0;
        KeSetEvent(&g_W5Request->Done, 0, FALSE);
        g_W5Request = NULL;
        g_W5Taken = FALSE;
    }
    KeReleaseSpinLock(&g_W5Lock, irql);
}

VOID EpiW5StopAccepting(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    g_W5Open = FALSE;
    KeReleaseSpinLock(&g_W5Lock, irql);
}

VOID EpiW5Close(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    g_W5Open = FALSE;
    if (g_W5Request != NULL)
    {
        g_W5Request->Job.Status = STATUS_CANCELLED;
        KeSetEvent(&g_W5Request->Done, 0, FALSE);
        g_W5Request = NULL;
        g_W5Taken = FALSE;
    }
    KeReleaseSpinLock(&g_W5Lock, irql);
}

#define EPI_W5_VA_LIMIT (1ULL << 36)

#include "wddm/pt_scope.inc"
// Turnip writes WC IBs. Validate every leaf without creating a cached CPU alias.
static BOOLEAN EpiW5PrepareIb(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, ULONGLONG IbVa, ULONG IbBytes)
{
    EPI_PT_SCOPE scope = { W };
    ULONGLONG va = IbVa;
    ULONG left = IbBytes;
    while (left != 0)
    {
        const ULONG pageLeft = PAGE_SIZE - static_cast<ULONG>(va & (PAGE_SIZE - 1));
        const ULONG chunk = (left < pageLeft) ? left : pageLeft;
        ULONGLONG pa = 0;
        if (!EpiVaResolve(W, S, va, &pa) || pa < PAGE_SIZE) { return FALSE; }
        va += chunk;
        left -= chunk;
    }
    KeMemoryBarrier();
    return TRUE;
}

static VOID EpiW5Latency(_Inout_ EPI_W5_WORKER_TRACE* T, ULONG Us)
{
    ULONG n = 0;
    while (n < EPI_W5_LATENCY_BUCKETS - 1 && Us >= EpiW5LatencyEdgeUs[n]) { ++n; }
    ++T->Latency[n];
    if (Us >= 50000UL) { ++T->LatencyOver50Ms; }
    if (Us > T->LatencyMaxUs) { T->LatencyMaxUs = Us; }
}

static VOID EpiRenderDropped(_Inout_ EPI_WDDM* W, _Inout_opt_ EPI_RENDER_STATE* State, NTSTATUS Status)
{
    W->W5.LastDrop = static_cast<ULONG>(Status);
    if (State == NULL) { return; }
    InterlockedExchange(&State->LastStatus, static_cast<LONG>(Status));
    InterlockedIncrement(&State->Dropped);
}

#ifndef EPI_W5_GPU_QUARANTINED
#define EPI_W5_GPU_QUARANTINED() FALSE
#endif
#ifndef EPI_W5_SKIP_RECOVERY
#define EPI_W5_SKIP_RECOVERY(W) FALSE
#endif
#ifndef EPI_W5_RECOVER_GPU
#define EPI_W5_RECOVER_GPU(W, OutWarm) STATUS_NOT_SUPPORTED
#endif

static BOOLEAN EpiW5IsRecoverableFault(NTSTATUS Status)
{
    return (Status == STATUS_IO_DEVICE_ERROR ||
            Status == STATUS_ACCESS_VIOLATION ||
            Status == STATUS_IO_TIMEOUT) ? TRUE : FALSE;
}

static VOID EpiW5RecoveryRatePrune(_Inout_ EPI_W5_RECOVERY_STATE* R, ULONGLONG Now)
{
    ULONG kept = 0;
    for (ULONG i = 0; i < R->Count && i < EPI_W5_RECOVER_MAX_COUNT; ++i)
    {
        if (Now >= R->Window[i] && (Now - R->Window[i]) < EPI_W5_RECOVER_WINDOW_100NS)
        {
            R->Window[kept++] = R->Window[i];
        }
    }
    R->Count = kept;
}

static BOOLEAN EpiW5RecoveryRateCanProceed(_Inout_ EPI_W5_RECOVERY_STATE* R, ULONGLONG Now)
{
    EpiW5RecoveryRatePrune(R, Now);
    return (R->Count < EPI_W5_RECOVER_MAX_COUNT) ? TRUE : FALSE;
}

static VOID EpiW5RecoveryRateRecord(_Inout_ EPI_W5_RECOVERY_STATE* R, ULONGLONG Now)
{
    EpiW5RecoveryRatePrune(R, Now);
    if (R->Count < EPI_W5_RECOVER_MAX_COUNT)
    {
        R->Window[R->Count++] = Now;
    }
}

// Worker-context automatic warm-restart recovery after a recoverable W-5a user-IB fault.
// Runs ON the WDDM worker thread (never waits on WorkerIdle). Rate-limited to 3 recoveries
// in any 60-second window; fails closed cleanly to CPU/WARP with W->W5.Disabled = 1 otherwise.
static VOID EpiW5TryRecover(_Inout_ EPI_WDDM* W, NTSTATUS Status)
{
    if (!EpiW5IsRecoverableFault(Status)) { return; }
    if (EPI_W5_SKIP_RECOVERY(W)) { return; }
    if (EPI_W5_GPU_QUARANTINED())
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.RecoveryFails));
        return;
    }
    ULONGLONG qpc = 0;
    const ULONGLONG now = KeQueryInterruptTimePrecise(&qpc);
    if (!EpiW5RecoveryRateCanProceed(&W->W5Recovery, now))
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.RecoveryRateLimited));
        return;
    }

    NTSTATUS warm = STATUS_NOT_FOUND;
    const NTSTATUS rec = EPI_W5_RECOVER_GPU(W, &warm);
    if (rec == STATUS_DEVICE_BUSY || rec == STATUS_NOT_SUPPORTED)
    {
        // Adapter is stopping, suspended, exiting, or in Deep Standby (or host test without recovery wired).
        return;
    }
    EpiW5RecoveryRateRecord(&W->W5Recovery, now);
    W->W5YieldAfterRecover = TRUE;
    if (NT_SUCCESS(rec) && NT_SUCCESS(warm))
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Recoveries));
    }
    else
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.RecoveryFails));
    }
}

// Executes a user-mode virtual render command buffer (PM4 IB1) on the GPU owner thread when W-5a is open.
// STATUS_SUCCESS: the GPU owner executed the IB1 to the end. Any other status: it did not run, or it failed.
static NTSTATUS EpiW5Execute(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    if (W == NULL || S == NULL || S->Paging || S->Kind != EPI_DMA_RENDER || S->DmaVa == 0 || S->End == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    const BOOLEAN open = g_W5Open && g_W5Request == NULL;
    const BOOLEAN ever = g_W5EverOpened;
    KeReleaseSpinLock(&g_W5Lock, irql);

    if (!open || W->W5.Disabled)
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(ever ? &W->W5.Skipped : &W->W5.NotOpen));
        return STATUS_DEVICE_NOT_READY;
    }

    const ULONG ibBytes = S->End;
    if (S->RootSeg != 0 || S->RootOffset == 0 || (S->RootOffset & 511ULL) != 0 ||
        S->RootOffset >= EPI_W5_VA_LIMIT ||
        (S->DmaVa & 3ULL) != 0 || S->DmaVa >= EPI_W5_VA_LIMIT ||
        ibBytes < 4UL || (ibBytes & 3UL) != 0 || ibBytes > EPI_W5_MAX_IB_BYTES ||
        ibBytes > EPI_W5_VA_LIMIT - S->DmaVa)
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Skipped));
        return STATUS_INVALID_PARAMETER;
    }

    if (!EpiW5PrepareIb(W, S, S->DmaVa, ibBytes))
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.MapFail));
        return STATUS_ACCESS_VIOLATION;
    }

    EPI_W5_REQUEST req = {};
    KeInitializeEvent(&req.Done, NotificationEvent, FALSE);
    req.Job.RootPa = S->RootOffset;
    req.Job.IbVa = S->DmaVa;
    req.Job.IbDwords = ibBytes / 4UL;
    req.Job.SubmissionFenceId = S->Fence;
    req.Job.Flags = 0;
    req.Job.Status = STATUS_PENDING;
    req.Job.ProcessId = S->ProcessId;

    KeAcquireSpinLock(&g_W5Lock, &irql);
    const BOOLEAN queued = g_W5Open && g_W5Request == NULL;
    if (queued) { g_W5Request = &req; g_W5Taken = FALSE; }
    KeReleaseSpinLock(&g_W5Lock, irql);
    if (!queued)
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Skipped));
        return STATUS_DEVICE_NOT_READY;
    }

    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Jobs));
    ULONGLONG qpc = 0;
    const ULONGLONG begin = KeQueryInterruptTimePrecise(&qpc);
    EpiGpuSessionWake();
    // No timeout: the process page tables and IB1 pages stay live until the owner completes or detaches.
    KeWaitForSingleObject(&req.Done, Executive, KernelMode, FALSE, NULL);
    EpiW5Latency(&W->W5, static_cast<ULONG>((KeQueryInterruptTimePrecise(&qpc) - begin) / 10));

    if (NT_SUCCESS(req.Job.Status))
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Good));
        return STATUS_SUCCESS;
    }

    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Failed));
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&W->W5.Disabled), 1);
    W->W5.LastFaultStatus = static_cast<ULONG>(req.Job.Status);
    W->W5.LastFaultPid = S->ProcessId;
    W->W5.LastFaultContextId = S->ContextId;
    W->W5.LastFaultFence = S->Fence;
    W->W5.LastFaultFsr = req.Job.FaultFsr;
    W->W5.LastFaultFsynr0 = req.Job.FaultFsynr0;
    W->W5.LastFaultCpProtect = req.Job.CpProtect;
    W->W5.LastFaultAddrLo = static_cast<ULONG>(req.Job.FaultAddr);
    W->W5.LastFaultAddrHi = static_cast<ULONG>(req.Job.FaultAddr >> 32);
    EpiW5TryRecover(W, req.Job.Status);
    return req.Job.Status;
}
