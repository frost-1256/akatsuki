// SPDX-License-Identifier: MIT
// W-3d / W-7a. Reset, restart and live warm-restart DDIs run at PASSIVE_LEVEL. Never wait under QueueLock.
// W-7a: when the GPU stops cleanly and is not quarantined, restart attempts a warm GMU/RSCC restart
// (reusing TZ-authenticated ZAP). On warm failure the adapter resumes cleanly on CPU/WARP.
#ifndef EPI_RESET_STATES_DEFINED
#define EPI_RESET_STATES_DEFINED
enum { EpiRunning=0, EpiStopping, EpiAwaitRestart, EpiResetFailed, EpiRestarting, EpiSuspended };
#endif

#ifndef EPI_WORKER_CANNOT_RECOVER
#define EPI_WORKER_CANNOT_RECOVER(W) FALSE
#endif
#ifndef EPI_W3_RESET_AFTER_STOP
#define EPI_W3_RESET_AFTER_STOP() EpiW3ForgetAfterStop()
#endif
#ifndef EPI_W3_DRAIN
#define EPI_W3_DRAIN(W) EpiW3Drain((W))
#endif
#ifndef EPI_GPU_WARM_RESTART
#define EPI_GPU_WARM_RESTART(W) EpiGpuWddmWarmRestart()
#endif
#ifndef EPI_CLEAR_GPU_DISABLED
static VOID EpiClearGpuDisabled(_Inout_ EPI_WDDM* W)
{
    InterlockedExchange(&EPI_T(W, W2Disabled), 0);
    InterlockedExchange(&EPI_T(W, W3Disabled), 0);
    InterlockedExchange(&EPI_T(W, W3cDisabled), 0);
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&W->W4a.Disabled), 0);
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&W->W5.Disabled), 0);
    EPI_PRR_STATUS prr = {};
    if (EpiSmmuQueryLastPrr(&prr) && prr.Supported != 0u && prr.TzLocked == 0u && prr.PrrPa != 0ULL)
    {
        W->ZeroPagePa = prr.PrrPa;
        W->PrrActive = TRUE;
    }
    else
    {
        W->ZeroPagePa = (ULONGLONG)MmGetPhysicalAddress(W->ZeroPage).QuadPart;
        W->PrrActive = FALSE;
    }
    W->T.ZeroPagePaLow = (ULONG)W->ZeroPagePa;
    W->T.ZeroPagePaHigh = (ULONG)(W->ZeroPagePa >> 32);
}
#define EPI_CLEAR_GPU_DISABLED(W) EpiClearGpuDisabled((W))
#endif

static NTSTATUS EpiRestartAdapter(EPI_WDDM* W, BOOLEAN TryWarmGpu, NTSTATUS* OutWarmStatus = NULL)
{
    if (OutWarmStatus != NULL) { *OutWarmStatus = STATUS_NOT_FOUND; }
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock,&irql);
    if (W->ResetState!=EpiAwaitRestart)
    {
        KeReleaseSpinLock(&W->QueueLock,irql);
        return STATUS_DEVICE_NOT_READY;
    }
    InterlockedExchange(&W->ResetState,EpiRestarting);
    KeReleaseSpinLock(&W->QueueLock,irql);

    if (TryWarmGpu)
    {
        const NTSTATUS warm = EPI_GPU_WARM_RESTART(W);
        if (OutWarmStatus != NULL) { *OutWarmStatus = warm; }
        if (NT_SUCCESS(warm))
        {
            EPI_CLEAR_GPU_DISABLED(W);
        }
        else if (!EpiGpuSessionQuiesced())
        {
            InterlockedExchange(&W->ResetState, EpiResetFailed);
            return STATUS_DEVICE_NOT_READY;
        }
    }

    KeAcquireSpinLock(&W->QueueLock,&irql);
    InterlockedExchange(&W->ResetNodeMask,0);
    InterlockedExchange(&W->ResetState,EpiRunning);
    KeReleaseSpinLock(&W->QueueLock,irql);
    KeSetEvent(&W->WorkEvent,0,FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS EpiResumeCpu(EPI_WDDM* W)
{
    return EpiRestartAdapter(W, FALSE);
}

#ifndef EPI_RESET_DRAIN_NODE
static VOID EpiResetDrainQueue(_Inout_ EPI_WDDM* W, BOOLEAN AllNodes, UINT Node)
{
    for (PLIST_ENTRY cur = W->Queue.Flink; cur != &W->Queue; )
    {
        PLIST_ENTRY next = cur->Flink;
        auto* s = CONTAINING_RECORD(cur, EPI_DMA_SUB, Entry);
        if (AllNodes || s->Node == Node)
        {
            RemoveEntryList(cur);
            if (!AllNodes) { EpiFinishRange(s->Slot, s->Start, s->End, false); }
            InsertTailList(&W->Free, &s->Entry);
        }
        cur = next;
    }
}
#define EPI_RESET_DRAIN_NODE(W, AllNodes, Node) EpiResetDrainQueue((W), (AllNodes), (Node))
#endif

static NTSTATUS EpiResetAdapter(EPI_WDDM* W,UINT* Aborted,UINT Node=0)
{
    if (Node>=EPI_WDDM_NODES) { return STATUS_INVALID_PARAMETER; }
    const BOOLEAN fullAdapter=(Aborted==NULL) ? TRUE : FALSE;
    const BOOLEAN stopGpu=(fullAdapter || Node==0) ? TRUE : FALSE;
    const LONG resetMask=fullAdapter ? (LONG)((1u<<EPI_WDDM_NODES)-1u) : (LONG)(1u<<Node);
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock,&irql);
    if (W->ResetState==EpiRestarting)
    {
        KeReleaseSpinLock(&W->QueueLock,irql);
        LARGE_INTEGER waitLim; waitLim.QuadPart=-5000LL*10000;
        (void)KeWaitForSingleObject(&W->WorkerIdle,Executive,KernelMode,FALSE,&waitLim);
        KeAcquireSpinLock(&W->QueueLock,&irql);
    }
    // A failed per-engine attempt may be followed by an adapter reset.
    if (W->ResetState!=EpiRunning && !(W->ResetState==EpiResetFailed && fullAdapter))
    { KeReleaseSpinLock(&W->QueueLock,irql); return STATUS_DEVICE_BUSY; }
    InterlockedExchange(&W->ResetNodeMask,resetMask);
    InterlockedExchange(&W->ResetState,EpiStopping);
    for (UINT n=0; n<EPI_WDDM_NODES; ++n)
    {
        if (fullAdapter || n==Node)
        {
            ++W->ResetEpoch[n];
            W->PreemptPending[n]=FALSE;
        }
    }
    EPI_RESET_DRAIN_NODE(W,fullAdapter,Node);
    const LONG last=W->LastSubmitFenceNode[Node];
    KeReleaseSpinLock(&W->QueueLock,irql);

    // Only the owner may release a borrowed paging root after SMMU detach.
    // Signal it first, so a worker blocked on W-2b/W-3c can leave the queue.
    if (stopGpu) { EpiGpuSessionRequestStop(4); }
    LARGE_INTEGER limit; limit.QuadPart=-5000LL*10000;
    const NTSTATUS wait=KeWaitForSingleObject(&W->WorkerIdle,Executive,KernelMode,FALSE,&limit);
    if (wait!=STATUS_SUCCESS)
    {
        InterlockedExchange(&W->ResetState,EpiResetFailed);
        return STATUS_IO_TIMEOUT; // STATUS_TIMEOUT itself is NT_SUCCESS
    }
    if (stopGpu)
    {
        EpiGpuSessionStop(4);
        // No worker can publish now. Abort only with a stable adapter pointer.
        EpiW3bCancel();
        if (!EpiGpuSessionQuiesced() || EpiW3InFlight())
        {
            InterlockedExchange(&W->ResetState,EpiResetFailed);
            return STATUS_DEVICE_NOT_READY;
        }
        EPI_W3_RESET_AFTER_STOP();
    }
    if (Aborted!=NULL)
    {
        *Aborted=(UINT)last;
        InterlockedExchange(&W->LastDoneFence[Node],last);
    }
    // Gate still closed and worker idle: drop all pending and aborted records on the paging node (Node 0) or full reset.
    if (stopGpu) { RtlZeroMemory(&W->PagingStore,sizeof(W->PagingStore)); }
    InterlockedExchange(&W->ResetState,EpiAwaitRestart);
    return Aborted ? (stopGpu ? EpiRestartAdapter(W, TRUE) : EpiResumeCpu(W)) : STATUS_SUCCESS;
}

// W-7a graceful live warm restart (EPI_ESCAPE_WARM_RESTART): pauses the WDDM worker without setting
// ResetNodeMask or dropping queued fences, stops the GPU session, verifies quiescence before draining
// any in-flight W-3 fences on CPU, resets the W-3 sequence window, and warm-restarts the GPU.
// Fail-closed: if the worker times out, the GPU session does not quiesce, or W-3 stays in flight,
// transition to EpiResetFailed without reopening the worker (same contract as EpiResetAdapter).
static NTSTATUS EpiWarmRestartLiveGpu(EPI_WDDM* W, NTSTATUS* OutWarmStatus)
{
    if (OutWarmStatus != NULL) { *OutWarmStatus = STATUS_NOT_FOUND; }
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    if (W->ResetState != EpiRunning)
    {
        KeReleaseSpinLock(&W->QueueLock, irql);
        return STATUS_DEVICE_BUSY;
    }
    InterlockedExchange(&W->ResetState, EpiRestarting);
    KeReleaseSpinLock(&W->QueueLock, irql);

    EpiGpuSessionRequestStop(4);
    LARGE_INTEGER limit; limit.QuadPart = -5000LL * 10000;
    const NTSTATUS wait = KeWaitForSingleObject(&W->WorkerIdle, Executive, KernelMode, FALSE, &limit);
    if (wait != STATUS_SUCCESS)
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_IO_TIMEOUT;
    }

    EpiGpuSessionStop(4);
    if (!EpiGpuSessionQuiesced())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }
    EPI_W3_DRAIN(W);
    if (EpiW3InFlight())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }

    EPI_W3_RESET_AFTER_STOP();
    const NTSTATUS warm = EPI_GPU_WARM_RESTART(W);
    if (OutWarmStatus != NULL) { *OutWarmStatus = warm; }
    if (NT_SUCCESS(warm))
    {
        EPI_CLEAR_GPU_DISABLED(W);
    }
    else if (!EpiGpuSessionQuiesced())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }

    KeAcquireSpinLock(&W->QueueLock, &irql);
    InterlockedExchange(&W->ResetState, EpiRunning);
    KeReleaseSpinLock(&W->QueueLock, irql);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
    return STATUS_SUCCESS;
}

// W-5a worker-context warm restart recovery: runs ON the WDDM worker thread (PASSIVE_LEVEL).
// CRITICAL: Never wait on W->WorkerIdle (we ARE the worker thread; waiting would deadlock!).
// Skips cleanly (STATUS_DEVICE_BUSY) if ResetState != EpiRunning or the worker is exiting / display is in
// Deep Standby. Stops/reaps the failed GPU session, drains any residual W-3 fences on CPU, resets the W-3
// sequence window, and warm-restarts the GPU. On warm failure while quiesced, leaves Disabled flags set and
// resumes cleanly on CPU/WARP. Fail-closed to EpiResetFailed if the GPU fails to quiesce or W-3 stays in flight.
static NTSTATUS EpiWarmRestartFromWorker(EPI_WDDM* W, NTSTATUS* OutWarmStatus)
{
    if (OutWarmStatus != NULL) { *OutWarmStatus = STATUS_NOT_FOUND; }
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    if (W->ResetState != EpiRunning || EPI_WORKER_CANNOT_RECOVER(W))
    {
        KeReleaseSpinLock(&W->QueueLock, irql);
        return STATUS_DEVICE_BUSY;
    }
    InterlockedExchange(&W->ResetState, EpiRestarting);
    KeReleaseSpinLock(&W->QueueLock, irql);

    EpiGpuSessionRequestStop(4);
    EpiGpuSessionStop(4);
    if (!EpiGpuSessionQuiesced())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }
    EPI_W3_DRAIN(W);
    if (EpiW3InFlight())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }

    EPI_W3_RESET_AFTER_STOP();
    const NTSTATUS warm = EPI_GPU_WARM_RESTART(W);
    if (OutWarmStatus != NULL) { *OutWarmStatus = warm; }
    if (NT_SUCCESS(warm))
    {
        EPI_CLEAR_GPU_DISABLED(W);
    }
    else if (!EpiGpuSessionQuiesced())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }

    KeAcquireSpinLock(&W->QueueLock, &irql);
    InterlockedExchange(&W->ResetState, EpiRunning);
    KeReleaseSpinLock(&W->QueueLock, irql);
    return STATUS_SUCCESS;
}

// W-7b-1: Graceful adapter D3 suspend. Pauses the WDDM worker, stops the GPU session (cause 2 = D3),
// drains any in-flight W-3 fences on CPU, resets the W-3 sequence window, and parks the worker in EpiSuspended.
static NTSTATUS EpiSuspendLiveGpu(EPI_WDDM* W)
{
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    if (W->ResetState == EpiRestarting)
    {
        KeReleaseSpinLock(&W->QueueLock, irql);
        LARGE_INTEGER waitLim; waitLim.QuadPart = -5000LL * 10000;
        (void)KeWaitForSingleObject(&W->WorkerIdle, Executive, KernelMode, FALSE, &waitLim);
        KeAcquireSpinLock(&W->QueueLock, &irql);
    }
    if (W->ResetState == EpiSuspended)
    {
        KeReleaseSpinLock(&W->QueueLock, irql);
        return STATUS_SUCCESS;
    }
    if (W->ResetState != EpiRunning)
    {
        KeReleaseSpinLock(&W->QueueLock, irql);
        return STATUS_DEVICE_BUSY;
    }
    InterlockedExchange(&W->ResetState, EpiStopping);
    KeReleaseSpinLock(&W->QueueLock, irql);

    EpiGpuSessionRequestStop(2);
    LARGE_INTEGER limit; limit.QuadPart = -5000LL * 10000;
    const NTSTATUS wait = KeWaitForSingleObject(&W->WorkerIdle, Executive, KernelMode, FALSE, &limit);
    if (wait != STATUS_SUCCESS)
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_IO_TIMEOUT;
    }

    EpiGpuSessionStop(2);
    if (!EpiGpuSessionQuiesced())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }
    EPI_W3_DRAIN(W);
    if (EpiW3InFlight())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }

    EPI_W3_RESET_AFTER_STOP();
    InterlockedExchange(&W->ResetState, EpiSuspended);
    return STATUS_SUCCESS;
}

// W-7b-1: Adapter D3->D0 resume. Warm-restarts the GPU offscreen via W-7a (reusing TZ ZAP), clears
// GPU disabled flags on success, or falls back cleanly to CPU/WARP if warm restart fails while quiesced.
static NTSTATUS EpiResumeLiveGpu(EPI_WDDM* W, NTSTATUS* OutWarmStatus)
{
    if (OutWarmStatus != NULL) { *OutWarmStatus = STATUS_NOT_FOUND; }
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    if (W->ResetState != EpiSuspended)
    {
        KeReleaseSpinLock(&W->QueueLock, irql);
        return STATUS_DEVICE_NOT_READY;
    }
    InterlockedExchange(&W->ResetState, EpiRestarting);
    KeReleaseSpinLock(&W->QueueLock, irql);

    const NTSTATUS warm = EPI_GPU_WARM_RESTART(W);
    if (OutWarmStatus != NULL) { *OutWarmStatus = warm; }
    if (NT_SUCCESS(warm))
    {
        EPI_CLEAR_GPU_DISABLED(W);
    }
    else if (!EpiGpuSessionQuiesced())
    {
        InterlockedExchange(&W->ResetState, EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }

    KeAcquireSpinLock(&W->QueueLock, &irql);
    InterlockedExchange(&W->ResetState, EpiRunning);
    KeReleaseSpinLock(&W->QueueLock, irql);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
    return STATUS_SUCCESS;
}
