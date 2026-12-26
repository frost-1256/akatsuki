// SPDX-License-Identifier: MIT
// W-4a worker side: mailbox and GPU 2D-blit scanout dispatch from W->VidMem to UEFI framebuffer.
// Included by wddm/scanout_worker.inc and tools/smmu_test/w4a_test.cxx.
// Includer provides: EPI_WDDM (with VidMem, VidMemSize, W4aTrace), EpiW4aCleanVidMem, EpiGpuSessionWake.

static KSPIN_LOCK g_W4aLock = 0;
static ULONG      g_W4aVidMemSize = 0; // nonzero while open
static BOOLEAN    g_W4aEverOpened = FALSE;
static BOOLEAN    g_W4aTaken = FALSE;
struct EPI_W4A_REQUEST { EPI_W4A_JOB Job; KEVENT Done; };
static EPI_W4A_REQUEST* g_W4aRequest = NULL;

VOID EpiW4aOpen(ULONG VidMemSize)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W4aLock, &irql);
    g_W4aVidMemSize = VidMemSize;
    g_W4aEverOpened = TRUE;
    KeReleaseSpinLock(&g_W4aLock, irql);
}

BOOLEAN EpiW4aTake(EPI_W4A_JOB* Job)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W4aLock, &irql);
    const BOOLEAN take = g_W4aVidMemSize != 0 && g_W4aRequest != NULL && !g_W4aTaken;
    if (take) { *Job = g_W4aRequest->Job; g_W4aTaken = TRUE; }
    KeReleaseSpinLock(&g_W4aLock, irql);
    return take;
}

BOOLEAN EpiW4aWaiting(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W4aLock, &irql);
    const BOOLEAN waiting = g_W4aVidMemSize != 0 && g_W4aRequest != NULL && !g_W4aTaken;
    KeReleaseSpinLock(&g_W4aLock, irql);
    return waiting;
}

VOID EpiW4aComplete(const EPI_W4A_JOB* Job)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W4aLock, &irql);
    if (g_W4aRequest != NULL && g_W4aTaken)
    {
        g_W4aRequest->Job.Status = (Job->Status == STATUS_PENDING) ? STATUS_UNSUCCESSFUL : Job->Status;
        g_W4aRequest->Job.GpuUs = Job->GpuUs;
        KeSetEvent(&g_W4aRequest->Done, 0, FALSE);
        g_W4aRequest = NULL;
        g_W4aTaken = FALSE;
    }
    KeReleaseSpinLock(&g_W4aLock, irql);
}

VOID EpiW4aStopAccepting(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W4aLock, &irql);
    g_W4aVidMemSize = 0;
    KeReleaseSpinLock(&g_W4aLock, irql);
}

VOID EpiW4aClose(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W4aLock, &irql);
    g_W4aVidMemSize = 0;
    if (g_W4aRequest != NULL)
    {
        g_W4aRequest->Job.Status = STATUS_CANCELLED;
        KeSetEvent(&g_W4aRequest->Done, 0, FALSE);
        g_W4aRequest = NULL;
        g_W4aTaken = FALSE;
    }
    KeReleaseSpinLock(&g_W4aLock, irql);
}

// Verify 9 sample pixels (top/middle/bottom rows x left/center/right columns) read back from the framebuffer.
static BOOLEAN EpiW4aVerifySamples(_In_ const UCHAR* Src, ULONG SrcPitch, _In_ const volatile UCHAR* Dst,
                                   ULONG DstPitch, ULONG Width, ULONG Height)
{
    const ULONG ys[3] = { 0UL, Height / 2UL, Height - 1UL };
    const ULONG xs[3] = { 0UL, Width / 2UL, Width - 1UL };
    for (ULONG iy = 0; iy < 3; ++iy)
    {
        const ULONG* sRow = reinterpret_cast<const ULONG*>(Src + static_cast<SIZE_T>(ys[iy]) * SrcPitch);
        const volatile ULONG* dRow = reinterpret_cast<const volatile ULONG*>(Dst + static_cast<SIZE_T>(ys[iy]) * DstPitch);
        for (ULONG ix = 0; ix < 3; ++ix)
        {
            if (dRow[xs[ix]] != sRow[xs[ix]]) { return FALSE; }
        }
    }
    return TRUE;
}

// Attempts GPU 2D-blit scanout for a full-screen VidMem primary.
// Returns TRUE when completed and verified by GPU; FALSE when caller must run CPU RtlCopyMemory fallback.
static BOOLEAN EpiW4aScanout(_Inout_ EPI_WDDM* W, ULONG SrcOffset, ULONG Width, ULONG Height, ULONG SrcPitch,
                             _In_ PUCHAR FbPtr, ULONG FbWidth, ULONG FbHeight, ULONG FbPitch)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_W4aLock, &irql);
    const ULONG vmSize = g_W4aVidMemSize;
    const BOOLEAN open = vmSize != 0 && g_W4aRequest == NULL;
    const BOOLEAN ever = g_W4aEverOpened;
    KeReleaseSpinLock(&g_W4aLock, irql);

    if (!open || W->W4a.Disabled)
    {
        if (ever) { InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W4a.CpuFallback)); }
        return FALSE;
    }

    const ULONG expectedBytes = 1080UL * 2400UL * 4UL;
    if (W->VidMem == NULL || FbPtr == NULL ||
        Width != 1080UL || Height != 2400UL || SrcPitch != 4320UL ||
        FbWidth != 1080UL || FbHeight != 2400UL || FbPitch != 4320UL ||
        (SrcOffset & 3UL) != 0 ||
        SrcOffset > W->VidMemSize || expectedBytes > W->VidMemSize - SrcOffset ||
        SrcOffset > vmSize || expectedBytes > vmSize - SrcOffset)
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W4a.CpuFallback));
        return FALSE;
    }

    // Flush CPU cache lines of the VidMem source so GPU (SMMU non-cacheable) reads current pixels.
    EpiW4aCleanVidMem(W->VidMem + SrcOffset, expectedBytes);

    EPI_W4A_REQUEST req = {};
    KeInitializeEvent(&req.Done, NotificationEvent, FALSE);
    req.Job.SrcOffset = SrcOffset;
    req.Job.Bytes = expectedBytes;
    req.Job.Width = Width;
    req.Job.Height = Height;
    req.Job.SrcPitch = SrcPitch;
    req.Job.DstPitch = FbPitch;
    req.Job.Status = STATUS_PENDING;

    KeAcquireSpinLock(&g_W4aLock, &irql);
    const BOOLEAN queued = g_W4aVidMemSize != 0 && g_W4aRequest == NULL &&
                           SrcOffset <= g_W4aVidMemSize && expectedBytes <= g_W4aVidMemSize - SrcOffset;
    if (queued) { g_W4aRequest = &req; g_W4aTaken = FALSE; }
    KeReleaseSpinLock(&g_W4aLock, irql);
    if (!queued)
    {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W4a.CpuFallback));
        return FALSE;
    }

    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W4a.Jobs));
    EpiGpuSessionWake();
    // No timeout: VidMem remains referenced by GPU until owner completes or detaches.
    KeWaitForSingleObject(&req.Done, Executive, KernelMode, FALSE, NULL);

    if (NT_SUCCESS(req.Job.Status))
    {
        KeMemoryBarrier();
        if (EpiW4aVerifySamples(W->VidMem + SrcOffset, SrcPitch, FbPtr, FbPitch, Width, Height))
        {
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W4a.Good));
            return TRUE;
        }
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W4a.VerifyFail));
    }

    // Failure or sample mismatch: disable W-4a for this adapter and let caller redraw on CPU.
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&W->W4a.Redo));
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&W->W4a.Disabled), 1);
    return FALSE;
}
