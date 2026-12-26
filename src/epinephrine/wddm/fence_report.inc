// SPDX-License-Identifier: MIT
// Included by ../epi_wddm.cxx and tools/smmu_test/w3_test.cxx.
// Worker-side DMA_COMPLETED / DMA_PREEMPTED report. The GPU ISR reports fences of the same node, so LastDoneFence is
// only read or written for a report while serialized with the ISR.
// v173 and older sampled it in the worker. EpiW3Retire moves g_W3Head before the ISR updates LastDoneFence: a worker
// that saw an empty window in between reported DMA_PREEMPTED with LastCompletedFenceId = N after the ISR had reported
// N + 1, and dxgmms2 stopped with 0x119 (1, N, N + 1).

// Worker, PASSIVE_LEVEL. Engine ordinal stays 0.
static VOID EpiFencePrepare(_Inout_ EPI_WDDM* W, DXGK_INTERRUPT_TYPE Type, UINT Fence, UINT Node = 0)
{
    RtlZeroMemory(&W->Notify, sizeof(W->Notify));
    W->Notify.InterruptType = Type;
    if (Type == DXGK_INTERRUPT_DMA_PREEMPTED)
    {
        W->Notify.DmaPreempted.PreemptionFenceId = Fence;
        W->Notify.DmaPreempted.NodeOrdinal = Node;
    }
    else
    {
        W->Notify.DmaCompleted.SubmissionFenceId = Fence;
        W->Notify.DmaCompleted.NodeOrdinal = Node;
    }
}

// DIRQL, serialized with the ISR, directly before DxgkCbNotifyInterrupt.
static VOID EpiFenceFinalize(_Inout_ EPI_WDDM* W)
{
    if (W->Notify.InterruptType == DXGK_INTERRUPT_DMA_PREEMPTED)
    {
        const UINT node = W->Notify.DmaPreempted.NodeOrdinal;
        W->Notify.DmaPreempted.LastCompletedFenceId = (UINT)W->LastDoneFence[node];
    }
    else
    {
        const UINT node = W->Notify.DmaCompleted.NodeOrdinal;
        InterlockedExchange(&W->LastDoneFence[node], (LONG)W->Notify.DmaCompleted.SubmissionFenceId);
    }
}
