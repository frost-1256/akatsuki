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
    ULONG mask = 0;
    if (EpiW4bRd(Vig0, EPI_W4B_VIG0_SRC_SIZE) != EPI_W4B_WANT_SIZE) { mask |= EPI_W4B_PRE_SRC_SIZE; }
    if (EpiW4bRd(Vig0, EPI_W4B_VIG0_YSTRIDE0) != EPI_W4B_WANT_PITCH) { mask |= EPI_W4B_PRE_YSTRIDE; }
    if (EpiW4bRd(Vig0, EPI_W4B_VIG0_SRC0_ADDR) != WantBootPa) { mask |= EPI_W4B_PRE_BOOT_ADDR; }
    if ((EpiW4bRd(Ctl0, EPI_W4B_CTL0_FETCH_ACT) & EPI_W4B_FETCH_VIG0_BIT) == 0) { mask |= EPI_W4B_PRE_PIPE_OFF; }
    if ((EpiW4bRd(Intf1, EPI_W4B_INTF1_AUTOREF) & 0x80000000UL) == 0) { mask |= EPI_W4B_PRE_NO_AUTOREF; }
    return mask;
}

// Program VIG0 SRC0_ADDR + CTL0_FLUSH(VIG0) and wait until flush clears AND frame count advances by >= MinFrames.
static BOOLEAN EpiW4bProgramAndWait(EPI_W4B_STATE* S, ULONG TargetPa, ULONG MinFrames, ULONG TimeoutMs, ULONG* OutDelta)
{
    if (OutDelta != NULL) { *OutDelta = 0; }
    const ULONG f0 = EpiW4bRd(S->Intf1, EPI_W4B_INTF1_FRAME);
    EpiW4bWr(S->Vig0, EPI_W4B_VIG0_SRC0_ADDR, TargetPa);
    KeMemoryBarrier();
    EpiW4bWr(S->Ctl0, EPI_W4B_CTL0_FLUSH, EPI_W4B_CTL_FLUSH_VIG0);
    KeMemoryBarrier();
    S->Trace.LastPa = TargetPa;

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

static VOID EpiW4bOpen(_Inout_ EPI_WDDM* W, _In_opt_ const EPI_HW_RESOURCES* Res, BOOLEAN Enabled)
{
    EPI_W4B_STATE* s = &W->W4b;
    RtlZeroMemory(s, sizeof(*s));
    s->Trace.Version = 1;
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
}

static BOOLEAN EpiW4bRestoreBootFb(_Inout_ EPI_WDDM* W, _In_opt_ PUCHAR BootFbVa, ULONG MinFrames)
{
    EPI_W4B_STATE* s = &W->W4b;
    if (!s->Active) { return TRUE; }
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

// Attempt zero-copy MDP VIG0 flip to VidMem+SrcOffset. Caller holds ScanLock at PASSIVE_LEVEL.
static BOOLEAN EpiW4bScanout(_Inout_ EPI_WDDM* W, ULONG SrcOffset, ULONG Width, ULONG Height, ULONG Pitch,
                             _In_opt_ PUCHAR BootFbVa, ULONG FbWidth, ULONG FbHeight, ULONG FbPitch)
{
    EPI_W4B_STATE* s = &W->W4b;
    if (!s->Active || s->Disabled) { return FALSE; }
    if (Width != EPI_W4B_WANT_WIDTH || Height != EPI_W4B_WANT_HEIGHT || Pitch != EPI_W4B_WANT_PITCH ||
        FbWidth != EPI_W4B_WANT_WIDTH || FbHeight != EPI_W4B_WANT_HEIGHT || FbPitch != EPI_W4B_WANT_PITCH)
    {
        return FALSE;
    }
    const ULONGLONG pa = static_cast<ULONGLONG>(W->VidMemPa.QuadPart) + SrcOffset;
    if ((pa & 0xFFULL) != 0 || (ULONGLONG)SrcOffset + EPI_W4B_WANT_BYTES > W->VidMemSize ||
        pa + EPI_W4B_WANT_BYTES > 0x100000000ULL)
    {
        return FALSE;
    }

    // VidMem is allocated MmWriteCombined (Normal Non-Cacheable) and primaries are never cached;
    // drain write-combining store buffers to DRAM before non-coherent MDP VIG0 reads them.
#ifdef _M_ARM64
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif

    LARGE_INTEGER freq;
    const LONGLONG t0 = KeQueryPerformanceCounter(&freq).QuadPart;
    s->Trace.Flips++;
    s->SafeToFreeVidMem = FALSE;
    const BOOLEAN ok = EpiW4bProgramAndWait(s, static_cast<ULONG>(pa), 1, 60, NULL);
    const LONGLONG t1 = KeQueryPerformanceCounter(NULL).QuadPart;
    const ULONG us = freq.QuadPart ? static_cast<ULONG>((t1 - t0) * 1000000ULL / static_cast<ULONGLONG>(freq.QuadPart)) : 0;
    s->Trace.SumUs += us;
    if (us > s->Trace.MaxUs) { s->Trace.MaxUs = us; }
    if (ok)
    {
        s->CurrentOffset = SrcOffset;
        s->Trace.Good++;
        return TRUE;
    }
    s->Trace.Timeouts++;
    s->Disabled = TRUE;
    EpiW4bRestoreBootFb(W, BootFbVa, 2);
    return FALSE;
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
    if (s->Vig0 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Vig0), EPI_W4B_VIG0_SIZE); s->Vig0 = NULL; }
    if (s->Ctl0 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Ctl0), EPI_W4B_CTL0_SIZE); s->Ctl0 = NULL; }
    if (s->Intf1 != NULL) { MmUnmapIoSpace(const_cast<ULONG*>(s->Intf1), EPI_W4B_INTF1_SIZE); s->Intf1 = NULL; }
    s->Active = FALSE;
    s->Trace.State = 2;
}

#endif // !EPI_W4B_HOST_TEST
