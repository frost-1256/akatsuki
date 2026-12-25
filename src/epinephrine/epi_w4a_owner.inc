// SPDX-License-Identifier: MIT
// W-4a owner: GPU 2D-blit scanout from boot-mapped VidMem (0x80000000, RO) to
// boot-mapped UEFI framebuffer (GMU_P2_FB_IOVA 0x72000000, PA 0xE1000000, RW).
// Independent PM4 construction reusing A6xx R32_UINT 2D-blit register facts from W-3c.
// Included by runtime/fences.inc after epi_w3c_owner.inc. PASSIVE_LEVEL, serialized by GMU owner.

static BOOLEAN GmuW4aPlan(GMU_TEST* S, ULONGLONG VidMemPa, SIZE_T VidMemSize)
{
    if (S == NULL || VidMemPa == 0 || VidMemSize == 0 || VidMemSize > 0x10000000ULL ||
        (VidMemPa & 0xFFFULL) != 0 || (VidMemSize & 0xFFFULL) != 0 ||
        VidMemPa >= (1ULL << 36) || VidMemSize > (1ULL << 36) - VidMemPa ||
        S->Count == EPI_GMU_MAX_REGIONS)
    {
        return FALSE;
    }
    const ULONGLONG iova = EPI_W4A_VIDMEM_IOVA;
    const ULONGLONG end = iova + VidMemSize;
    if (end > (1ULL << 32)) { return FALSE; }
    for (ULONG i = 0; i < S->Count; ++i)
    {
        const GMU_REGION* r = &S->Regions[i];
        if (iova < static_cast<ULONGLONG>(r->Iova) + r->Size && r->Iova < end) { return FALSE; }
    }
    GMU_REGION* r = &S->Regions[S->Count++];
    r->Iova = static_cast<ULONG>(iova);
    r->Size = static_cast<ULONG>(VidMemSize);
    r->Flags = EPI_SMMU_READ; // minimum privilege: GPU scanout only reads VidMem
    r->Va = NULL;
    r->Pa.QuadPart = VidMemPa;
    r->Mapped = FALSE;
    r->External = TRUE;
    S->W4a.VidMemPa = VidMemPa;
    S->W4a.VidMemSize = static_cast<ULONG>(VidMemSize);
    S->W4a.Trace.VidMemIova = r->Iova;
    S->W4a.Trace.VidMemSize = r->Size;
    S->W4a.Trace.VidMemPaLow = static_cast<ULONG>(VidMemPa);
    S->W4a.Trace.VidMemPaHigh = static_cast<ULONG>(VidMemPa >> 32);
    return TRUE;
}

static VOID GmuW4aDiag(GMU_TEST* S, HANDLE Diag)
{
    if (!S->W4a.Enabled) { return; }
    S->W4a.Trace.Version = 1;
    S->W4a.Trace.Bytes = sizeof(S->W4a.Trace);
    EpiSetValue(Diag, L"GpuWddmScanout", REG_BINARY, &S->W4a.Trace, sizeof(S->W4a.Trace));
}

// Build one linear R32_UINT 2D-blit chunk under boot root (ASID1, no TTBR0 switch).
static ULONG GmuW4aBuild(GMU_W3C_WORK* W, ULONGLONG Dst, ULONGLONG Src, ULONGLONG Left, BOOLEAN First)
{
    W->Count = 0;
    const ULONG dx = static_cast<ULONG>(Dst & 63) / 4;
    const ULONG sx = static_cast<ULONG>(Src & 63) / 4;
    ULONGLONG count = Left / 4;
    if (count > 0x4000 - dx) { count = 0x4000 - dx; }
    if (count > 0x4000 - sx) { count = 0x4000 - sx; }
    const ULONG width = static_cast<ULONG>(count);
    if (First)
    {
        // Flush stale CCU lines and invalidate UCHE so VidMem reads see cleaned RAM.
        GmuW3cFlush(W);
        GmuW3cEvent(W, 0x31);
        GmuW3cIdle(W);
    }
    W->PartialFlush = (Dst & 63) != 0 || ((count * 4) & 63) != 0;
    if (W->PartialFlush) { GmuW3cFlush(W); }
    GmuW3cReg(W, 0x8E07, 0x10000000); // sysmem CCU mode
    GmuW3cReg(W, 0x8C01, 0);          // no blend/ROP
    const ULONG control = (7UL << 24) | (15UL << 20) | (0x4BUL << 8); // R32_UINT COPY
    GmuW3cReg(W, 0x8C00, control);
    GmuW3cReg(W, 0x8400, control);
    GmuW3cReg(W, 0xACC0, 0xF000 | (0x4BUL << 3) | (2UL << 1)); // UINT output, R32_UINT, RGBA mask
    GmuW3cReg(W, 0xB4C0, 0x0050004B); // linear R32_UINT texture source
    GmuW3cReg(W, 0xB4C1, (sx + width) | (1UL << 15));
    GmuW3cReg(W, 0xB4C2, static_cast<ULONG>(Src & ~63ULL));
    GmuW3cReg(W, 0xB4C3, static_cast<ULONG>(Src >> 32));
    GmuW3cReg(W, 0xB4C4, 0);
    GmuW3cReg(W, 0x8401, sx << 8);
    GmuW3cReg(W, 0x8402, (sx + width - 1) << 8);
    GmuW3cReg(W, 0x8403, 0);
    GmuW3cReg(W, 0x8404, 0);
    GmuW3cReg(W, 0x8C17, 0x4B);
    GmuW3cReg(W, 0x8C18, static_cast<ULONG>(Dst & ~63ULL));
    GmuW3cReg(W, 0x8C19, static_cast<ULONG>(Dst >> 32));
    GmuW3cReg(W, 0x8C1A, 0);
    GmuW3cReg(W, 0x8405, dx);
    GmuW3cReg(W, 0x8406, dx + width - 1);
    GmuW3cIdle(W);
    GmuW3cPkt(W, 0x2C, 1);
    GmuW3cPut(W, 3); // CP_BLIT SCALE
    GmuW3cStamp(W, 0x1D, 12, 0); // PC_CCU_FLUSH_COLOR_TS
    GmuW3cIdle(W);
    GmuW3cStamp(W, 4, 8, 1);     // CACHE_FLUSH_TS to fence page DWORD2 (non-IRQ)
    GmuW3cIdle(W);
    return width * 4;
}

static NTSTATUS GmuW4aPacket(GMU_P2_CTX* X, volatile ULONG* Done)
{
    GMU_W3C_WORK* scratch = &X->S->W3c;
    GMU_W4A_WORK* w = &X->S->W4a;
    if (scratch->Count == 0 || scratch->Count > RTL_NUMBER_OF(scratch->Words)) { return STATUS_INVALID_PARAMETER; }
    if (w->Issued && GmuW3Now() - w->Begin >= 1000000) { X->G->Cp.Reason = 16; return STATUS_IO_TIMEOUT; }
    NTSTATUS st = GmuP1Live(X->S, X->Cc, X->T, X->G, X->Cp, X->Gpu, X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    const ULONG pos = GmuW3PipeTail(X);
    const ULONG target = (pos + scratch->Count) % 4096;
    GMU_G2_TRACE* c = &X->G->Cp;
    if (c->Rptr != pos || c->WptrAfter != pos || c->ShadowAfter != pos ||
        READ_REGISTER_ULONG(X->Cp + 0x12A) != 0 || (READ_REGISTER_ULONG(X->Gpu + 0x210) & ~1UL))
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    *Done = 0;
    KeMemoryBarrier();
    for (ULONG i = 0; i < scratch->Count; ++i) { X->Words[(pos + i) % 4096] = scratch->Words[i]; }
    KeMemoryBarrier();
    for (ULONG i = 0; i < scratch->Count; ++i)
    {
        if (X->Words[(pos + i) % 4096] != scratch->Words[i]) { return STATUS_IO_DEVICE_ERROR; }
    }
    const ULONGLONG ahb = KeQueryInterruptTime();
    if (!w->Issued) { w->Begin = GmuW3Now(); w->Issued = TRUE; }
    X->W->W2Extra += scratch->Count;
    X->S->Pipe.Initialized = FALSE;
    ++w->Trace.Blits;
    WRITE_REGISTER_ULONG(X->Cp + 7, target);
    ++c->WptrWrites;
    st = GmuP1Ahb(X->S, X->Cc, X->T, X->G, X->Cp, X->Gpu, X->Shadow, target, ahb);
    while (NT_SUCCESS(st))
    {
        st = GmuP1Live(X->S, X->Cc, X->T, X->G, X->Cp, X->Gpu, X->Shadow);
        if (!NT_SUCCESS(st)) { break; }
        ULONG fsr = 0, syn = 0;
        ULONGLONG faultAddr = 0;
        st = EpiSmmuQueryBankFault(X->S->Smmu, 0, &fsr, &faultAddr, &syn);
        if (!NT_SUCCESS(st)) { break; }
        if (fsr & EPI_SMMU_FSR_FAULT_MASK) { st = STATUS_IO_DEVICE_ERROR; break; }
        KeMemoryBarrier();
        const ULONG seen = *Done;
        const bool expired = GmuW3Now() - w->Begin >= 1000000;
        if (expired) { c->Reason = 16; st = STATUS_IO_TIMEOUT; break; }
        if (seen == 1 && c->Rptr == target && c->WptrAfter == target && c->ShadowAfter == target &&
            READ_REGISTER_ULONG(X->Cp + 0x12A) == 0 && !(READ_REGISTER_ULONG(X->Gpu + 0x210) & ~1UL))
        {
            break;
        }
        KeStallExecutionProcessor(20);
    }
    w->Job.GpuUs = GmuA1Us(GmuW3Now() - w->Begin);
    return st;
}

static NTSTATUS GmuW4aRun(GMU_P2_CTX* X, EPI_W4A_JOB* J)
{
    GMU_W4A_WORK* w = &X->S->W4a;
    ++w->Trace.Jobs;
    w->Issued = FALSE;
    J->GpuUs = 0;
    w->Job = *J;
    w->Trace.LastOffset = J->SrcOffset;

    const ULONG expectedBytes = 1080UL * 2400UL * 4UL;
    if (!w->Enabled || w->VidMemSize == 0 ||
        J->Width != 1080UL || J->Height != 2400UL ||
        J->SrcPitch != 4320UL || J->DstPitch != 4320UL ||
        J->Bytes != expectedBytes || J->Bytes > GMU_P2_FB_SIZE ||
        (J->SrcOffset & 3UL) != 0 || J->SrcOffset > w->VidMemSize || J->Bytes > w->VidMemSize - J->SrcOffset)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (X->S->Pipe.T.InFlight || X->S->Pipe.T.RingUsed) { return STATUS_DEVICE_BUSY; }
    NTSTATUS st = GmuP1Live(X->S, X->Cc, X->T, X->G, X->Cp, X->Gpu, X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    if (X->S->W3b0 && (!X->S->Irq.TrialDone || EpiGpuIrqExpectedMask() != EPI_GPU_IRQ_BIT))
    {
        return STATUS_DEVICE_NOT_READY;
    }
    st = GmuW2CheckBases(X);
    if (!NT_SUCCESS(st)) { return st; }
    st = EpiSmmuVerifyWddmBoot(X->S->Smmu);
    if (!NT_SUCCESS(st)) { return st; }

    GMU_REGION* vid = GmuFind(X->S, EPI_W4A_VIDMEM_IOVA, w->VidMemSize);
    GMU_REGION* fb = GmuFind(X->S, GMU_P2_FB_IOVA, GMU_P2_FB_SIZE);
    GMU_REGION* fence = GmuFind(X->S, GmuW3FenceIova, PAGE_SIZE);
    if (vid == NULL || !vid->Mapped || !vid->External || vid->Flags != EPI_SMMU_READ ||
        fb == NULL || !fb->Mapped || !fb->External || fb->Pa.QuadPart != 0xE1000000 ||
        fence == NULL || fence->Va == NULL || !fence->Mapped || fence->External || fence->Size != PAGE_SIZE)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }

    volatile ULONG* done = static_cast<volatile ULONG*>(fence->Va) + 2;
    ULONGLONG src = static_cast<ULONGLONG>(EPI_W4A_VIDMEM_IOVA) + J->SrcOffset;
    ULONGLONG dst = static_cast<ULONGLONG>(GMU_P2_FB_IOVA);
    ULONGLONG left = J->Bytes;
    while (left != 0)
    {
        const ULONG chunk = GmuW4aBuild(&X->S->W3c, dst, src, left, left == J->Bytes);
        if (chunk == 0) { return STATUS_INVALID_PARAMETER; }
        st = GmuW4aPacket(X, done);
        J->GpuUs = w->Job.GpuUs;
        if (!NT_SUCCESS(st)) { return st; }
        src += chunk;
        dst += chunk;
        left -= chunk;
    }
    if (w->Issued)
    {
        const ULONGLONG elapsed = GmuW3Now() - w->Begin;
        J->GpuUs = GmuA1Us(elapsed);
        if (elapsed >= 1000000) { X->G->Cp.Reason = 16; return STATUS_IO_TIMEOUT; }
    }
    w->Job = *J;
    return STATUS_SUCCESS;
}

static VOID GmuW4aRecord(GMU_TEST* S, NTSTATUS Status)
{
    GMU_W4A_WORK* w = &S->W4a;
    w->Job.Status = Status;
    w->Trace.LastStatus = Status;
    if (w->Job.GpuUs > w->Trace.MaxUs) { w->Trace.MaxUs = w->Job.GpuUs; }
    w->Trace.SumUs += w->Job.GpuUs;
    if (NT_SUCCESS(Status)) { ++w->Trace.Good; }
    else { ++w->Trace.Failed; }
}

// Called exclusively beyond the successful SMMU detach boundary.
static VOID GmuW4aDetached(GMU_TEST* S, HANDLE Diag)
{
    if (!S->W4a.Enabled) { return; }
    if (S->W4a.Pending) { EpiW4aComplete(&S->W4a.Job); S->W4a.Pending = FALSE; }
    EpiW4aClose();
    S->W4a.Trace.State = 2;
    GmuW4aDiag(S, Diag);
}
