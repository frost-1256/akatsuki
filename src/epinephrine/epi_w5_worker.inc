// SPDX-License-Identifier: MIT
// W-5a worker side: mailbox and user-mode PM4 IB1 dispatch from WDDM SubmitCommandVirtual.
// Included by wddm/queue.inc and tools/smmu_test/w5_test.cxx.
// Includer provides: EPI_WDDM (with W5 trace), EPI_DMA_SUB, EpiVaMap, EpiUnmapPage, EpiW2Cache,
// EpiGpuSessionWake.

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

VOID EpiW5Complete(const EPI_W5_JOB* Job)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    if (g_W5Request != NULL && g_W5Taken)
    {
        g_W5Request->Job.Status = (Job != NULL && Job->Status != STATUS_PENDING) ? Job->Status : STATUS_UNSUCCESSFUL;
        g_W5Request->Job.GpuUs = (Job != NULL) ? Job->GpuUs : 0;
        g_W5Request->Job.CpProtect = (Job != NULL) ? Job->CpProtect : 0;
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

// Validate that every page of [IbVa, IbVa + IbBytes) is mapped in the submitting context's GpuMmu
// page table and clean its CPU cache lines so Adreno CP fetches fresh PM4 words written by user mode.
static BOOLEAN EpiW5PrepareIb(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, ULONGLONG IbVa, ULONG IbBytes)
{
    ULONGLONG va = IbVa;
    ULONG left = IbBytes;
    while (left != 0)
    {
        const ULONG pageLeft = PAGE_SIZE - static_cast<ULONG>(va & (PAGE_SIZE - 1));
        const ULONG chunk = (left < pageLeft) ? left : pageLeft;
        BOOLEAN mapped = FALSE;
        ULONGLONG leaf = 0;
        PUCHAR p = EpiVaMap(W, S, va, 2, &mapped, &leaf);
        if (p == NULL) { return FALSE; }
        EpiW2Cache(p, chunk, FALSE);
        EpiUnmapPage(W, 2, p - (va & (PAGE_SIZE - 1)), mapped);
        va += chunk;
        left -= chunk;
    }
    return TRUE;
}

// Executes a user-mode virtual render command buffer (PM4 IB1) on the GPU owner thread when W-5a is open.
// Returns TRUE if the GPU owner executed the IB1 cleanly; FALSE if skipped or failed.
static BOOLEAN EpiW5Execute(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    if (W == NULL || S == NULL || S->Paging || S->Kind != EPI_DMA_RENDER || S->DmaVa == 0 || S->End == 0)
    {
        return FALSE;
    }

    KIRQL irql;
    KeAcquireSpinLock(&g_W5Lock, &irql);
    const BOOLEAN open = g_W5Open && g_W5Request == NULL;
    const BOOLEAN ever = g_W5EverOpened;
    KeReleaseSpinLock(&g_W5Lock, irql);

    if (!open || W->W5.Disabled)
    {
        if (ever) { InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Skipped)); }
        return FALSE;
    }

    const ULONG ibBytes = S->End;
    if (S->RootSeg != 0 || S->RootOffset == 0 || (S->RootOffset & 511ULL) != 0 ||
        S->RootOffset >= EPI_W5_VA_LIMIT ||
        (S->DmaVa & 3ULL) != 0 || S->DmaVa >= EPI_W5_VA_LIMIT ||
        ibBytes < 4UL || (ibBytes & 3UL) != 0 || ibBytes > EPI_W5_MAX_IB_BYTES ||
        ibBytes > EPI_W5_VA_LIMIT - S->DmaVa)
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Skipped));
        return FALSE;
    }

    if (!EpiW5PrepareIb(W, S, S->DmaVa, ibBytes))
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.MapFail));
        return FALSE;
    }

    EPI_W5_REQUEST req = {};
    KeInitializeEvent(&req.Done, NotificationEvent, FALSE);
    req.Job.RootPa = S->RootOffset;
    req.Job.IbVa = S->DmaVa;
    req.Job.IbDwords = ibBytes / 4UL;
    req.Job.SubmissionFenceId = S->Fence;
    req.Job.Flags = 0;
    req.Job.Status = STATUS_PENDING;

    KeAcquireSpinLock(&g_W5Lock, &irql);
    const BOOLEAN queued = g_W5Open && g_W5Request == NULL;
    if (queued) { g_W5Request = &req; g_W5Taken = FALSE; }
    KeReleaseSpinLock(&g_W5Lock, irql);
    if (!queued)
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Skipped));
        return FALSE;
    }

    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Jobs));
    EpiGpuSessionWake();
    // No timeout: the process page tables and IB1 pages stay live until the owner completes or detaches.
    KeWaitForSingleObject(&req.Done, Executive, KernelMode, FALSE, NULL);

    if (NT_SUCCESS(req.Job.Status))
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Good));
        return TRUE;
    }

    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W5.Failed));
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&W->W5.Disabled), 1);
    return FALSE;
}
