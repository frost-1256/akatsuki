// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
// W-5a: user-mode PM4 IB1 mailbox, worker dispatch, and automatic warm-restart recovery.
#define EPI_W5_GPU_QUARANTINED()        EpiGpuQuarantined()
#define EPI_W5_SKIP_RECOVERY(W)         (!EpiW5CanAutoRecover((W)))
#define EPI_W5_RECOVER_GPU(W, OutWarm)  EpiWarmRestartFromWorker((W), (OutWarm))
#include "../epi_w5_worker.inc"

static __forceinline BOOLEAN EpiIsResidentKernelVa(_In_opt_ const VOID* P)
{
    return (reinterpret_cast<LONG_PTR>(P) < 0 && MmIsAddressValid(const_cast<PVOID>(P))) ? TRUE : FALSE;
}
#include "present_blt.inc"

// The scanned framebuffer of a VidPN source, NULL while it is not mapped or the source is not visible. ScanLock held.
static CURRENT_BDD_MODE* EpiScanMode(_In_ EPI_WDDM* W, UINT Source)
{
    CURRENT_BDD_MODE* m = W->Bdd->EpiModeMut(Source);
    return (m != NULL && m->FrameBuffer.Ptr != NULL && m->Flags.FrameBufferIsActive && !m->Flags.SourceNotVisible &&
            m->DispInfo.Pitch != 0) ? m : NULL;
}

static VOID EpiPresentCommand(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _In_ const EPI_PBLT_CMD* c)
{
    const LONGLONG t0 = KeQueryPerformanceCounter(NULL).QuadPart;
    KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);

    // Is the destination the primary on the screen? Both sides are compared as physical addresses. A flip that is
    // being written or not copied yet copies the whole primary after this queue has run.
    EPI_PBLT_FB fb = {};
    const LONG seq = ReadAcquire(&W->FlipSeq);
    const UINT source = W->Flip.Source;
    const ULONGLONG scanned = (W->Flip.Width != 0) ? EpiSegPa(W, W->Flip.Segment, W->Flip.Address) : 0;
    KeMemoryBarrier();
    if ((seq & 1) == 0 && ReadAcquire(&W->FlipSeq) == seq && scanned != 0 && EpiPbltPa(W, S, &c->Dst, 0) == scanned)
    {
        g_EpiPblt.FbRuns++;
        const CURRENT_BDD_MODE* m = EpiScanMode(W, source);
        if (m == NULL) { g_EpiPblt.FbHidden++; }
        else if (!W->W4b.Active || W->W4b.CurrentPa == W->W4b.BootFbPa)   // else the MDP reads the primary itself
        {
            fb.Ptr = static_cast<PUCHAR>(m->FrameBuffer.Ptr);
            fb.Width = min(m->DispInfo.Width, m->DispInfo.Pitch / 4);
            fb.Height = m->DispInfo.Height;
            fb.Pitch = m->DispInfo.Pitch;
        }
    }
    if (!EpiPbltRun(W, S, c, &fb)) { g_EpiPblt.RunBad++; }
    KeSetEvent(&W->ScanLock, 0, FALSE);

    LARGE_INTEGER f;
    const LONGLONG t1 = KeQueryPerformanceCounter(&f).QuadPart;
    const ULONG us = f.QuadPart ? (ULONG)((t1 - t0) * 1000000 / f.QuadPart) : 0;
    if (us > g_EpiPblt.MaxUs) { g_EpiPblt.MaxUs = us; }
}

static VOID EpiWddmExecute(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    if (S->Paging)
    {
        // The fence completes all the same, for the reasons given below. The failure goes to EpiDiag.
        const NTSTATUS st = EpiWddmRunPaging(W, S);
        if (!NT_SUCCESS(st))
        {
            if (W->PagingFails == 0) { W->PagingFirstStatus = st; W->PagingFirstFence = S->Fence; }
            ++W->PagingFails;
        }
        return;
    }
    if (S->Kind == EPI_DMA_PRESENT) { EpiWddmRunPresent(W, S); EPI_COUNT(W, PresentDone); return; }
    // The fence of a render command buffer that did not run still completes, and the failure goes to its context,
    // where user mode reads it (EPI_ESCAPE_CONTEXT_STATUS) and reports a lost device. The other two ways that WDDM
    // offers are worse here:
    //   - Not completing the fence makes dxgkrnl time out and call ResetEngine / ResetFromTimeout. That powers the GPU
    //     down until the next cold boot, so every later submission would time out as well, and dxgkrnl bugchecks at
    //     TdrLimitCount (5) timeouts in TdrLimitTime (60 s).
    //   - SubmitCommandVirtual may refuse malformed data with STATUS_INVALID_PARAMETER, but it runs before the
    //     mapping, mailbox and GPU results are known, and any other error status is a bugcheck.
    if (S->DmaVa != 0 && S->End != 0)
    {
        const NTSTATUS st = EpiW5Execute(W, S);
        if (!NT_SUCCESS(st)) { EpiRenderDropped(W, S->Render, st); }
    }
    EPI_COUNT(W, RenderDone);
}

// Section 9.21.97 W-3b-1: DMA_COMPLETED reported from the ISR (DIRQL; ISR calls are serialized, so one static
// notify block is enough; the worker's W->Notify is only used inside DxgkCbSynchronizeExecution).
static DXGKARGCB_NOTIFY_INTERRUPT_DATA g_W3bNotify;
static VOID EpiW3bNotifyIsr(_Inout_ EPI_WDDM* W, UINT Fence)
{
    if (InterlockedCompareExchange(&W->ResetNodeMask, 0, 0) & 1L) { return; }
    InterlockedExchange(&W->LastDoneFence[0], (LONG)Fence);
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
    if (EpiGpuQuarantined()) { return; }
    EpiW3Service(W);   // W-3b-2: owner failure / Close / no progress for 1 s drain the in-flight jobs
    for (;;)
    {
        KIRQL irql;
        KeAcquireSpinLock(&W->QueueLock, &irql);
        if (W->ResetState) { KeReleaseSpinLock(&W->QueueLock, irql); return; }
        UINT preemptNode = EPI_WDDM_NODES;
        UINT preemptFence = 0;
        for (UINT n = 0; n < EPI_WDDM_NODES; ++n)
        {
            if (W->PreemptPending[n])
            {
                W->PreemptPending[n] = FALSE;
                preemptNode = n;
                preemptFence = W->PreemptFence[n];
                break;
            }
        }
        if (preemptNode < EPI_WDDM_NODES)
        {
            // Everything still queued on this node was dropped by EpiWddmPreemptCommand; the buffer that was running
            // (if any) has completed. LastCompletedFenceId is filled in by EpiFenceFinalize, after any ISR report.
            KeReleaseSpinLock(&W->QueueLock, irql);
            if (preemptNode == 0) { EpiW3Drain(W); }   // W-3b-2: in-flight jobs on Node 0 are executed work
            EpiFencePrepare(W, DXGK_INTERRUPT_DMA_PREEMPTED, preemptFence, preemptNode);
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
        const UINT node = s->Node;
        const ULONG epoch = W->ResetEpoch[node];
        KeReleaseSpinLock(&W->QueueLock, irql);

        EpiWddmExecute(W, s);
        // The GMU may still reference these pages. Do not finish the range or signal its fence.
        if (EpiGpuQuarantined()) { return; }
        // W-3 opt-in (sections 9.21.96 / 9.21.97): once W-5a is active, GPU submissions already execute and
        // synchronize directly on the GPU, so skip redundant 5-DWORD W-3b-2 fence packets that would otherwise force
        // the very next W-5a/W-2b/W-3c job to stall in GmuW3PipeDrain. Drain any earlier W-3 jobs first so Node 0
        // fence order stays strictly monotonic.
        BOOLEAN byIsr = FALSE;
        if (!(InterlockedCompareExchange(&W->ResetNodeMask, 0, 0) & 1L) && node == 0)
        {
            if (EpiW5HasOpened())
            {
                EpiW3Drain(W);
            }
            else
            {
                byIsr = EpiW3Submit(W, s);
            }
        }

        KeAcquireSpinLock(&W->QueueLock, &irql);
        if (EpiGpuQuarantined()) { KeReleaseSpinLock(&W->QueueLock, irql); return; }
        const BOOLEAN report = (epoch == W->ResetEpoch[node]) ? TRUE : FALSE;   // not after ResetFromTimeout / ResetEngine
        const UINT fence = s->Fence;
        EpiFinishRange(s->Slot,s->Start,s->End,false);
        InsertTailList(&W->Free, &s->Entry);
        KeReleaseSpinLock(&W->QueueLock, irql);
        if (report && !byIsr)
        {
            EpiFencePrepare(W, DXGK_INTERRUPT_DMA_COMPLETED, fence, node);
            EpiWddmNotify(W);
            if (node == 0) { InterlockedExchange(&EPI_T(W, LastDoneFence), (LONG)fence); }
            EPI_COUNT(W, DmaCompleted);
        }
        if (W->W5YieldAfterRecover)
        {
            W->W5YieldAfterRecover = FALSE;
            KeAcquireSpinLock(&W->QueueLock, &irql);
            const BOOLEAN more = !IsListEmpty(&W->Queue);
            KeReleaseSpinLock(&W->QueueLock, irql);
            if (more) { KeSetEvent(&W->WorkEvent, 0, FALSE); }
            return;
        }
    }
}
