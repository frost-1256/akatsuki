// SPDX-License-Identifier: MIT
// W-3d. Both reset DDIs run at PASSIVE_LEVEL. Never wait under QueueLock.
// No second GMU/ZAP boot here: the owner powers down and WDDM resumes on CPU.
enum { EpiRunning=0, EpiStopping, EpiAwaitRestart, EpiResetFailed };

static NTSTATUS EpiResumeCpu(EPI_WDDM* W)
{
    if (InterlockedCompareExchange(&W->ResetState,EpiRunning,EpiAwaitRestart)!=EpiAwaitRestart)
    { return STATUS_DEVICE_NOT_READY; }
    KeSetEvent(&W->WorkEvent,0,FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS EpiResetAdapter(EPI_WDDM* W,UINT* Aborted)
{
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock,&irql);
    // A failed per-engine attempt may be followed by an adapter reset.
    if (W->ResetState!=EpiRunning && !(W->ResetState==EpiResetFailed && Aborted==NULL))
    { KeReleaseSpinLock(&W->QueueLock,irql); return STATUS_DEVICE_BUSY; }
    InterlockedExchange(&W->ResetState,EpiStopping);
    ++W->ResetEpoch;
    W->PreemptPending=FALSE;
    while (!IsListEmpty(&W->Queue)) { InsertTailList(&W->Free,RemoveHeadList(&W->Queue)); }
    const LONG last=EPI_T(W,LastSubmitFence);
    KeReleaseSpinLock(&W->QueueLock,irql);

    // Only the owner may release a borrowed paging root after SMMU detach.
    // Signal it first, so a worker blocked on W-2b/W-3c can leave the queue.
    EpiGpuSessionRequestStop(4);
    LARGE_INTEGER limit; limit.QuadPart=-5000LL*10000;
    const NTSTATUS wait=KeWaitForSingleObject(&W->WorkerIdle,Executive,KernelMode,FALSE,&limit);
    if (wait!=STATUS_SUCCESS)
    {
        InterlockedExchange(&W->ResetState,EpiResetFailed);
        return STATUS_IO_TIMEOUT; // STATUS_TIMEOUT itself is NT_SUCCESS
    }
    EpiGpuSessionStop(4);
    // No worker can publish now. Abort only with a stable adapter pointer.
    EpiW3bCancel();
    if (!EpiGpuSessionQuiesced() || EpiW3InFlight())
    {
        InterlockedExchange(&W->ResetState,EpiResetFailed);
        return STATUS_DEVICE_NOT_READY;
    }
    if (Aborted!=NULL)
    {
        *Aborted=(UINT)last;
        InterlockedExchange(&W->LastDoneFence,last);
    }
    // Gate still closed and worker idle: drop all pending and aborted records.
    RtlZeroMemory(&W->PagingStore,sizeof(W->PagingStore));
    InterlockedExchange(&W->ResetState,EpiAwaitRestart);
    return Aborted ? EpiResumeCpu(W) : STATUS_SUCCESS;
}
