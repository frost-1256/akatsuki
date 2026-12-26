// SPDX-License-Identifier: MIT
// W-3d. Both reset DDIs run at PASSIVE_LEVEL. Never wait under QueueLock.
// No second GMU/ZAP boot here: the owner powers down and WDDM resumes on CPU.
enum { EpiRunning=0, EpiStopping, EpiAwaitRestart, EpiResetFailed };

static NTSTATUS EpiResumeCpu(EPI_WDDM* W)
{
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock,&irql);
    if (W->ResetState!=EpiAwaitRestart)
    {
        KeReleaseSpinLock(&W->QueueLock,irql);
        return STATUS_DEVICE_NOT_READY;
    }
    InterlockedExchange(&W->ResetNodeMask,0);
    InterlockedExchange(&W->ResetState,EpiRunning);
    KeReleaseSpinLock(&W->QueueLock,irql);
    KeSetEvent(&W->WorkEvent,0,FALSE);
    return STATUS_SUCCESS;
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
    }
    if (Aborted!=NULL)
    {
        *Aborted=(UINT)last;
        InterlockedExchange(&W->LastDoneFence[Node],last);
    }
    // Gate still closed and worker idle: drop all pending and aborted records on the paging node (Node 0) or full reset.
    if (stopGpu) { RtlZeroMemory(&W->PagingStore,sizeof(W->PagingStore)); }
    InterlockedExchange(&W->ResetState,EpiAwaitRestart);
    return Aborted ? EpiResumeCpu(W) : STATUS_SUCCESS;
}
