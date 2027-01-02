// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
// W-4a: clean VidMem source lines before GPU scanout using the worker's batch MDL (no IPI, 0 stack).
static VOID EpiW4aCleanVidMem(_In_ EPI_WDDM* W, _In_ PUCHAR Base, ULONG Bytes)
{
    PMDL mdl = W->MapMdl[0];
    if (mdl == NULL) { return; }
    const ULONG maxChunk = (EPI_BATCH_PAGES - 1UL) * PAGE_SIZE; // leaves room for non-page-aligned end
    while (Bytes != 0)
    {
        const ULONG chunk = (Bytes < maxChunk) ? Bytes : maxChunk;
        MmInitializeMdl(mdl, Base, chunk);
        MmBuildMdlForNonPagedPool(mdl);
        KeFlushIoBuffers(mdl, FALSE, TRUE);
        Base += chunk;
        Bytes -= chunk;
    }
    KeMemoryBarrier();
}
#define EpiW4aCleanVidMem(Base, Bytes) EpiW4aCleanVidMem(W, (Base), (Bytes))
#include "../epi_w4a_worker.inc"
#undef EpiW4aCleanVidMem
#include "../epi_w4b.inc"

// Scanout: try W-4a GPU 2D blit for VidMem primaries, falling back to CPU RtlCopyMemory to the UEFI framebuffer.
static VOID EpiWddmScanout(_Inout_ EPI_WDDM* W)
{
    EpiW4bService(W);
    const LONG s1 = ReadAcquire(&W->FlipSeq);
    if ((s1 & 1) != 0) { return; }   // writer active: its DPC wakes us again
    const BOOLEAN force = (InterlockedExchange(&W->ScanForce, 0) != 0) ? TRUE : FALSE;
    if (s1 == W->ScanDoneSeq && (!force || s1 == 0)) { return; }
    const UINT source = W->Flip.Source;
    const UINT segment = W->Flip.Segment;
    const LONGLONG address = W->Flip.Address;
    const ULONGLONG presentId = W->Flip.PresentId;
    const ULONG width = W->Flip.Width, height = W->Flip.Height, pitch = W->Flip.Pitch;
    KeMemoryBarrier();
    if (ReadAcquire(&W->FlipSeq) != s1) { return; }
    if (s1 == W->ScanDoneSeq) { W->Frame.Rescans++; }
    W->ScanDoneSeq = s1;

    BOOLEAN copied = FALSE;
    BOOLEAN directFlip = FALSE;
    const ULONGLONG bytes = (ULONGLONG)pitch * height;
    // Section 9.21.93: a shared CPU-visible primary lives in the aperture segment; map it through the PFN table.
    PMDL apMdl = NULL;
    PVOID apBase = NULL;
    PUCHAR apSrc = NULL;
    if (segment == EPI_WDDM_SEG_APERTURE && width != 0 && height != 0 && pitch >= width * 4ULL && bytes <= MAXULONG)
    {
        apSrc = EpiMapAperture(W, address, (SIZE_T)bytes, &apMdl, &apBase);
        if (apSrc != NULL) { EPI_COUNT(W, ApScan); } else { EPI_COUNT(W, ApScanFail); }
    }
    if (apSrc != NULL || (segment == EPI_WDDM_SEG_VIDMEM && width != 0 && height != 0 && pitch >= width * 4ULL &&
        address >= 0 && (ULONGLONG)address <= W->VidMemSize && bytes <= W->VidMemSize - (SIZE_T)address))
    {
        const LONGLONG t0 = KeQueryPerformanceCounter(NULL).QuadPart;
        KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
        CURRENT_BDD_MODE* m = EpiScanMode(W, source);
        if (m != NULL)
        {
            const ULONG rows = min(height, m->DispInfo.Height);
            ULONG rowBytes = min(width, m->DispInfo.Width) * 4;
            rowBytes = min(rowBytes, m->DispInfo.Pitch);
            PUCHAR dst = static_cast<PUCHAR>(m->FrameBuffer.Ptr);
            if (apSrc == NULL && segment == EPI_WDDM_SEG_VIDMEM && address >= 0 && (ULONGLONG)address <= MAXULONG)
            {
                directFlip = EpiW4bScanout(W, address, width, height, pitch,
                                           dst, m->DispInfo.Width, m->DispInfo.Height, m->DispInfo.Pitch, presentId);
            }
            BOOLEAN shown = TRUE;
            if (!directFlip)
            {
                BOOLEAN gpuDone = FALSE;
                if (apSrc == NULL && segment == EPI_WDDM_SEG_VIDMEM && address >= 0 && (ULONGLONG)address <= MAXULONG)
                {
                    gpuDone = EpiW4aScanout(W, (ULONG)address, width, height, pitch,
                                            dst, m->DispInfo.Width, m->DispInfo.Height, m->DispInfo.Pitch);
                }
                if (!gpuDone && !EpiGpuQuarantined())
                {
                    const PUCHAR src = (apSrc != NULL) ? apSrc : W->VidMem + address;
                    for (ULONG y = 0; y < rows; ++y)
                    {
                        RtlCopyMemory(dst + (SIZE_T)y * m->DispInfo.Pitch, src + (SIZE_T)y * pitch, rowBytes);
                    }
                }
                if (W->W4b.Active && W->W4b.CurrentPa != W->W4b.BootFbPa)
                {
                    shown = EpiW4bRestoreBootFb(W, NULL, 1);
                }
            }
            // The MDP still reads the old primary: the copy is not on the screen. Try again with the next wake (1 s at the
            // latest). The address below is reported all the same, or dxgkrnl would wait for this flip forever.
            if (!shown) { InterlockedExchange(&W->ScanForce, 1); }
            copied = shown;
        }
        KeSetEvent(&W->ScanLock, 0, FALSE);
        if (copied)
        {
            LARGE_INTEGER f;
            const LONGLONG t1 = KeQueryPerformanceCounter(&f).QuadPart;
            const ULONG us = f.QuadPart ? (ULONG)((t1 - t0) * 1000000 / f.QuadPart) : 0;
            if (us > W->T.ScanMaxUs) { InterlockedExchange(&EPI_T(W, ScanMaxUs), (LONG)us); }
        }
    }
    EpiUnmapAperture(apMdl, apBase);
    if (copied) { EPI_COUNT(W, ScanCopies); } else { EPI_COUNT(W, ScanSkipped); }
    if (!directFlip)
    {
        InterlockedExchange64(&W->Vsync->CrtcAddress, address);
        EpiW4bPublishPresentId(&W->Vsync->CrtcPresentId, presentId);
    }   // else the VSync that latches it
}

// Reads a grid of framebuffer pixels back (and the same grid of the primary) so that what is on the panel can be
// checked without looking at it. Thumb: optional copy of the framebuffer samples, ThumbCount entries.
static VOID EpiWddmProbeFrame(_Inout_ EPI_WDDM* W, _Out_writes_opt_(ThumbCount) ULONG* Thumb, ULONG ThumbCount)
{
    KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
    EPI_FRAME_DIAG* d = &W->Frame;
    d->Version = 1;
    d->Bytes = sizeof(*d);
    const CURRENT_BDD_MODE* m = W->Bdd->EpiModeMut(0);
    d->Active = (m != NULL && m->FrameBuffer.Ptr != NULL && m->Flags.FrameBufferIsActive && m->DispInfo.Pitch != 0) ? 1 : 0;
    d->Visible = (m != NULL && !m->Flags.SourceNotVisible) ? 1 : 0;
    if (d->Active)
    {
        d->FbPaLow = m->DispInfo.PhysicAddress.LowPart;
        d->FbPaHigh = (ULONG)m->DispInfo.PhysicAddress.HighPart;
        d->Width = m->DispInfo.Width;
        d->Height = m->DispInfo.Height;
        d->Pitch = m->DispInfo.Pitch;
        const UCHAR* fb = static_cast<const UCHAR*>(m->FrameBuffer.Ptr);
        const LONG seq = ReadAcquire(&W->FlipSeq);
        const LONGLONG at = W->Flip.Address;
        const ULONG pitch = W->Flip.Pitch;
        const UCHAR* primary = ((seq & 1) == 0 && W->Flip.Segment == EPI_WDDM_SEG_VIDMEM && W->Flip.Width == d->Width &&
                                W->Flip.Height == d->Height && at >= 0 && (ULONGLONG)at <= W->VidMemSize &&
                                (ULONGLONG)pitch * d->Height <= W->VidMemSize - (ULONGLONG)at) ? W->VidMem + at : NULL;
        KeMemoryBarrier();
        if (ReadAcquire(&W->FlipSeq) != seq) { primary = NULL; }
        ULONG n = 0, lit = 0, hash = 2166136261UL, primaryLit = 0, differ = 0;
        for (ULONG y = 0; y < d->Height; y += EPI_FRAME_STEP)
        {
            for (ULONG x = 0; x < d->Width; x += EPI_FRAME_STEP, ++n)
            {
                const ULONG v = *reinterpret_cast<const volatile ULONG*>(fb + (SIZE_T)y * d->Pitch + (SIZE_T)x * 4) & 0xFFFFFFUL;
                if (v != 0) { ++lit; }
                hash = (hash ^ v) * 16777619UL;
                if (Thumb != NULL && n < ThumbCount) { Thumb[n] = v; }
                if (primary != NULL)
                {
                    const ULONG q = *reinterpret_cast<const volatile ULONG*>(primary + (SIZE_T)y * pitch + (SIZE_T)x * 4) & 0xFFFFFFUL;
                    if (q != 0) { ++primaryLit; }
                    if (q != v) { ++differ; }
                }
            }
        }
        if (d->Probes != 0 && hash != d->Hash) { d->HashChanges++; }
        d->Probes++;
        d->Samples = n;
        d->NonBlack = lit;
        d->Hash = hash;
        if (lit != 0) { d->LitProbes++; }
        if (lit > d->MaxNonBlack) { d->MaxNonBlack = lit; }
        d->PrimarySamples = (primary != NULL) ? n : 0;
        d->PrimaryNonBlack = primaryLit;
        d->PrimaryDiffer = differ;
    }
    KeSetEvent(&W->ScanLock, 0, FALSE);
}

static VOID EpiWddmWriteTrace(_Inout_ EPI_WDDM* W)
{
    HANDLE hParams = NULL;
    HANDLE hDiag = NULL;
    if (!NT_SUCCESS(EpiOpenDiag(W->Pdo, &hParams, &hDiag))) { return; }
    W->T.Writes++;
    W->T.VsyncNotifies = (ULONG)W->Vsync->Notifies;
    EpiWddmCopyIsr(&W->T);
    EpiW3bCopy(&W->T);
    const EPI_WDDM_TRACE copy = W->T;   // counters may move while copying; one write may be slightly stale
    const BOOLEAN fault=InterlockedCompareExchange(&W->FaultPublished,0,0)==2;
    EpiSetValue(hDiag,L"WddmFirstRange",REG_BINARY,W->FirstRange,fault ? sizeof(W->FirstRange) : 0);
    EpiSetValue(hDiag,L"WddmFirstFault",REG_BINARY,W->FirstFault,fault ? sizeof(W->FirstFault) : 0);
    EpiSetDword(hDiag, L"WddmPagingErrorMask", (ULONG)W->PagingErrorMask);
    EpiSetDword(hDiag, L"WddmPagingFails", W->PagingFails);
    EpiSetDword(hDiag, L"WddmPagingFirstStatus", (ULONG)W->PagingFirstStatus);
    EpiSetDword(hDiag, L"WddmPagingFirstFence", W->PagingFirstFence);
    EpiSetDword(hDiag,L"WddmPagingAmbiguous",W->PagingAmbiguous);
    EpiSetDword(hDiag,L"WddmPagingRejected",W->PagingRejected);
    EpiSetDword(hDiag, L"WddmResetState", (ULONG)W->ResetState);
    EpiSetDword(hDiag, L"WddmApertureMb", (ULONG)(W->ApertureSize >> 20));
    const EPI_W4A_WORKER_TRACE w4aCopy = W->W4a;
    EpiSetValue(hDiag, L"WddmScanoutGpu", REG_BINARY, &w4aCopy, sizeof(w4aCopy));
    const EPI_W4B_TRACE w4bCopy = W->W4b.Trace;
    EpiSetValue(hDiag, L"WddmFlipMdp", REG_BINARY, &w4bCopy, sizeof(w4bCopy));
    const EPI_W5_WORKER_TRACE w5Copy = W->W5;
    EpiSetValue(hDiag, L"WddmRenderGpu", REG_BINARY, &w5Copy, sizeof(w5Copy));
    EpiSetDword(hDiag, L"W5Recoveries", w5Copy.Recoveries);
    EpiSetDword(hDiag, L"W5RecoveryFails", w5Copy.RecoveryFails);
    EpiSetDword(hDiag, L"W5RecoveryRateLimited", w5Copy.RecoveryRateLimited);
    if (w5Copy.LastFaultStatus != 0)
    {
        EpiSetDword(hDiag, L"W5LastFaultStatus", w5Copy.LastFaultStatus);
        EpiSetDword(hDiag, L"W5LastFaultPid", w5Copy.LastFaultPid);
        EpiSetDword(hDiag, L"W5LastFaultContextId", w5Copy.LastFaultContextId);
        EpiSetDword(hDiag, L"W5LastFaultFence", w5Copy.LastFaultFence);
        EpiSetDword(hDiag, L"W5LastFaultFsr", w5Copy.LastFaultFsr);
        EpiSetDword(hDiag, L"W5LastFaultFsynr0", w5Copy.LastFaultFsynr0);
        EpiSetDword(hDiag, L"W5LastFaultCpProtect", w5Copy.LastFaultCpProtect);
        EpiSetDword(hDiag, L"W5LastFaultAddrLo", w5Copy.LastFaultAddrLo);
        EpiSetDword(hDiag, L"W5LastFaultAddrHi", w5Copy.LastFaultAddrHi);
    }
    g_EpiPblt.Version = 1;
    g_EpiPblt.Bytes = sizeof(g_EpiPblt);
    EpiSetValue(hDiag, L"WddmPresentBlt", REG_BINARY, &g_EpiPblt, sizeof(g_EpiPblt));
    EpiSetValue(hDiag, L"WddmFrame", REG_BINARY, &W->Frame, sizeof(W->Frame));
    EpiSetValue(hDiag, L"WddmTrace", REG_BINARY, &copy, sizeof(copy));
    // EpiDiag is REG_OPTION_VOLATILE (cannot persist across reboot); never call ZwFlushKey(hDiag) here,
    // which forces a synchronous HKLM\SYSTEM hive disk flush and stalls GmuRunSession behind the hive lock.
    ZwClose(hDiag);
    ZwClose(hParams);
}

// The worker runs the DMA buffers of all processes. At the default priority 8 it competes with everything that starts
// at sign-in. 0: leave the priority alone. EpiGpuThreadPriority explains the setting.
static ULONG EpiWddmWorkerPriority(_In_ EPI_WDDM* W)
{
    HANDLE hParams = NULL, hDiag = NULL;
    if (!g_EpiWddmPersistent || !NT_SUCCESS(EpiOpenDiag(W->Pdo, &hParams, &hDiag))) { return 0; }
    const ULONG priority = EpiGpuThreadPriority(EpiQueryDword(hParams, L"EpiGpuThreadBoost", 1));
    ZwClose(hDiag);
    ZwClose(hParams);
    return priority;
}

static KSTART_ROUTINE EpiWddmWorker;
static VOID EpiWddmWorker(_In_ PVOID Context)
{
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    LONG written = -1;
    ULONGLONG lastTrace = 0;
    const ULONG priority = EpiWddmWorkerPriority(W);
    if (priority != 0) { KeSetPriorityThread(KeGetCurrentThread(), static_cast<KPRIORITY>(priority)); }
    for (;;)
    {
        LARGE_INTEGER timeout;
        timeout.QuadPart = -10000000LL;   // 1 s
        W->T.WorkerPhase = 0;
        KeWaitForSingleObject(&W->WorkEvent, Executive, KernelMode, FALSE, &timeout);
        if (W->Exit) { break; }
        KIRQL irql;
        KeAcquireSpinLock(&W->QueueLock,&irql);
        if (W->ResetState) { KeReleaseSpinLock(&W->QueueLock,irql); continue; }
        KeClearEvent(&W->WorkerIdle);
        KeReleaseSpinLock(&W->QueueLock,irql);
        W->T.WorkerLoops++;
        W->T.WorkerPhase = 1;
        EpiWddmRunQueue(W);
        W->T.WorkerPhase = 2;
        if (!W->ResetState && !EpiGpuQuarantined()) { EpiWddmScanout(W); }
        KeSetEvent(&W->WorkerIdle,0,FALSE);
        const ULONGLONG now = KeQueryInterruptTime();
        if (W->WatchThread == NULL && now - lastTrace >= 10000000ULL)
        {
            lastTrace = now;
            const LONG changes = W->Changes;
            if (changes != written)
            {
                written = changes;
                W->T.WorkerPhase = 3;
                EpiWddmWriteTrace(W);
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// Section 9.21.93: writes the trace once a second, independent of the worker (a hung worker stops its own writes).
static KSTART_ROUTINE EpiWddmWatch;
static VOID EpiWddmWatch(_In_ PVOID Context)
{
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    const ULONG priority = EpiWddmWorkerPriority(W);
    // Device Parameters\EpiFrameThumb = 1 (one shot): also store the framebuffer samples as EpiDiag WddmFrameThumb.
    // Device Parameters\EpiFrameDiag = 1: re-enable periodic 51,840-pixel uncached framebuffer sampling under ScanLock.
    // Device Parameters\EpiDiagLive = 1: keep 1 s EpiDiag cadence after boot healthy (default relaxes to 5 s).
    ULONG* thumb = NULL;
    BOOLEAN frameDiag = FALSE;
    BOOLEAN diagLive = FALSE;
    HANDLE hParams = NULL, hDiag = NULL;
    if (NT_SUCCESS(EpiOpenDiag(W->Pdo, &hParams, &hDiag)))
    {
        frameDiag = (EpiQueryDword(hParams, L"EpiFrameDiag", 0) != 0) ? TRUE : FALSE;
        diagLive = (EpiQueryDword(hParams, L"EpiDiagLive", 0) != 0) ? TRUE : FALSE;
        if (EpiQueryDword(hParams, L"EpiFrameThumb", 0) != 0 && NT_SUCCESS(EpiSetDword(hParams, L"EpiFrameThumb", 0)))
        {
            thumb = static_cast<ULONG*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, EPI_FRAME_THUMB_MAX * sizeof(ULONG), EPI_WDDM_TAG));
        }
        ZwClose(hDiag);
        ZwClose(hParams);
    }
    while (!W->Exit && !W->WatchExit)
    {
        const BOOLEAN fastBoot = (W->T.WatchWrites < 15) || (!W->BootStrikesCleared && g_EpiWddmPersistent) || diagLive;
        LARGE_INTEGER delay;
        delay.QuadPart = fastBoot ? -10000000LL : -50000000LL;   // 1 s during boot health window, 5 s steady-state
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
        if (W->Exit || W->WatchExit) { break; }
        if (InterlockedCompareExchange(&W->ResetState, 0, 0) == EpiSuspended) { continue; }
        W->T.WatchWrites++;
        // Sample the framebuffer once at boot (or when explicitly requested) so steady-state ticks do not contend on ScanLock.
        if (thumb != NULL || frameDiag || W->Frame.Probes == 0)
        {
            const KPRIORITY old = priority ? KeSetPriorityThread(KeGetCurrentThread(), static_cast<KPRIORITY>(priority)) : 0;
            EpiWddmProbeFrame(W, thumb, EPI_FRAME_THUMB_MAX);
            if (priority) { KeSetPriorityThread(KeGetCurrentThread(), old); }
        }
        EpiWddmWriteTrace(W);
        // Probe protection also applies to nonpersistent WDDM boots. Retry failed writes.
        EPI_POFX_STATE* probe = W->Bdd ? &W->Bdd->EpiDsiMut()->Pofx : NULL;
        if (EpiPofxProbeHealthy(probe, W->T.WatchWrites, W->T.ScanCopies >= 1) &&
            NT_SUCCESS(EpiOpenDiag(W->Pdo, &hParams, &hDiag)))
        {
            if (NT_SUCCESS(EpiSetDword(hParams, L"EpiDeepStandbyInProgress", 0)) &&
                NT_SUCCESS(ZwFlushKey(hParams)))
            {
                probe->InProgress = 0u;
            }
            ZwClose(hDiag);
            ZwClose(hParams);
        }
        if (g_EpiWddmPersistent && !W->BootStrikesCleared && W->T.WatchWrites >= 15 && W->T.ScanCopies >= 1)
        {
            EpiClearWddmBootStrikes();
            W->BootStrikesCleared = TRUE;
            if (NT_SUCCESS(EpiOpenDiag(W->Pdo, &hParams, &hDiag)))
            {
                EpiSetDword(hDiag, L"WddmBootHealthy", 1);
                ZwClose(hDiag);
                ZwClose(hParams);
            }
        }
        if (thumb != NULL && NT_SUCCESS(EpiOpenDiag(W->Pdo, &hParams, &hDiag)))
        {
            EpiSetValue(hDiag, L"WddmFrameThumb", REG_BINARY, thumb, min(W->Frame.Samples, (ULONG)EPI_FRAME_THUMB_MAX) * sizeof(ULONG));
            ZwClose(hDiag);
            ZwClose(hParams);
        }
    }
    if (thumb != NULL) { ExFreePoolWithTag(thumb, EPI_WDDM_TAG); }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static KDEFERRED_ROUTINE EpiWddmFlipDpc;
static VOID EpiWddmFlipDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID A1, _In_opt_ PVOID A2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(A1);
    UNREFERENCED_PARAMETER(A2);
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
}
