// SPDX-License-Identifier: MIT
// W-4b: zero-copy hardware MDP VIG0 scanout flip. Included by wddm/scanout_worker.inc (or host w4b_test.cxx).

static __forceinline ULONG EpiW4bRd(volatile ULONG* Base, ULONG ByteOff)
{
    return READ_REGISTER_ULONG(Base + ByteOff / 4);
}

static __forceinline VOID EpiW4bWr(volatile ULONG* Base, ULONG ByteOff, ULONG Val)
{
    WRITE_REGISTER_ULONG(Base + ByteOff / 4, Val);
}

static ULONG EpiW4bCheckHwPrecond(volatile ULONG* Vig0, volatile ULONG* Ctl0, volatile ULONG* Intf1, ULONG WantBootPa)
{
#ifndef EPI_W4B_HOST_TEST
    if (!EpiMdssGuardIsPowered(&g_EpiMdssGuard)) { return EPI_W4B_PRE_PIPE_OFF; }
#endif
    ULONG mask = 0;
    if (EpiW4bRd(Vig0, EPI_W4B_VIG0_SRC_SIZE) != EPI_W4B_WANT_SIZE) { mask |= EPI_W4B_PRE_SRC_SIZE; }
    if (EpiW4bRd(Vig0, EPI_W4B_VIG0_YSTRIDE0) != EPI_W4B_WANT_PITCH) { mask |= EPI_W4B_PRE_YSTRIDE; }
    if (EpiW4bRd(Vig0, EPI_W4B_VIG0_SRC0_ADDR) != WantBootPa) { mask |= EPI_W4B_PRE_BOOT_ADDR; }
    if ((EpiW4bRd(Ctl0, EPI_W4B_CTL0_FETCH_ACT) & EPI_W4B_FETCH_VIG0_BIT) == 0) { mask |= EPI_W4B_PRE_PIPE_OFF; }
    if ((EpiW4bRd(Intf1, EPI_W4B_INTF1_AUTOREF) & 0x80000000UL) == 0) { mask |= EPI_W4B_PRE_NO_AUTOREF; }
    return mask;
}

// Program VIG0 SRC0_ADDR + CTL0_FLUSH(VIG0). Returns the frame counter from before the write.
static ULONG EpiW4bProgram(EPI_W4B_STATE* S, ULONG TargetPa)
{
    const ULONG f0 = EpiW4bRd(S->Intf1, EPI_W4B_INTF1_FRAME);
    EpiW4bWr(S->Vig0, EPI_W4B_VIG0_SRC0_ADDR, TargetPa);
    KeMemoryBarrier();
    EpiW4bWr(S->Ctl0, EPI_W4B_CTL0_FLUSH, EPI_W4B_CTL_FLUSH_VIG0);
    KeMemoryBarrier();
    S->Trace.LastPa = TargetPa;
    return f0;
}

// Lock-free monotonic PresentId update (safe at DIRQL and PASSIVE_LEVEL).
// Prevents a stale pending flip from regressing CrtcPresentId after a newer plane-disable PresentId completes.
static __forceinline VOID EpiW4bPublishPresentId(volatile LONGLONG* CrtcPresentId, ULONGLONG PresentId)
{
    if (CrtcPresentId == NULL || PresentId == 0) { return; }
    LONGLONG cur = InterlockedCompareExchange64(CrtcPresentId, 0, 0);
    while (static_cast<ULONGLONG>(cur) < PresentId)
    {
        const LONGLONG prev = InterlockedCompareExchange64(CrtcPresentId, static_cast<LONGLONG>(PresentId), cur);
        if (prev == cur) { break; }
        cur = prev;
    }
}

// Starts a flip without waiting for it: the WDDM worker also feeds the GPU, so it must not sleep until the next frame.
// The worker holds ScanLock and nothing is pending. The frame counter is read after the flush: a frame that starts
// later shows the flip. Pending is set last, so that a VSync report in between leaves the flip to the next one.
static VOID EpiW4bBeginFlip(EPI_W4B_STATE* S, ULONG TargetPa, LONGLONG Address, ULONGLONG PresentId = 0)
{
    ULONGLONG qpc = 0;
    S->PendingAddress = Address;
    S->PendingPresentId = PresentId;
    S->PendingAt = KeQueryInterruptTimePrecise(&qpc);
    EpiW4bProgram(S, TargetPa);
    S->PendingFrame = EpiW4bRd(S->Intf1, EPI_W4B_INTF1_FRAME);
    S->CurrentPa = TargetPa;
    InterlockedExchange(&S->Pending, EPI_W4B_PENDING);
}

// Completes the pending flip when a frame has started since (epi_w4b.hxx), or in any case with Force (no register
// access). CrtcAddress is what the VSync reports to dxgkrnl. TRUE: nothing is pending. FALSE: not shown yet, or busy: the
// claim belongs to someone else (a report that never returns from a register read must not hold a thread with ScanLock).
// Called by the VSync report at DIRQL (ByIsr) and by threads that hold ScanLock.
static BOOLEAN EpiW4bTryComplete(EPI_W4B_STATE* S, volatile LONGLONG* CrtcAddress, BOOLEAN ByIsr, BOOLEAN Force,
                                 volatile LONGLONG* CrtcPresentId = NULL)
{
    ULONGLONG qpc = 0, begin = 0;
    for (;;)
    {
        const LONG old = InterlockedCompareExchange(&S->Pending, EPI_W4B_CLAIMED, EPI_W4B_PENDING);
        if (old == EPI_W4B_IDLE) { return TRUE; }
        if (old == EPI_W4B_PENDING) { break; }
        if (ByIsr) { return FALSE; }   // a thread is looking at it right now
        const ULONGLONG now = KeQueryInterruptTimePrecise(&qpc);
        if (begin == 0) { begin = now; }
        if (now - begin >= EPI_W4B_CLAIM_100NS) { return FALSE; }
        YieldProcessor();              // the VSync report, on another processor
    }
    if (!Force)
    {
        if (EpiW4bRd(S->Intf1, EPI_W4B_INTF1_FRAME) == S->PendingFrame)
        {
            if (ByIsr) { S->Trace.IsrSameFrame++; }
            InterlockedExchange(&S->Pending, EPI_W4B_PENDING);
            return FALSE;
        }
        S->Trace.Good++;
        if (ByIsr)
        {
            const ULONG us = static_cast<ULONG>((KeQueryInterruptTimePrecise(&qpc) - S->PendingAt) / 10);
            S->Trace.SumUs += us;
            if (us > S->Trace.MaxUs) { S->Trace.MaxUs = us; }
            S->Trace.IsrGood++;
        }
    }
    InterlockedExchange64(CrtcAddress, S->PendingAddress);
    EpiW4bPublishPresentId(CrtcPresentId, S->PendingPresentId);
    InterlockedExchange(&S->Pending, EPI_W4B_IDLE);
    return TRUE;
}

// The hardware does not latch the last flip. The counter is read first: the bit is then at least that old.
static BOOLEAN EpiW4bStuck(const EPI_W4B_STATE* S)
{
    if (S->CurrentPa == S->BootFbPa ||
        EpiW4bRd(S->Intf1, EPI_W4B_INTF1_FRAME) - S->PendingFrame < EPI_W4B_STUCK_FRAMES) { return FALSE; }
    return (EpiW4bRd(S->Ctl0, EPI_W4B_CTL0_FLUSH) & EPI_W4B_CTL_FLUSH_VIG0) != 0;
}

// Worker: waits for a flip that is still pending. FALSE: no frame started in time (with Force: the claim did not end).
static BOOLEAN EpiW4bFinishFlip(EPI_W4B_STATE* S, volatile LONGLONG* CrtcAddress, ULONG TimeoutMs,
                                BOOLEAN Force = FALSE, volatile LONGLONG* CrtcPresentId = NULL)
{
    for (ULONG ms = 0; !EpiW4bTryComplete(S, CrtcAddress, FALSE, Force, CrtcPresentId); ++ms)
    {
        if (ms >= TimeoutMs) { return FALSE; }
        LARGE_INTEGER delay;
        delay.QuadPart = -10000LL; // 1 ms
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    return TRUE;
}

// Program and wait until flush clears AND frame count advances by >= MinFrames.
static BOOLEAN EpiW4bProgramAndWait(EPI_W4B_STATE* S, ULONG TargetPa, ULONG MinFrames, ULONG TimeoutMs, ULONG* OutDelta)
{
    if (OutDelta != NULL) { *OutDelta = 0; }
    const ULONG f0 = EpiW4bProgram(S, TargetPa);

    BOOLEAN ok = FALSE;
    ULONG delta = 0;
    for (ULONG ms = 0; ms < TimeoutMs; ++ms)
    {
        const ULONG flush = EpiW4bRd(S->Ctl0, EPI_W4B_CTL0_FLUSH);
        const ULONG f1 = EpiW4bRd(S->Intf1, EPI_W4B_INTF1_FRAME);
        delta = f1 - f0;
        if ((flush & EPI_W4B_CTL_FLUSH_VIG0) == 0 && delta >= MinFrames)
        {
            if (EpiW4bRd(S->Vig0, EPI_W4B_VIG0_SRC0_ADDR) == TargetPa)
            {
                ok = TRUE;
                break;
            }
        }
        LARGE_INTEGER delay;
        delay.QuadPart = -10000LL; // 1 ms
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    if (OutDelta != NULL) { *OutDelta = delta; }
    if (ok) { S->CurrentPa = TargetPa; }
    return ok;
}

#ifndef EPI_W4B_HOST_TEST

// DIRQL, from the VSync report (epi_vsync.cxx), before it reads CrtcAddress / CrtcPresentId.
VOID EpiW4bVsync(_Inout_ EPI_W4B_STATE* S, _Inout_ volatile LONGLONG* CrtcAddress,
                 _Inout_opt_ volatile LONGLONG* CrtcPresentId)
{
    EpiW4bTryComplete(S, CrtcAddress, TRUE, FALSE, CrtcPresentId);
}

static BOOLEAN EpiW4bFlushIsr(_In_opt_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    return TRUE;
}

static VOID EpiW4bOpen(_Inout_ EPI_WDDM* W, _In_opt_ const EPI_HW_RESOURCES* Res, BOOLEAN Enabled)
{
    EPI_W4B_STATE* s = &W->W4b;
    RtlZeroMemory(s, sizeof(*s));
    s->Trace.Version = 2;
    s->Trace.Bytes = sizeof(s->Trace);
    s->Trace.BootFbPa = EPI_W4B_BOOT_FB_PA;
    s->Trace.VidMemPaLow = W->VidMemPa.LowPart;
    s->Trace.VidMemPaHigh = W->VidMemPa.HighPart;
    s->SafeToFreeVidMem = TRUE;
    if (!Enabled) { return; }

    ULONG pre = 0;
    if (Res == NULL || !Res->MdpFound || Res->MdpLength < EPI_W4B_INTF1_OFF + EPI_W4B_INTF1_SIZE)
    {
        pre |= EPI_W4B_PRE_NO_MDP;
    }
    const ULONGLONG basePa = static_cast<ULONGLONG>(W->VidMemPa.QuadPart);
    if (basePa == 0 || W->VidMemSize == 0 || basePa + W->VidMemSize > 0x100000000ULL)
    {
        pre |= EPI_W4B_PRE_ABOVE_4G;
    }
    if (pre != 0)
    {
        s->Trace.State = 3;
        s->Trace.PrecondMask = pre;
        return;
    }

    PHYSICAL_ADDRESS pa;
    pa.QuadPart = Res->MdpBase.QuadPart + EPI_W4B_VIG0_OFF;
    s->Vig0 = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, EPI_W4B_VIG0_SIZE, PAGE_READWRITE | PAGE_NOCACHE));
    pa.QuadPart = Res->MdpBase.QuadPart + EPI_W4B_CTL0_OFF;
    s->Ctl0 = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, EPI_W4B_CTL0_SIZE, PAGE_READWRITE | PAGE_NOCACHE));
    pa.QuadPart = Res->MdpBase.QuadPart + EPI_W4B_INTF1_OFF;
    s->Intf1 = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, EPI_W4B_INTF1_SIZE, PAGE_READONLY | PAGE_NOCACHE));
    if (s->Vig0 == NULL || s->Ctl0 == NULL || s->Intf1 == NULL)
    {
        if (s->Vig0 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Vig0), EPI_W4B_VIG0_SIZE); s->Vig0 = NULL; }
        if (s->Ctl0 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Ctl0), EPI_W4B_CTL0_SIZE); s->Ctl0 = NULL; }
        if (s->Intf1 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Intf1), EPI_W4B_INTF1_SIZE); s->Intf1 = NULL; }
        s->Trace.State = 3;
        s->Trace.PrecondMask = EPI_W4B_PRE_MAP_FAIL;
        return;
    }

    pre = EpiW4bCheckHwPrecond(s->Vig0, s->Ctl0, s->Intf1, EPI_W4B_BOOT_FB_PA);
    if (pre != 0)
    {
        MmUnmapIoSpace(const_cast<ULONG*>(s->Vig0), EPI_W4B_VIG0_SIZE); s->Vig0 = NULL;
        MmUnmapIoSpace(const_cast<ULONG*>(s->Ctl0), EPI_W4B_CTL0_SIZE); s->Ctl0 = NULL;
        MmUnmapIoSpace(const_cast<ULONG*>(s->Intf1), EPI_W4B_INTF1_SIZE); s->Intf1 = NULL;
        s->Trace.State = 3;
        s->Trace.PrecondMask = pre;
        return;
    }

    s->BootFbPa = EPI_W4B_BOOT_FB_PA;
    s->CurrentPa = EPI_W4B_BOOT_FB_PA;
    s->Active = TRUE;
    s->Trace.State = 1;
    InterlockedExchangePointer(&W->Vsync->Flip, s);
}

// FALSE: the MDP may still scan out VidMem, which then stays allocated.
static BOOLEAN EpiW4bRestoreBootFb(_Inout_ EPI_WDDM* W, _In_opt_ PUCHAR BootFbVa, ULONG MinFrames)
{
    EPI_W4B_STATE* s = &W->W4b;
    if (!s->Active) { return TRUE; }
    if (!EpiMdssGuardIsPowered(&g_EpiMdssGuard)) { return (s->CurrentPa == s->BootFbPa) ? TRUE : FALSE; }
    if (!EpiW4bFinishFlip(s, &W->Vsync->CrtcAddress, EPI_W4B_BUSY_MS, TRUE, &W->Vsync->CrtcPresentId))   // replaced by the restore
    {
        s->Trace.RestoreOk = 0;
        s->SafeToFreeVidMem = FALSE;
        return FALSE;
    }
    if (s->CurrentPa == s->BootFbPa)
    {
        s->SafeToFreeVidMem = TRUE;
        return TRUE;
    }
    if (BootFbVa != NULL && W->VidMem != NULL &&
        (ULONGLONG)s->CurrentOffset + EPI_W4B_WANT_BYTES <= W->VidMemSize)
    {
        RtlCopyMemory(BootFbVa, W->VidMem + s->CurrentOffset, EPI_W4B_WANT_BYTES);
        KeMemoryBarrier();
    }
    s->Trace.Restores++;
    const BOOLEAN ok = EpiW4bProgramAndWait(s, s->BootFbPa, MinFrames, 120, NULL);
    s->Trace.RestoreOk = ok ? 1UL : 0UL;
    s->SafeToFreeVidMem = ok;
    return ok;
}

static VOID EpiW4bFlipFailed(_Inout_ EPI_W4B_STATE* S)
{
    S->Trace.Timeouts++;
    S->Disabled = TRUE;
}

// Worker, every loop (at least once a second): a flip that the hardware never shows, with no other flip behind it.
// The rescan copies the primary to the boot framebuffer and restores it. VSync off: nobody waits for the flip, and the
// display may be powered down.
static VOID EpiW4bService(_Inout_ EPI_WDDM* W)
{
    EPI_W4B_STATE* s = &W->W4b;
    if (!s->Active || s->Disabled || s->CurrentPa == s->BootFbPa || !W->Vsync->Enabled) { return; }
    if (!EpiMdssGuardIsPowered(&g_EpiMdssGuard)) { return; }
    ULONGLONG qpc = 0;
    if (KeQueryInterruptTimePrecise(&qpc) - s->PendingAt < EPI_W4B_TIMEOUT_MS * 10000ULL) { return; }
    KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
    if (!EpiW4bFinishFlip(s, &W->Vsync->CrtcAddress, EPI_W4B_BUSY_MS, FALSE, &W->Vsync->CrtcPresentId) || EpiW4bStuck(s))
    {
        EpiW4bFlipFailed(s);
        InterlockedExchange(&W->ScanForce, 1);
    }
    KeSetEvent(&W->ScanLock, 0, FALSE);
}

// Attempt zero-copy MDP VIG0 flip to VidMem+SrcOffset. Caller holds ScanLock at PASSIVE_LEVEL. TRUE: the flip is
// pending, and its completion sets CrtcAddress to Address.
static BOOLEAN EpiW4bScanout(_Inout_ EPI_WDDM* W, LONGLONG Address, ULONG Width, ULONG Height, ULONG Pitch,
                             _In_opt_ PUCHAR BootFbVa, ULONG FbWidth, ULONG FbHeight, ULONG FbPitch,
                             ULONGLONG PresentId = 0)
{
    EPI_W4B_STATE* s = &W->W4b;
    if (!s->Active || s->Disabled || !EpiMdssGuardIsPowered(&g_EpiMdssGuard)) { return FALSE; }
    if (Width != EPI_W4B_WANT_WIDTH || Height != EPI_W4B_WANT_HEIGHT || Pitch != EPI_W4B_WANT_PITCH ||
        FbWidth != EPI_W4B_WANT_WIDTH || FbHeight != EPI_W4B_WANT_HEIGHT || FbPitch != EPI_W4B_WANT_PITCH)
    {
        return FALSE;
    }
    const ULONG SrcOffset = static_cast<ULONG>(Address);
    const ULONGLONG pa = static_cast<ULONGLONG>(W->VidMemPa.QuadPart) + SrcOffset;
    if ((pa & 0xFFULL) != 0 || (ULONGLONG)SrcOffset + EPI_W4B_WANT_BYTES > W->VidMemSize ||
        pa + EPI_W4B_WANT_BYTES > 0x100000000ULL)
    {
        return FALSE;
    }

    // dxgkrnl sends the next flip after it has seen the previous one complete, so this normally does not wait.
    if (!EpiW4bFinishFlip(s, &W->Vsync->CrtcAddress, EPI_W4B_TIMEOUT_MS, FALSE, &W->Vsync->CrtcPresentId) || EpiW4bStuck(s))
    {
        EpiW4bFlipFailed(s);
        EpiW4bRestoreBootFb(W, BootFbVa, 2);
        return FALSE;
    }

    // VidMem is allocated MmWriteCombined (Normal Non-Cacheable) and primaries are never cached;
    // drain write-combining store buffers to DRAM before non-coherent MDP VIG0 reads them.
#ifdef _M_ARM64
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif

    s->Trace.Flips++;
    s->SafeToFreeVidMem = FALSE;
    s->CurrentOffset = SrcOffset;
    EpiW4bBeginFlip(s, static_cast<ULONG>(pa), Address, PresentId);
    return TRUE;
}

static VOID EpiW4bClose(_Inout_ EPI_WDDM* W)
{
    EPI_W4B_STATE* s = &W->W4b;
    if (!s->Active) { return; }
    PUCHAR fbVa = NULL;
    CURRENT_BDD_MODE* m = (W->Bdd != NULL) ? W->Bdd->EpiModeMut(0) : NULL;
    if (m != NULL && m->FrameBuffer.Ptr != NULL && m->Flags.FrameBufferIsActive &&
        m->DispInfo.Width == EPI_W4B_WANT_WIDTH && m->DispInfo.Height == EPI_W4B_WANT_HEIGHT &&
        m->DispInfo.Pitch == EPI_W4B_WANT_PITCH)
    {
        fbVa = static_cast<PUCHAR>(m->FrameBuffer.Ptr);
    }
    // Wait >= 2 VSync frames after restoring 0xE1000000 before VidMem can be freed.
    EpiW4bRestoreBootFb(W, fbVa, 2);
    // VSyncs go on until EpiVsyncStop: no report may use this state or the registers any more. When the call fails the
    // interrupt object is gone and there are no reports.
    BOOLEAN ret = FALSE;
    InterlockedExchangePointer(&W->Vsync->Flip, NULL);
    W->Dxgk->DxgkCbSynchronizeExecution(W->Dxgk->DeviceHandle, EpiW4bFlushIsr, NULL, 0, &ret);
    if (s->Vig0 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Vig0), EPI_W4B_VIG0_SIZE); s->Vig0 = NULL; }
    if (s->Ctl0 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Ctl0), EPI_W4B_CTL0_SIZE); s->Ctl0 = NULL; }
    if (s->Intf1 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Intf1), EPI_W4B_INTF1_SIZE); s->Intf1 = NULL; }
    s->Active = FALSE;
    s->Trace.State = 2;
}

#endif // !EPI_W4B_HOST_TEST
