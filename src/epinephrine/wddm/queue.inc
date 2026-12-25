// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
// W-5a: user-mode PM4 IB1 mailbox and worker dispatch.
#include "../epi_w5_worker.inc"

static VOID EpiWddmExecute(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    if (S->Paging) { EpiWddmRunPaging(W, S); return; }
    if (S->Kind == EPI_DMA_PRESENT) { EPI_COUNT(W, PresentDone); return; }
    if (S->DmaVa != 0 && S->End != 0) { (void)EpiW5Execute(W, S); }
    EPI_COUNT(W, RenderDone);
}

// Section 9.21.97 W-3b-1: DMA_COMPLETED reported from the ISR (DIRQL; ISR calls are serialized, so one static
// notify block is enough; the worker's W->Notify is only used inside DxgkCbSynchronizeExecution).
static DXGKARGCB_NOTIFY_INTERRUPT_DATA g_W3bNotify;
static VOID EpiW3bNotifyIsr(_Inout_ EPI_WDDM* W, UINT Fence)
{
    if (W->ResetState) { return; }
    InterlockedExchange(&W->LastDoneFence, (LONG)Fence);
    RtlZeroMemory(&g_W3bNotify, sizeof(g_W3bNotify));
    g_W3bNotify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
    g_W3bNotify.DmaCompleted.SubmissionFenceId = Fence;
    g_W3bNotify.DmaCompleted.NodeOrdinal = 0;
    g_W3bNotify.DmaCompleted.EngineOrdinal = 0;
    W->Dxgk->DxgkCbNotifyInterrupt(W->Dxgk->DeviceHandle, &g_W3bNotify);
    W->Dxgk->DxgkCbQueueDpc(W->Dxgk->DeviceHandle);
    InterlockedExchange(&EPI_T(W, LastDoneFence), (LONG)Fence);
    EPI_COUNT(W, DmaCompleted);
}
#define EPI_W3_NOTIFY(W, Fence) EpiW3bNotifyIsr((W), (Fence))
// W-3b-2 retires outside the ISR run inside the worker's own adapter synchronization (bdd.cxx withdraws the
// EpiWddmSyncIsr interface before EpiWddmStop, while a drain may still be needed).
#define EPI_W3_SYNC(W, Fn, Ctx) EpiW3Sync((W), (Fn), (Ctx))
#define EPI_W3_WAKE_WORKER(W) KeSetEvent(&(W)->WorkEvent, 0, FALSE)
static NTSTATUS EpiW3Sync(_In_ EPI_WDDM* W, _In_ PKSYNCHRONIZE_ROUTINE Fn, _In_ PVOID Ctx)
{
    BOOLEAN ret = FALSE;
    return W->Dxgk->DxgkCbSynchronizeExecution(W->Dxgk->DeviceHandle, Fn, Ctx, 0, &ret);
}

// Section 9.21.96 W-3a / 9.21.97 W-3b: mailbox, in-flight ring and EpiW3Submit (shared with tools/smmu_test/w3_test.cxx).
#include "../epi_w3_worker.inc"

// DISPATCH_LEVEL, from BASIC_DISPLAY_DRIVER::DpcRoutine after DxgkCbNotifyDpc.
VOID EpiWddmDpc()
{
    EpiW3bDpc();
}

static VOID EpiWddmRunQueue(_Inout_ EPI_WDDM* W)
{
    EpiW3Service(W);   // W-3b-2: owner failure / Close / no progress for 1 s drain the in-flight jobs
    for (;;)
    {
        KIRQL irql;
        KeAcquireSpinLock(&W->QueueLock, &irql);
        if (W->ResetState) { KeReleaseSpinLock(&W->QueueLock, irql); return; }
        if (W->PreemptPending)
        {
            // Everything still queued was dropped by EpiWddmPreemptCommand; the buffer that was running (if any)
            // has completed and been reported, so LastDoneFence is the last completed fence.
            const UINT fence = W->PreemptFence;
            W->PreemptPending = FALSE;
            KeReleaseSpinLock(&W->QueueLock, irql);
            EpiW3Drain(W);   // W-3b-2: in-flight jobs are executed (CPU) work; report them before the preemption
            RtlZeroMemory(&W->Notify, sizeof(W->Notify));
            W->Notify.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
            W->Notify.DmaPreempted.PreemptionFenceId = fence;
            W->Notify.DmaPreempted.LastCompletedFenceId = (UINT)W->LastDoneFence;
            EpiWddmNotify(W);
            EPI_COUNT(W, Preempted);
            continue;
        }
        if (IsListEmpty(&W->Queue))
        {
            KeReleaseSpinLock(&W->QueueLock, irql);
            return;
        }
        EPI_DMA_SUB* s = CONTAINING_RECORD(RemoveHeadList(&W->Queue), EPI_DMA_SUB, Entry);
        const ULONG epoch = W->ResetEpoch;
        KeReleaseSpinLock(&W->QueueLock, irql);

        EpiWddmExecute(W, s);
        // W-3 opt-in (sections 9.21.96 / 9.21.97): TRUE when the job went in flight; a retire (GPU ISR, owner
        // Complete or drain) reports the fence, not this loop.
        const BOOLEAN byIsr = !W->ResetState && EpiW3Submit(W, s);

        KeAcquireSpinLock(&W->QueueLock, &irql);
        const BOOLEAN report = (epoch == W->ResetEpoch) ? TRUE : FALSE;   // not after ResetFromTimeout
        const UINT fence = s->Fence;
        EpiFinishRange(s->Slot,s->Start,s->End,false);
        InsertTailList(&W->Free, &s->Entry);
        if (report && !byIsr) { InterlockedExchange(&W->LastDoneFence, (LONG)fence); }
        KeReleaseSpinLock(&W->QueueLock, irql);
        if (report && !byIsr)
        {
            RtlZeroMemory(&W->Notify, sizeof(W->Notify));
            W->Notify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
            W->Notify.DmaCompleted.SubmissionFenceId = fence;
            W->Notify.DmaCompleted.NodeOrdinal = 0;
            W->Notify.DmaCompleted.EngineOrdinal = 0;
            EpiWddmNotify(W);
            InterlockedExchange(&EPI_T(W, LastDoneFence), (LONG)fence);
            EPI_COUNT(W, DmaCompleted);
        }
    }
}
