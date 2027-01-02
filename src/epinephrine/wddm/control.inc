// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
NTSTATUS APIENTRY EpiWddmPreemptCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_PREEMPTCOMMAND p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiPreemptCommand);
    if (p->NodeOrdinal >= EPI_WDDM_NODES) { return STATUS_INVALID_PARAMETER; }
    // DMA buffer boundary: drop what has not started on this node; the worker reports DMA_PREEMPTED after the running buffer.
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    if (InterlockedCompareExchange(&W->ResetNodeMask, 0, 0) & (LONG)(1u << p->NodeOrdinal))
    { KeReleaseSpinLock(&W->QueueLock, irql); return STATUS_DEVICE_NOT_READY; }
    for (PLIST_ENTRY cur = W->Queue.Flink; cur != &W->Queue; )
    {
        PLIST_ENTRY next = cur->Flink;
        auto* s = CONTAINING_RECORD(cur, EPI_DMA_SUB, Entry);
        if (s->Node == p->NodeOrdinal)
        {
            RemoveEntryList(cur);
            EpiFinishRange(s->Slot, s->Start, s->End, true);
            InsertTailList(&W->Free, &s->Entry);
        }
        cur = next;
    }
    W->PreemptPending[p->NodeOrdinal] = TRUE;
    W->PreemptFence[p->NodeOrdinal] = p->PreemptionFenceId;
    KeReleaseSpinLock(&W->QueueLock, irql);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmQueryCurrentFence(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYCURRENTFENCE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiQueryCurrentFence);
    if (p->NodeOrdinal >= EPI_WDDM_NODES) { return STATUS_INVALID_PARAMETER; }
    p->CurrentFence = (UINT)W->LastDoneFence[p->NodeOrdinal];
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmResetFromTimeout(IN_CONST_HANDLE hAdapter)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiResetFromTimeout);
    EPI_COUNT(W, Resets);
    return EpiResetAdapter(W,NULL);
}

NTSTATUS APIENTRY EpiWddmRestartFromTimeout(IN_CONST_HANDLE hAdapter)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiRestartFromTimeout);
    return EpiRestartAdapter(W, TRUE);
}

static BOOLEAN EpiEscapeHasAdminPrivilege(VOID)
{
    return (ExGetPreviousMode() != UserMode ||
            SeSinglePrivilegeCheck(RtlConvertLongToLuid(SE_LOAD_DRIVER_PRIVILEGE), UserMode))
               ? TRUE
               : FALSE;
}

NTSTATUS APIENTRY EpiWddmEscape(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_ESCAPE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiEscape);
    if (p->pPrivateDriverData == NULL || p->PrivateDriverDataSize < 2u * sizeof(ULONG))
    {
        return STATUS_NOT_SUPPORTED;
    }
    const ULONG* hdr = static_cast<const ULONG*>(p->pPrivateDriverData);
    if (hdr[0] != EPI_ESCAPE_MAGIC) { return STATUS_NOT_SUPPORTED; }
    const ULONG op = hdr[1];

    // Opportunistic C0 FOD HBM 10 s safety watchdog check on non-HBM escapes.
    if (op != EPI_ESCAPE_PANEL_HBM && W->Bdd != NULL && W->Bdd->EpiDsiMut()->FodHbm.HbmActive != 0u)
    {
        (void)EpiDsiCheckFodHbmWatchdog(W->Bdd->EpiDsiMut());
    }

    if (op == EPI_ESCAPE_QUERY_GPU_INFO)
    {
        // Read-only hardware capabilities: accessible to any process including AppContainer/LPAC.
        if (p->PrivateDriverDataSize < sizeof(EPI_ESCAPE_GPU_INFO))
        {
            return STATUS_BUFFER_TOO_SMALL;
        }
        EPI_ESCAPE_GPU_INFO* info = static_cast<EPI_ESCAPE_GPU_INFO*>(p->pPrivateDriverData);
        const EPI_SOC_PROFILE* soc = EpiActiveSocProfile(&g_EpiActiveProfiles);
        const EPI_PANEL_PROFILE* panel = EpiActivePanelProfile(&g_EpiActiveProfiles);
        RtlZeroMemory(info, sizeof(*info));
        info->Magic = EPI_ESCAPE_MAGIC;
        info->Op = EPI_ESCAPE_QUERY_GPU_INFO;
        info->StructVersion = EPI_ESCAPE_GPU_INFO_VERSION;
        info->StructBytes = sizeof(EPI_ESCAPE_GPU_INFO);
        info->ChipId = soc->ChipId;
        info->GpuId = soc->GpuId;
        info->GmemSizeBytes = soc->GmemSizeBytes;
        info->CcuCount = soc->CcuCount;
        info->GmemBase = soc->GmemBase;
        info->VaBits = soc->VaBits;
        info->MaxFreqHz = soc->MaxFreqHz;
        info->Features = soc->Features | (W->PrrActive ? EPI_GPU_FEAT_SPARSE_PRR : 0u);
        info->SocId = soc->SocId;
        info->PanelId = panel->PanelId;
        if (soc->AdapterDesc != NULL)
        {
            SIZE_T i = 0;
            for (; i + 1 < sizeof(info->AdapterName) && soc->AdapterDesc[i] != '\0'; ++i)
            {
                info->AdapterName[i] = soc->AdapterDesc[i];
            }
            info->AdapterName[i] = '\0';
        }
        return STATUS_SUCCESS;
    }

    EPI_ESCAPE* e = static_cast<EPI_ESCAPE*>(p->pPrivateDriverData);
    if (p->PrivateDriverDataSize != sizeof(*e)) { return STATUS_NOT_SUPPORTED; }
    if (e->Op == EPI_ESCAPE_WARM_RESTART)
    {
        if (!EpiEscapeHasAdminPrivilege())
        {
            return STATUS_ACCESS_DENIED;
        }
        NTSTATUS warm = STATUS_NOT_FOUND;
        const NTSTATUS st = EpiWarmRestartLiveGpu(W, &warm);
        e->LastStatus = NT_SUCCESS(st) ? warm : st;
        e->Dropped = (NT_SUCCESS(st) && NT_SUCCESS(warm)) ? 1UL : 0UL;
        return st;
    }
    if (e->Op == EPI_ESCAPE_PANEL_HBM)
    {
        if (!EpiEscapeHasAdminPrivilege())
        {
            return STATUS_ACCESS_DENIED;
        }
        if (W->Bdd == NULL) { return STATUS_DEVICE_NOT_READY; }
        EPI_DSI* dsi = W->Bdd->EpiDsiMut();
        const BOOLEAN enable = (e->Dropped != 0UL) ? TRUE : FALSE;
        const NTSTATUS st = EpiDsiSetFodHbm(dsi, enable);
        e->LastStatus = st;
        e->Dropped = (dsi->FodHbm.HbmActive != 0u) ? 1UL : 0UL;
        return st;
    }
    if (e->Op != EPI_ESCAPE_CONTEXT_STATUS) { return STATUS_NOT_SUPPORTED; }
    // dxgkrnl keeps the context alive during the call.
    EPI_WDDM_CONTEXT* c = EpiCtx(p->hContext);
    if (c == NULL || c->Dev->W != W) { return STATUS_INVALID_PARAMETER; }
    e->Dropped = (ULONG)InterlockedCompareExchange(&c->Render.Dropped, 0, 0);
    e->LastStatus = (NTSTATUS)c->Render.LastStatus;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmCollectDbgInfo(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_COLLECTDBGINFO p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiCollectDbgInfo); }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmGetNodeMetadata(IN_CONST_HANDLE hAdapter, UINT NodeOrdinal, OUT_PDXGKARG_GETNODEMETADATA p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiGetNodeMetadata); }
    if (NodeOrdinal >= EPI_WDDM_NODES) { return STATUS_INVALID_PARAMETER; }
    RtlZeroMemory(p, sizeof(*p));
    if (NodeOrdinal == 0)
    {
        p->EngineType = DXGK_ENGINE_TYPE_3D;
        RtlStringCbPrintfW(p->FriendlyName, sizeof(p->FriendlyName), L"3DNode%02X", NodeOrdinal);
    }
    else
    {
        p->EngineType = DXGK_ENGINE_TYPE_COPY;
        RtlStringCbPrintfW(p->FriendlyName, sizeof(p->FriendlyName), L"CopyNode%02X", NodeOrdinal);
    }
    p->GpuMmuSupported = (W != NULL && W->Profile == EPI_WDDM_PROFILE_GPUMMU) ? TRUE : FALSE;
    return STATUS_SUCCESS;
}

// ---- W-1b: engine reset, power, clock, process and GpuMmu DDIs (ROS / COS DDI table) ----

NTSTATUS APIENTRY EpiWddmQueryDependentEngineGroup(IN_CONST_HANDLE hAdapter, INOUT_DXGKARG_QUERYDEPENDENTENGINEGROUP p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiQueryDependentEngineGroup);
    if (p->NodeOrdinal >= EPI_WDDM_NODES) { return STATUS_INVALID_PARAMETER; }
    p->DependentNodeOrdinalMask = 0;   // ROS
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmQueryEngineStatus(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYENGINESTATUS p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiQueryEngineStatus);
    if (p->NodeOrdinal >= EPI_WDDM_NODES) { return STATUS_INVALID_PARAMETER; }
    p->EngineStatus.Responsive = 1;    // the CPU engine always runs (ROS, COS)
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmResetEngine(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_RESETENGINE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiResetEngine);
    if (p->NodeOrdinal >= EPI_WDDM_NODES) { return STATUS_INVALID_PARAMETER; }
    EPI_COUNT(W, EngineResets);
    return EpiResetAdapter(W, &p->LastAbortedFenceId, p->NodeOrdinal);
}

NTSTATUS APIENTRY EpiWddmCancelCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_CANCELCOMMAND p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiCancelCommand); }
    return STATUS_NOT_IMPLEMENTED;     // CancelCommandAware is not set (ROS)
}

VOID EpiWddmResetPofxF0(_In_opt_ EPI_WDDM* W)
{
    if (W != NULL) { KeClearEvent(&W->PofxF0Event); }
}

BOOLEAN EpiWddmWaitPofxF0(_In_opt_ EPI_WDDM* W, ULONG TimeoutMs)
{
    if (W == NULL) { return TRUE; }
    LARGE_INTEGER due;
    due.QuadPart = -10000LL * static_cast<LONGLONG>(TimeoutMs);
    const NTSTATUS st = KeWaitForSingleObject(&W->PofxF0Event, Executive, KernelMode, FALSE, &due);
    return (st == STATUS_SUCCESS) ? TRUE : FALSE;
}

static VOID EpiWddmRescan(_Inout_ EPI_WDDM* W);

_IRQL_requires_(PASSIVE_LEVEL)
static VOID EpiW4bRefreshAfterWake(_Inout_ EPI_WDDM* W, _Out_ ULONG* OutPrecond)
{
    ULONG pre = 0xFFFFFFFFUL;
    KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
    EPI_W4B_STATE* s = &W->W4b;
    if (s->Active && s->Vig0 && s->Ctl0 && s->Intf1)
    {
        pre = EpiW4bCheckHwPrecond(s->Vig0, s->Ctl0, s->Intf1, s->BootFbPa);
    }
    // A cold restore replaces any pre-suspend flip. Never race an ISR claim.
    s->Disabled = TRUE;
    if (pre == 0 && (s->Pending == EPI_W4B_IDLE ||
        (W->Vsync && EpiW4bFinishFlip(s, &W->Vsync->CrtcAddress, EPI_W4B_BUSY_MS, TRUE, &W->Vsync->CrtcPresentId))))
    {
        s->CurrentPa = s->BootFbPa;
        s->Disabled = FALSE;
    }
    KeSetEvent(&W->ScanLock, 0, FALSE);
    *OutPrecond = pre;
}

_IRQL_requires_(PASSIVE_LEVEL)
static VOID EpiPofxCompleteG0md(_In_ EPI_WDDM* W, ULONG FState)
{
    if (W->Bdd != NULL)
    {
        (void)EpiDsiHandlePofxFState(W->Bdd->EpiDsiMut(), W->Dxgk, W->Pdo, EPI_POFX_COMP_G0MD, FState);
    }
    if (FState == 0u)
    {
        ULONG pre;
        EpiW4bRefreshAfterWake(W, &pre);
        HANDLE params = NULL, diag = NULL;
        if (NT_SUCCESS(EpiOpenDiag(W->Pdo, &params, &diag)))
        {
            EpiSetDword(diag, L"PofxWakeW4bPrecond", pre);
            ZwClose(diag);
            ZwClose(params);
        }
        KeSetEvent(&W->PofxF0Event, 0, FALSE);
        EpiWddmRescan(W);
    }
    if (W->Dxgk != NULL && W->Dxgk->DxgkCbCompleteFStateTransition != NULL)
    {
        W->Dxgk->DxgkCbCompleteFStateTransition(W->Dxgk->DeviceHandle, EPI_POFX_COMP_G0MD);
    }
}

static VOID EpiPofxWorkItemCb(_In_ PDEVICE_OBJECT DeviceObject, _In_opt_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    if (W == NULL) { return; }
    for (;;)
    {
        const LONG fState = InterlockedExchange(&W->PofxPendingFState, -1L);
        if (fState >= 0)
        {
            EpiPofxCompleteG0md(W, static_cast<ULONG>(fState));
        }
        InterlockedExchange(&W->PofxWorkQueued, 0L);
        if (InterlockedCompareExchange(&W->PofxPendingFState, -1L, -1L) >= 0 &&
            InterlockedCompareExchange(&W->PofxWorkQueued, 1L, 0L) == 0L)
        {
            continue;
        }
        break;
    }
    KeSetEvent(&W->PofxWorkIdle, 0, FALSE);
}

NTSTATUS APIENTRY EpiWddmSetPowerComponentFState(IN_CONST_HANDLE DriverContext, UINT ComponentIndex, UINT FState)
{
    EPI_WDDM* W = EpiW(DriverContext);
    if (W == NULL) { return STATUS_SUCCESS; }
    EpiDdi(W, EpiDdiSetPowerComponentFState);
    if (W->Bdd == NULL) { return STATUS_SUCCESS; }

    // Non-display components (1..5) have DriverCompletesFStateTransition = 0 and perform zero hardware I/O;
    // update state directly in non-paged memory so DISPATCH_LEVEL calls never touch PAGE code or mutexes.
    if (ComponentIndex != EPI_POFX_COMP_G0MD)
    {
        EPI_POFX_STATE* pofx = &W->Bdd->EpiDsiMut()->Pofx;
        (void)EpiPofxHandleSetFState(pofx, ComponentIndex, FState, NULL);
        return STATUS_SUCCESS;
    }

    // Component 0 (G0MD) has DriverCompletesFStateTransition = 1: run synchronously at PASSIVE_LEVEL or
    // hop to the pre-allocated IO_WORKITEM when invoked at DISPATCH_LEVEL.
    if (KeGetCurrentIrql() == PASSIVE_LEVEL)
    {
        EpiPofxCompleteG0md(W, FState);
        return STATUS_SUCCESS;
    }

    InterlockedExchange(&W->PofxPendingFState, static_cast<LONG>(FState));
    if (W->PofxWorkItem != NULL && InterlockedCompareExchange(&W->PofxWorkQueued, 1L, 0L) == 0L)
    {
        KeClearEvent(&W->PofxWorkIdle);
        IoQueueWorkItem(W->PofxWorkItem, EpiPofxWorkItemCb, DelayedWorkQueue, W);
    }
    else if (W->PofxWorkItem == NULL)
    {
        if (FState == 0u) { KeSetEvent(&W->PofxF0Event, 0, FALSE); }
        if (W->Dxgk != NULL && W->Dxgk->DxgkCbCompleteFStateTransition != NULL)
        {
            W->Dxgk->DxgkCbCompleteFStateTransition(W->Dxgk->DeviceHandle, EPI_POFX_COMP_G0MD);
        }
    }
    return STATUS_SUCCESS;             // WDDM requires STATUS_SUCCESS from SetPowerComponentFState
}

NTSTATUS APIENTRY EpiWddmPowerRuntimeControlRequest(IN_CONST_HANDLE DriverContext, IN LPCGUID PowerControlCode,
                                                    IN OPTIONAL PVOID InBuffer, IN SIZE_T InBufferSize,
                                                    OUT OPTIONAL PVOID OutBuffer, IN SIZE_T OutBufferSize,
                                                    OUT OPTIONAL PSIZE_T BytesReturned)
{

    UNREFERENCED_PARAMETER(InBuffer);
    UNREFERENCED_PARAMETER(InBufferSize);
    UNREFERENCED_PARAMETER(OutBuffer);
    UNREFERENCED_PARAMETER(OutBufferSize);
    if (BytesReturned != NULL) { *BytesReturned = 0; }
    EPI_WDDM* W = EpiW(DriverContext);
    if (W != NULL)
    {
        EpiDdi(W, EpiDdiPowerRuntimeControlRequest);
        if (W->Bdd == NULL || PowerControlCode == NULL) { return STATUS_NOT_SUPPORTED; }
        // GUIDs in Windows memory order. Keep this path resident even at DISPATCH_LEVEL.
        static const UCHAR codes[][16] = {
            {0xd4,0x49,0xa5,0xcb,0x3a,0xcf,0x5c,0x44,0x94,0x68,0x23,0x83,0xfd,0x52,0x31,0x16},
            {0x1d,0x9c,0x92,0x6c,0x76,0x7d,0x38,0x45,0x93,0xad,0x44,0x9d,0xc9,0xfd,0xc2,0x39},
            {0x21,0x96,0x9d,0x0a,0x21,0xbc,0xd4,0x4d,0xa0,0xfc,0xd9,0x76,0xe4,0x28,0xf7,0x38}
        };
        const UCHAR* bytes = reinterpret_cast<const UCHAR*>(PowerControlCode);
        EPI_POFX_REQUEST request = EpiPofxUnknown;
        for (UINT i = 0; i < RTL_NUMBER_OF(codes); ++i)
        {
            UINT j = 0;
            while (j < 16 && bytes[j] == codes[i][j]) { ++j; }
            if (j == 16) { request = static_cast<EPI_POFX_REQUEST>(i + 1); break; }
        }
        auto* pofx = &W->Bdd->EpiDsiMut()->Pofx;
        if (request != EpiPofxStopped && request != EpiPofxUnknown && EpiPofxGetNumComponents(pofx) &&
            (!W->Dxgk || !W->Dxgk->DxgkCbSetPowerComponentActive)) { return STATUS_NOT_SUPPORTED; }
        if (EpiPofxHandleControlRequest(pofx, request))
        {
            if (W->Dxgk->DxgkCbSetPowerComponentLatency)
            {
                W->Dxgk->DxgkCbSetPowerComponentLatency(W->Dxgk->DeviceHandle, EPI_POFX_COMP_G0MD, 0ULL);
            }
            W->Dxgk->DxgkCbSetPowerComponentActive(W->Dxgk->DeviceHandle, EPI_POFX_COMP_G0MD);
        }
        if (request != EpiPofxUnknown) { return STATUS_SUCCESS; }
    }
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY EpiWddmCalibrateGpuClock(IN_CONST_HANDLE hAdapter, IN UINT32 NodeOrdinal, IN UINT32 EngineOrdinal,
                                           OUT_PDXGKARG_CALIBRATEGPUCLOCK p)
{
    UNREFERENCED_PARAMETER(NodeOrdinal);
    UNREFERENCED_PARAMETER(EngineOrdinal);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiCalibrateGpuClock); }
    // The CPU engine's clock is the CPU performance counter.
    LARGE_INTEGER f;
    const LARGE_INTEGER t = KeQueryPerformanceCounter(&f);
    RtlZeroMemory(p, sizeof(*p));
    p->GpuFrequency = (ULONGLONG)f.QuadPart;
    p->GpuClockCounter = (ULONGLONG)t.QuadPart;
    p->CpuClockCounter = (ULONGLONG)t.QuadPart;
    return STATUS_SUCCESS;
}

VOID APIENTRY EpiWddmSetStablePowerState(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiSetStablePowerState); }
}

NTSTATUS EpiWddmNotifyAcpiEvent(IN_CONST_PVOID MiniportDeviceContext, IN_DXGK_EVENT_TYPE EventType, IN_ULONG Event,
                                IN_PVOID Argument, OUT_PULONG AcpiFlags)
{
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(Event);
    UNREFERENCED_PARAMETER(Argument);
    *AcpiFlags = 0;
    EPI_WDDM* W = EpiW(const_cast<PVOID>(MiniportDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiNotifyAcpiEvent); }
    return STATUS_SUCCESS;
}

// WDDM 2.4 display diagnostics (section 9.21.81). Registered in v97 on the guess that they caused the WDDM 2.4
// StartDevice failure; they are never called (v97 and v98 still fail). No diagnostic types are offered and every
// reporting request is accepted as a no-op.
NTSTATUS APIENTRY EpiWddmQueryDiagnosticTypesSupport(IN_CONST_PVOID MiniportDeviceContext,
                                                     INOUT_PDXGKARG_QUERYDIAGNOSTICTYPESSUPPORT p)
{
    RtlZeroMemory(&p->NoninvasiveTypes, sizeof(p->NoninvasiveTypes));
    RtlZeroMemory(&p->InvasiveTypes, sizeof(p->InvasiveTypes));
    EPI_WDDM* W = EpiW(const_cast<PVOID>(MiniportDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryDiagnosticTypesSupport); }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmControlDiagnosticReporting(IN_CONST_PVOID MiniportDeviceContext,
                                                    IN_PDXGKARG_CONTROLDIAGNOSTICREPORTING p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(const_cast<PVOID>(MiniportDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiControlDiagnosticReporting); }
    return STATUS_SUCCESS;
}

// WDDM 2.4 exclusive access (section 9.21.83). Microsoft's IOMMU-based GPU isolation page says a WDDM 2.4 KMD must
// implement this pair; dxgkrnl calls it around an IOMMU domain switch, with the scheduler suspended, and the GPU must
// not touch system memory in between. The v98 split test showed that DRIVERCAPS.WDDMVersion >= 2.4 (not the DDI
// version) makes StartDevice fail with no DDI called, and these two were still NULL.
// W-1 submits nothing to the GPU (the CP is not started), so there is nothing to quiesce and both are no-ops. Once GPU
// work runs, Begin must wait for the GPU to be idle and stop its DMA; that part belongs to the GPU code, not here.
NTSTATUS APIENTRY EpiWddmBeginExclusiveAccess(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_BEGINEXCLUSIVEACCESS p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiBeginExclusiveAccess); }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmEndExclusiveAccess(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_ENDEXCLUSIVEACCESS p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiEndExclusiveAccess); }
    return STATUS_SUCCESS;
}

// WDDM 2.4 virtual machine data (section 9.21.84). v99 still failed with ExclusiveAccess registered (never called).
// The compute-only sample (COS, WDDM 2.6) registers exactly one WDDM 2.4 DDI, this one, and fails it; the WDDM 2.4
// StartDevice failure comes right before "GPU virtualization initialization". Epinephrine has no GPU
// paravirtualization, so a call is recorded and refused.
NTSTATUS APIENTRY EpiWddmSetVirtualMachineData(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETVIRTUALMACHINEDATA p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiSetVirtualMachineData); }
    return STATUS_NOT_SUPPORTED;
}

VOID EpiWddmControlEtwLogging(IN_BOOLEAN Enable, IN_ULONG Flags, IN_UCHAR Level)
{
    UNREFERENCED_PARAMETER(Enable);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Level);
}

NTSTATUS APIENTRY EpiWddmFormatHistoryBuffer(IN_CONST_HANDLE hContext, IN DXGKARG_FORMATHISTORYBUFFER* p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    if (c != NULL) { EpiDdi(c->Dev->W, EpiDdiFormatHistoryBuffer); }
    return STATUS_NOT_SUPPORTED;       // no history buffers are written
}
