// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
// ---- display DDIs that are new in full mode ----

// Up to DIRQL: only interlocked writes and KeInsertQueueDpc.
static VOID EpiWddmFlipTo(EPI_WDDM* W, UINT Source, UINT Segment, PHYSICAL_ADDRESS Address, HANDLE hAllocation,
                          ULONGLONG PresentId = 0)
{
    const EPI_ALLOCATION* a = EpiAlloc(hAllocation);
    if (a == NULL) { EPI_COUNT(W, FlipNoAlloc); }
    InterlockedIncrement(&W->FlipSeq);   // odd: writing
    W->Flip.Source = Source;
    W->Flip.Segment = Segment;
    W->Flip.Address = Address.QuadPart;
    W->Flip.PresentId = PresentId;
    W->Flip.Width = a ? a->Desc.Width : 0;
    W->Flip.Height = a ? a->Desc.Height : 0;
    W->Flip.Pitch = a ? a->Desc.Pitch : 0;
    InterlockedIncrement(&W->FlipSeq);   // even: done
    InterlockedExchange(&EPI_T(W, LastFlipSeg), (LONG)Segment);
    InterlockedExchange(&EPI_T(W, LastFlipAddr), (LONG)Address.LowPart);
    EPI_COUNT(W, Flips);
    KeInsertQueueDpc(&W->FlipDpc, NULL, NULL);
}

NTSTATUS APIENTRY EpiWddmSetVidPnSourceAddress(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSetVidPnSourceAddress);
    if (p->VidPnSourceId >= MAX_VIEWS) { return STATUS_INVALID_PARAMETER; }
    EpiWddmFlipTo(W, p->VidPnSourceId, p->PrimarySegment, p->PrimaryAddress, p->hAllocation);
    return STATUS_SUCCESS;
}

// Section 9.21.94: dxgkrnl calls these at DIRQL for flips even though no overlay planes are reported. There is one
// plane (the primary): show the lowest enabled layer the same way as SetVidPnSourceAddress.
template <typename PLANE>
static NTSTATUS EpiWddmFlipPlanes(EPI_WDDM* W, UINT Source, UINT Count, const PLANE* Planes)
{
    InterlockedExchange(&EPI_T(W, FlipMpoLastPlanes), (LONG)Count);
    if (Source >= MAX_VIEWS) { return STATUS_INVALID_PARAMETER; }
    const PLANE* pick = NULL;
    for (UINT i = 0; Planes != NULL && i < Count; ++i)
    {
        if (Planes[i].Enabled && (pick == NULL || Planes[i].LayerIndex < pick->LayerIndex)) { pick = &Planes[i]; }
    }
    if (pick == NULL) { EPI_COUNT(W, FlipMpoNoPlane); return STATUS_SUCCESS; }
    EpiWddmFlipTo(W, Source, pick->AllocationSegment, pick->AllocationAddress, pick->hAllocation);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmSetVidPnSourceAddressMpo(IN_CONST_HANDLE hAdapter,
                                                  IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSetVidPnSourceAddress);
    EPI_COUNT(W, FlipMpo);
    return EpiWddmFlipPlanes(W, p->VidPnSourceId, p->PlaneCount, p->pPlanes);
}

NTSTATUS APIENTRY EpiWddmSetVidPnSourceAddressMpo2(IN_CONST_HANDLE hAdapter,
                                                   IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2 p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSetVidPnSourceAddress);
    EPI_COUNT(W, FlipMpo2);
    return EpiWddmFlipPlanes(W, p->VidPnSourceId, p->PlaneCount, p->pPlanes);
}

// DIRQL (<= PROFILE_LEVEL - 1): no pageable calls, no floating point.
NTSTATUS APIENTRY EpiWddmSetVidPnSourceAddressMpo3(IN_CONST_HANDLE hAdapter,
                                                   IN_OUT_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    if (p == NULL || p->VidPnSourceId >= MAX_VIEWS) { return STATUS_INVALID_PARAMETER; }
    EpiDdi(W, EpiDdiSetVidPnSourceAddress);
    EPI_COUNT(W, FlipMpo2);
    InterlockedExchange(&EPI_T(W, FlipMpoLastPlanes), (LONG)p->PlaneCount);
    p->OutputFlags.Value = 0;

    const DXGK_MULTIPLANE_OVERLAY_PLANE3* pick = NULL;
    const DXGK_MULTIPLANE_OVERLAY_PLANE3* pickLayer0 = NULL;
    for (UINT i = 0; p->ppPlanes != NULL && i < p->PlaneCount; ++i)
    {
        DXGK_MULTIPLANE_OVERLAY_PLANE3* pl = p->ppPlanes[i];
        if (pl == NULL) { continue; }
        pl->OutputFlags.Value = 0;
        if (pl->LayerIndex == 0 && pickLayer0 == NULL) { pickLayer0 = pl; }
        if (pl->InputFlags.Enabled != 0 && pl->ContextCount != 0 &&
            pl->ppContextData != NULL && pl->ppContextData[0] != NULL)
        {
            if (pick == NULL || pl->LayerIndex < pick->LayerIndex) { pick = pl; }
        }
    }
    if (pick == NULL)
    {
        EPI_COUNT(W, FlipMpoNoPlane);
        if (pickLayer0 != NULL && pickLayer0->PresentId != 0 && W->Vsync != NULL)
        {
            EpiW4bPublishPresentId(&W->Vsync->CrtcPresentId, pickLayer0->PresentId);
        }
        return STATUS_SUCCESS;
    }
    const DXGK_PRIMARYCONTEXTDATA* ctx = pick->ppContextData[0];
    EpiWddmFlipTo(W, p->VidPnSourceId, (UINT)ctx->SegmentId, ctx->SegmentAddress, ctx->hAllocation, pick->PresentId);
    return STATUS_SUCCESS;
}

// PASSIVE_LEVEL: WDDM 2.4+ dxgkrnl propagates STATUS_NOT_SUPPORTED from _UpdateLinkInfo and aborts StartDevice.
NTSTATUS APIENTRY EpiWddmUpdateMonitorLinkInfo(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_UPDATEMONITORLINKINFO p)
{
    UNREFERENCED_PARAMETER(hAdapter);
    if (p == NULL) { return STATUS_INVALID_PARAMETER; }
    // Preserve p->MonitorLinkInfo.UsageHints; report no extra capabilities or dithering support.
    p->MonitorLinkInfo.Capabilities.Value = 0;
    p->MonitorLinkInfo.DitheringSupport.Value = 0;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmSetPalette(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETPALETTE p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiSetPalette); }
    return STATUS_SUCCESS;   // 32 bpp only
}

// The display-only code blacks the framebuffer out on a commit and when a source is hidden. A scanout engine would show
// the primary again by itself, without another flip or present: copy it again.
static VOID EpiWddmRescan(_Inout_ EPI_WDDM* W)
{
    InterlockedExchange(&W->ScanForce, 1);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
}

NTSTATUS APIENTRY EpiWddmCommitVidPn(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_COMMITVIDPN_CONST p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return BddDdiCommitVidPn(hAdapter, p); }
    EpiDdi(W, EpiDdiCommitVidPn);
    // The commit maps and unmaps the framebuffer: keep the CPU scanout out while it runs.
    KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
    const NTSTATUS st = BddDdiCommitVidPn(hAdapter, p);
    KeSetEvent(&W->ScanLock, 0, FALSE);
    if (!NT_SUCCESS(st)) { EpiFail(W, EpiDdiCommitVidPn, st); }
    else { EpiWddmRescan(W); }
    return st;
}


// ---- display DDIs counted, then handled by the display-only code (section 9.21.78) ----

static NTSTATUS APIENTRY EpiWddmQueryChildRelations(
    VOID* pDeviceContext,
    DXGK_CHILD_DESCRIPTOR* pChildRelations,
    ULONG ChildRelationsSize)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(pDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryChildRelations); }
    const NTSTATUS st = BddDdiQueryChildRelations(pDeviceContext, pChildRelations, ChildRelationsSize);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiQueryChildRelations, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmQueryChildStatus(
    VOID* pDeviceContext,
    DXGK_CHILD_STATUS* pChildStatus,
    BOOLEAN NonDestructiveOnly)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(pDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryChildStatus); }
    const NTSTATUS st = BddDdiQueryChildStatus(pDeviceContext, pChildStatus, NonDestructiveOnly);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiQueryChildStatus, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmQueryDeviceDescriptor(
    VOID* pDeviceContext,
    ULONG ChildUid,
    DXGK_DEVICE_DESCRIPTOR* pDeviceDescriptor)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(pDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryDeviceDescriptor); }
    const NTSTATUS st = BddDdiQueryDeviceDescriptor(pDeviceContext, ChildUid, pDeviceDescriptor);
    if (W != NULL && !NT_SUCCESS(st) && st != STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA) { EpiFail(W, EpiDdiQueryDeviceDescriptor, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmSetPowerState(
    VOID* pDeviceContext,
    ULONG HardwareUid,
    DEVICE_POWER_STATE DevicePowerState,
    POWER_ACTION ActionType)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(pDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiSetPowerState); }
    const BOOLEAN adapterCall = (W != NULL && HardwareUid == DISPLAY_ADAPTER_HW_ID) ? TRUE : FALSE;
    const BOOLEAN wasSuspended = (adapterCall && DevicePowerState == PowerDeviceD0 &&
                                  InterlockedCompareExchange(&W->ResetState, 0, 0) == EpiSuspended) ? TRUE : FALSE;

    if (adapterCall && DevicePowerState != PowerDeviceD0)
    {
        // W-7b-1: pause WDDM worker, drain W-3, stop GPU session cleanly before restoring boot FB.
        (void)EpiSuspendLiveGpu(W);

        // Restore MDP VIG0 back to 0xE1000000 before D3/shutdown/restart (StopDevice is not always called on reboot).
        KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
        PUCHAR fbVa = NULL;
        CURRENT_BDD_MODE* m = (W->Bdd != NULL) ? W->Bdd->EpiModeMut(0) : NULL;
        if (m != NULL && m->FrameBuffer.Ptr != NULL && m->Flags.FrameBufferIsActive &&
            m->DispInfo.Width == EPI_W4B_WANT_WIDTH && m->DispInfo.Height == EPI_W4B_WANT_HEIGHT &&
            m->DispInfo.Pitch == EPI_W4B_WANT_PITCH)
        {
            fbVa = static_cast<PUCHAR>(m->FrameBuffer.Ptr);
        }
        EpiW4bRestoreBootFb(W, fbVa, 2);
        KeSetEvent(&W->ScanLock, 0, FALSE);
    }

    const NTSTATUS st = BddDdiSetPowerState(pDeviceContext, HardwareUid, DevicePowerState, ActionType);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiSetPowerState, st); }

    if (adapterCall && NT_SUCCESS(st) && DevicePowerState == PowerDeviceD0)
    {
        // W-7b-1: verify whether MDSS/DSI survived D3 intact (PEP0 has no DSTATE for GPU0),
        // re-enable W-4b only if MDP VIG0 preconditions still hold, and warm-restart the GPU.
        ULONG w4bPre;
        EpiW4bRefreshAfterWake(W, &w4bPre);
        const ULONG dsiCtrl = (W->Bdd != NULL) ? EpiDsiReadCtrl(W->Bdd->EpiDsiMut()) : 0;
        NTSTATUS resSt = STATUS_SUCCESS;
        NTSTATUS warmSt = STATUS_NOT_FOUND;
        if (wasSuspended)
        {
            resSt = EpiResumeLiveGpu(W, &warmSt);
        }
        HANDLE hParams = NULL, hDiag = NULL;
        if (NT_SUCCESS(EpiOpenDiag(W->Pdo, &hParams, &hDiag)))
        {
            EpiSetDword(hDiag, L"D3WakeW4bPrecond", w4bPre);
            EpiSetDword(hDiag, L"D3WakeDsiCtrl", dsiCtrl);
            if (wasSuspended)
            {
                EpiSetDword(hDiag, L"D3ResumeStatus", static_cast<ULONG>(resSt));
                EpiSetDword(hDiag, L"D3ResumeWarmStatus", static_cast<ULONG>(warmSt));
            }
            ZwFlushKey(hDiag);
            ZwClose(hDiag);
            ZwClose(hParams);
        }
        EpiWddmRescan(W);
    }
    return st;
}

static NTSTATUS APIENTRY EpiWddmControlInterrupt(
    CONST HANDLE hAdapter,
    CONST DXGK_INTERRUPT_TYPE InterruptType,
    BOOLEAN EnableInterrupt)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiControlInterrupt); }
    const NTSTATUS st = BddDdiControlInterrupt(hAdapter, InterruptType, EnableInterrupt);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiControlInterrupt, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmSetPointerPosition(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETPOINTERPOSITION* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiSetPointerPosition); }
    const NTSTATUS st = BddDdiSetPointerPosition(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiSetPointerPosition, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmSetPointerShape(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETPOINTERSHAPE* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiSetPointerShape); }
    const NTSTATUS st = BddDdiSetPointerShape(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiSetPointerShape, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmIsSupportedVidPn(
    CONST HANDLE hAdapter,
    DXGKARG_ISSUPPORTEDVIDPN* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiIsSupportedVidPn); }
    const NTSTATUS st = BddDdiIsSupportedVidPn(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiIsSupportedVidPn, st); }
    if (W != NULL && NT_SUCCESS(st) && !p->IsVidPnSupported) { EPI_COUNT(W, VidPnUnsupported); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmRecommendFunctionalVidPn(
    CONST HANDLE hAdapter,
    CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN* CONST p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiRecommendFunctionalVidPn); }
    const NTSTATUS st = BddDdiRecommendFunctionalVidPn(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiRecommendFunctionalVidPn, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmEnumVidPnCofuncModality(
    CONST HANDLE hAdapter,
    CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY* CONST p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiEnumVidPnCofuncModality); }
    const NTSTATUS st = BddDdiEnumVidPnCofuncModality(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiEnumVidPnCofuncModality, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmSetVidPnSourceVisibility(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETVIDPNSOURCEVISIBILITY* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W == NULL) { return BddDdiSetVidPnSourceVisibility(hAdapter, p); }
    EpiDdi(W, EpiDdiSetVidPnSourceVisibility);
    // ScanLock: hiding blacks the framebuffer out, and no copy may land after that.
    KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
    const NTSTATUS st = BddDdiSetVidPnSourceVisibility(hAdapter, p);
    KeSetEvent(&W->ScanLock, 0, FALSE);
    if (!NT_SUCCESS(st)) { EpiFail(W, EpiDdiSetVidPnSourceVisibility, st); }
    else if (p->Visible) { EpiWddmRescan(W); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmUpdateActiveVidPnPresentPath(
    CONST HANDLE hAdapter,
    CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH* CONST p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiUpdateActiveVidPnPresentPath); }
    const NTSTATUS st = BddDdiUpdateActiveVidPnPresentPath(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiUpdateActiveVidPnPresentPath, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmRecommendMonitorModes(
    CONST HANDLE hAdapter,
    CONST DXGKARG_RECOMMENDMONITORMODES* CONST p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiRecommendMonitorModes); }
    const NTSTATUS st = BddDdiRecommendMonitorModes(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiRecommendMonitorModes, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmGetScanLine(
    CONST HANDLE hAdapter,
    DXGKARG_GETSCANLINE* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiGetScanLine); }
    const NTSTATUS st = BddDdiGetScanLine(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiGetScanLine, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmQueryVidPnHWCapability(
    CONST HANDLE hAdapter,
    DXGKARG_QUERYVIDPNHWCAPABILITY* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryVidPnHWCapability); }
    const NTSTATUS st = BddDdiQueryVidPnHWCapability(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiQueryVidPnHWCapability, st); }
    return st;
}
