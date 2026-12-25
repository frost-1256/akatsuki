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
    const LONG s1 = ReadAcquire(&W->FlipSeq);
    if ((s1 & 1) != 0 || s1 == W->ScanDoneSeq) { return; }   // writer active: its DPC wakes us again
    const UINT source = W->Flip.Source;
    const UINT segment = W->Flip.Segment;
    const LONGLONG address = W->Flip.Address;
    const ULONG width = W->Flip.Width, height = W->Flip.Height, pitch = W->Flip.Pitch;
    KeMemoryBarrier();
    if (ReadAcquire(&W->FlipSeq) != s1) { return; }
    W->ScanDoneSeq = s1;

    BOOLEAN copied = FALSE;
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
        CURRENT_BDD_MODE* m = W->Bdd->EpiModeMut(source);
        if (m != NULL && m->FrameBuffer.Ptr != NULL && m->Flags.FrameBufferIsActive && m->DispInfo.Pitch != 0)
        {
            const ULONG rows = min(height, m->DispInfo.Height);
            ULONG rowBytes = min(width, m->DispInfo.Width) * 4;
            rowBytes = min(rowBytes, m->DispInfo.Pitch);
            PUCHAR dst = static_cast<PUCHAR>(m->FrameBuffer.Ptr);
            BOOLEAN directFlip = FALSE;
            if (apSrc == NULL && segment == EPI_WDDM_SEG_VIDMEM && address >= 0 && (ULONGLONG)address <= MAXULONG)
            {
                directFlip = EpiW4bScanout(W, (ULONG)address, width, height, pitch,
                                           dst, m->DispInfo.Width, m->DispInfo.Height, m->DispInfo.Pitch);
            }
            if (!directFlip)
            {
                BOOLEAN gpuDone = FALSE;
                if (apSrc == NULL && segment == EPI_WDDM_SEG_VIDMEM && address >= 0 && (ULONGLONG)address <= MAXULONG)
                {
                    gpuDone = EpiW4aScanout(W, (ULONG)address, width, height, pitch,
                                            dst, m->DispInfo.Width, m->DispInfo.Height, m->DispInfo.Pitch);
                }
                if (!gpuDone)
                {
                    const PUCHAR src = (apSrc != NULL) ? apSrc : W->VidMem + address;
                    for (ULONG y = 0; y < rows; ++y)
                    {
                        RtlCopyMemory(dst + (SIZE_T)y * m->DispInfo.Pitch, src + (SIZE_T)y * pitch, rowBytes);
                    }
                }
                if (W->W4b.Active && W->W4b.CurrentPa != W->W4b.BootFbPa)
                {
                    EpiW4bRestoreBootFb(W, NULL, 1);
                }
            }
            copied = TRUE;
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
    InterlockedExchange64(&W->Vsync->CrtcAddress, address);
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
    EpiSetDword(hDiag,L"WddmPagingAmbiguous",W->PagingAmbiguous);
    EpiSetDword(hDiag,L"WddmPagingRejected",W->PagingRejected);
    EpiSetDword(hDiag, L"WddmResetState", (ULONG)W->ResetState);
    const EPI_W4A_WORKER_TRACE w4aCopy = W->W4a;
    EpiSetValue(hDiag, L"WddmScanoutGpu", REG_BINARY, &w4aCopy, sizeof(w4aCopy));
    const EPI_W4B_TRACE w4bCopy = W->W4b.Trace;
    EpiSetValue(hDiag, L"WddmFlipMdp", REG_BINARY, &w4bCopy, sizeof(w4bCopy));
    const EPI_W5_WORKER_TRACE w5Copy = W->W5;
    EpiSetValue(hDiag, L"WddmRenderGpu", REG_BINARY, &w5Copy, sizeof(w5Copy));
    EpiSetValue(hDiag, L"WddmTrace", REG_BINARY, &copy, sizeof(copy));
    ZwFlushKey(hDiag);   // section 9.21.93: keep it across a forced reboot
    ZwClose(hDiag);
    ZwClose(hParams);
}

static KSTART_ROUTINE EpiWddmWorker;
static VOID EpiWddmWorker(_In_ PVOID Context)
{
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    LONG written = -1;
    ULONGLONG lastTrace = 0;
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
        if (!W->ResetState) { EpiWddmScanout(W); }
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
    while (!W->Exit && !W->WatchExit)
    {
        LARGE_INTEGER delay;
        delay.QuadPart = -10000000LL;   // 1 s
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
        if (W->Exit || W->WatchExit) { break; }
        W->T.WatchWrites++;
        EpiWddmWriteTrace(W);
    }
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
