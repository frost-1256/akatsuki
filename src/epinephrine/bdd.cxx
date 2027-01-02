/******************************Module*Header*******************************\
* Module Name: bdd.cxx
*
* Basic Display Driver functions implementation
*
*
* Copyright (c) 2010 Microsoft Corporation
\**************************************************************************/


#include "BDD.hxx"
#include "epi_present.hxx"
#include "epi_wddm.hxx"

EPI_ACTIVE_PROFILES g_EpiActiveProfiles = {};

#pragma code_seg("PAGE")


BASIC_DISPLAY_DRIVER::BASIC_DISPLAY_DRIVER(_In_ DEVICE_OBJECT* pPhysicalDeviceObject) : m_pPhysicalDevice(pPhysicalDeviceObject),
                                                                                        m_MonitorPowerState(PowerDeviceD0),
                                                                                        m_AdapterPowerState(PowerDeviceD0)
{
    PAGED_CODE();
    *((UINT*)&m_Flags) = 0;
    m_Flags._LastFlag = TRUE;
    RtlZeroMemory(&m_DxgkInterface, sizeof(m_DxgkInterface));
    RtlZeroMemory(&m_StartInfo, sizeof(m_StartInfo));
    RtlZeroMemory(m_CurrentModes, sizeof(m_CurrentModes));
    RtlZeroMemory(&m_DeviceInfo, sizeof(m_DeviceInfo));
    RtlZeroMemory(&m_EpiRes, sizeof(m_EpiRes));
    RtlZeroMemory(&m_Panel, sizeof(m_Panel));
    m_EpiLog[0] = 0;
    RtlZeroMemory(&m_Vsync, sizeof(m_Vsync));
    RtlZeroMemory(&m_Dsi, sizeof(m_Dsi));
    m_DsDelayLock = 0;
    RtlZeroMemory(&m_DsDelayTimer, sizeof(m_DsDelayTimer));
    RtlZeroMemory(&m_DsDelayDpc, sizeof(m_DsDelayDpc));
    RtlZeroMemory(&m_DsDelayWorkIdle, sizeof(m_DsDelayWorkIdle));
    m_DsDelayWorkItem = NULL;
    m_DsDelayDeadline100Ns = 0ULL;
    m_DsDelayWorkGen = 0u;
    m_DsDelayInitialized = FALSE;
    m_DsDelayMonitorD3 = FALSE;
    m_DsDelayWorkQueued = FALSE;
    m_Wddm = NULL;
    m_EpiLogSeq = 0;
    m_EpiPresentCount = 0;
    m_EpiPresentUs = 0;
    m_EpiPresentPixels = 0;
    m_EpiPresentMaxUs = 0;
    m_EpiWinUs = 0;
    m_EpiWinPixels = 0;
    m_EpiWinCount = 0;


    for (UINT i=0;i<MAX_VIEWS;i++)
    {
        m_HardwareBlt[i].Initialize(this,i);
    }
}

BASIC_DISPLAY_DRIVER::~BASIC_DISPLAY_DRIVER()
{
    PAGED_CODE();


    CleanUp();
}


NTSTATUS BASIC_DISPLAY_DRIVER::StartDevice(_In_  DXGK_START_INFO*   pDxgkStartInfo,
                                           _In_  DXGKRNL_INTERFACE* pDxgkInterface,
                                           _Out_ ULONG*             pNumberOfViews,
                                           _Out_ ULONG*             pNumberOfChildren)
{
    PAGED_CODE();

    BDD_ASSERT(pDxgkStartInfo != NULL);
    BDD_ASSERT(pDxgkInterface != NULL);
    BDD_ASSERT(pNumberOfViews != NULL);
    BDD_ASSERT(pNumberOfChildren != NULL);

    RtlCopyMemory(&m_StartInfo, pDxgkStartInfo, sizeof(m_StartInfo));
    RtlCopyMemory(&m_DxgkInterface, pDxgkInterface, sizeof(m_DxgkInterface));
    RtlZeroMemory(m_CurrentModes, sizeof(m_CurrentModes));
    m_CurrentModes[0].DispInfo.TargetId = D3DDDI_ID_UNINITIALIZED;
    g_EpiMdssGuard.Init(true);

    // Get device information from OS.
    NTSTATUS Status = m_DxgkInterface.DxgkCbGetDeviceInformation(m_DxgkInterface.DeviceHandle, &m_DeviceInfo);
    if (!NT_SUCCESS(Status))
    {
        BDD_LOG_ASSERTION1("DxgkCbGetDeviceInformation failed with status 0x%I64x",
                           Status);
        return Status;
    }

    // Milestone M6 Phase 6-3: Resolve active SoC & panel profiles (PnP HWID -> ACPI _DSD -> Registry override).
    EpiQueryAcpiDsdAndResolve(m_DeviceInfo.PhysicalDeviceObject, NULL, NULL, &g_EpiActiveProfiles);
    {
        HANDLE hProfParams = NULL, hProfDiag = NULL;
        if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hProfParams, &hProfDiag)))
        {
            EpiSetDword(hProfDiag, L"ProfileSocId", g_EpiActiveProfiles.Soc.SocId);
            EpiSetDword(hProfDiag, L"ProfilePanelId", g_EpiActiveProfiles.Panel.PanelId);
            EpiSetDword(hProfDiag, L"ProfileSocSource", g_EpiActiveProfiles.SocSource);
            EpiSetDword(hProfDiag, L"ProfilePanelSource", g_EpiActiveProfiles.PanelSource);
            EpiSetDword(hProfDiag, L"ProfileDsdMask", g_EpiActiveProfiles.DsdAppliedMask);
            EpiSetDword(hProfDiag, L"ProfileFallback", g_EpiActiveProfiles.ValidationFallback);
            ZwClose(hProfDiag);
            ZwClose(hProfParams);
        }
    }

    // Ignore return value, since it's not the end of the world if we failed to write these values to the registry
    RegisterHWInfo();

    // Epinephrine (Akatsuki) WP2b-1: one-shot read-only snapshot of the display block into
    // Device Parameters\EpiDiag. Diagnostic only; the start path does not depend on it.
    EpiHwSnapshot(&m_DeviceInfo, &m_EpiRes);
    EpiVsyncProbe(&m_EpiRes, m_DeviceInfo.PhysicalDeviceObject);
    if (g_EpiWddmMode == 0)
    {
        EpiGpuProbe(&m_EpiRes, m_DeviceInfo.PhysicalDeviceObject);   // GPU G1a, opt-in one shot
    }

    // Epinephrine (Akatsuki) WP2b-2: panel EDID and timing from GPU0 _ROM (PCFG). On failure m_Panel.Valid
    // stays FALSE and the KMDOD behaviour (no EDID, POST mode with unspecified frequencies) is kept.
    EpiPanelLoad(&m_DxgkInterface, m_DeviceInfo.PhysicalDeviceObject, &m_Panel);

    // TODO: Uncomment the line below after updating the TODOs in the function CheckHardware
//    Status = CheckHardware();
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    // This sample driver only uses the frame buffer of the POST device. DxgkCbAcquirePostDisplayOwnership
    // gives you the frame buffer address and ensures that no one else is drawing to it. Be sure to give it back!
    Status = m_DxgkInterface.DxgkCbAcquirePostDisplayOwnership(m_DxgkInterface.DeviceHandle, &(m_CurrentModes[0].DispInfo));
    if (!NT_SUCCESS(Status) || m_CurrentModes[0].DispInfo.Width == 0)
    {
        // The most likely cause of failure is that the driver is simply not running on a POST device, or we are running
        // after a pre-WDDM 1.2 driver. Since we can't draw anything, we should fail to start.
        return STATUS_UNSUCCESSFUL;
    }
    // D-0: retain the actual POST framebuffer description for a later same-boot D-1 restart.
    // The GPU probe above intentionally runs before acquiring ownership and before any DOD framebuffer map.
    {
        HANDLE params=NULL,diag=NULL;
        if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject,&params,&diag)))
        {
            const DXGK_DISPLAY_INFORMATION& d=m_CurrentModes[0].DispInfo;
            const PCWSTR names[]={L"DispPhysLow",L"DispPhysHigh",L"DispWidth",L"DispHeight",L"DispPitch",L"DispFormat"};
            const ULONG values[]={d.PhysicAddress.LowPart,static_cast<ULONG>(d.PhysicAddress.HighPart),
                                  d.Width,d.Height,d.Pitch,static_cast<ULONG>(d.ColorFormat)};
            NTSTATUS saved=EpiSetDword(diag,L"DispSnapshotStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
            for (ULONG i=0;i<RTL_NUMBER_OF(names);++i)
            { const NTSTATUS st=EpiSetDword(diag,names[i],values[i]); if (!NT_SUCCESS(st) && NT_SUCCESS(saved)) { saved=st; } }
            EpiSetDword(diag,L"DispSnapshotStatus",static_cast<ULONG>(saved)); ZwFlushKey(diag);
            ZwClose(diag); ZwClose(params);
        }
    }
    PUCHAR preVidMem = NULL;
    PHYSICAL_ADDRESS preVidMemPa = {};
    SIZE_T preVidMemSize = 0;
    BOOLEAN w4bFlip = FALSE;
    if (g_EpiWddmMode != 0)
    {
        if (g_EpiWddmPersistent) { EpiFlushWddmBootStrikes(); }
        // W-4b: MDP VIG0 zero-copy flip. 1 = one-shot (cleared & flushed before hardware touch),
        // 2 = persistent across boots (used with EpiWddmMode=3).
        HANDLE hW4bParams = NULL, hW4bDiag = NULL;
        if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hW4bParams, &hW4bDiag)))
        {
            const ULONG w4bReq = EpiQueryDword(hW4bParams, L"EpiW4bFlip", 0);
            if (w4bReq == 2)
            {
                w4bFlip = TRUE;
            }
            else if (w4bReq != 0)
            {
                if (NT_SUCCESS(EpiSetDword(hW4bParams, L"EpiW4bFlip", 0)) && NT_SUCCESS(ZwFlushKey(hW4bParams)))
                {
                    w4bFlip = TRUE;
                }
            }
            ZwClose(hW4bDiag);
            ZwClose(hW4bParams);
        }
        // W-4a/W-4b: allocate VidMem before GPU probe (prefer <4 GiB when W-4b is opted in so 32-bit VIG0 can scan it out).
        EpiWddmAllocVidMem(&preVidMem, &preVidMemPa, &preVidMemSize, w4bFlip);
        // W-2b needs its GPU owner in THIS WDDM StartDevice. Use the display
        // just acquired, never the metadata left by an earlier DOD/WDDM start.
        const DXGK_DISPLAY_INFORMATION& d=m_CurrentModes[0].DispInfo;
        const ULONG display[]={d.PhysicAddress.LowPart,static_cast<ULONG>(d.PhysicAddress.HighPart),
            d.Width,d.Height,d.Pitch,static_cast<ULONG>(d.ColorFormat)};
        const NTSTATUS gst=EpiGpuWddmProbe(&m_EpiRes,m_DeviceInfo.PhysicalDeviceObject,display,
                                           preVidMem != NULL ? static_cast<ULONGLONG>(preVidMemPa.QuadPart) : 0ULL,
                                           preVidMemSize);
        if (gst!=STATUS_NOT_FOUND && !NT_SUCCESS(gst))
        {
            EpiGpuSessionStop(1);
            EpiWddmFreeVidMem(&preVidMem, &preVidMemSize);
            CleanUp();
            return gst; // an armed W-2b/W-4a test must not silently become a CPU-only run
        }
    }
    // Epinephrine (WP2b-3b): software VSync from the INTF1 frame counter (read-only). If it cannot start,
    // ControlInterrupt fails and no VSync is reported (dxgkrnl was told at DriverEntry that we have VSync control).
    if (g_EpiSoftVsync)
    {
        // Device Parameters\EpiHwVsync: 0 = software VSync (default), 1 = hardware VSync, 2 = hardware VSync for
        // this start only (reset to 0 before use, so a hang cannot repeat at the next boot).
        BOOLEAN hw = FALSE;
        HANDLE hParams = NULL;
        HANDLE hDiag = NULL;
        if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hParams, &hDiag)))
        {
            const ULONG req = EpiQueryDword(hParams, L"EpiHwVsync", 0);
            if (req == 2)
            {
                EpiSetDword(hParams, L"EpiHwVsync", 0);
                ZwFlushKey(hParams);
            }
            hw = (req == 1 || req == 2) ? TRUE : FALSE;
            ZwClose(hDiag);
            ZwClose(hParams);
        }
        NTSTATUS vst = EpiVsyncStart(&m_Vsync, &m_EpiRes, &m_DxgkInterface, m_CurrentModes[0].DispInfo.Height, 0, hw);
        EpiTrace(L"VsyncStart hw%u st%X", (ULONG)hw, (ULONG)vst);
    }
    {
        // WP2b-5 brightness. Device Parameters (both reset to 0 and flushed before any DSI access when one-shot):
        //   EpiBrightness: 0 = off (default), 1 = offer the brightness interface (panel reported as internal),
        //                  2 = same, this start only.
        //   EpiBrightTest: 1..4095 = send that level once at start (one shot).
        HANDLE hParams = NULL;
        HANDLE hDiag = NULL;
        ULONG mode = 0;
        ULONG level = 0;
        ULONG panelPwr = 1;
        // EpiDynamicRefresh: 0 = 60 Hz only, 1 = also offer 90 / 120 Hz if the DSI link can carry them (default),
        // 2 = offer all three whatever the link can carry, this start only (test).
        ULONG refresh = 0;
        // Milestone C (W-7b-2): Device Parameters\EpiDeepStandby (0=OFF default, 1=C1 PoFx probe, 2=C2 one-shot, 3=C3 persistent).
        EPI_POFX_STATE pofxInit;
        EpiPofxInit(&pofxInit, EPI_DEEP_STANDBY_OFF, 0u, 0u);
        if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hParams, &hDiag)))
        {
            mode = EpiQueryDword(hParams, L"EpiBrightness", 0);
            level = EpiQueryDword(hParams, L"EpiBrightTest", 0);
            panelPwr = EpiQueryDword(hParams, L"EpiPanelPower", 1);
            refresh = EpiQueryDword(hParams, L"EpiDynamicRefresh", 1);
            const ULONG dsMode = EpiQueryDword(hParams, L"EpiDeepStandby", EPI_DEEP_STANDBY_OFF);
            const ULONG dsStrikes = EpiQueryDword(hParams, L"EpiDeepStandbyStrikes", 0);
            const ULONG dsInProg = EpiQueryDword(hParams, L"EpiDeepStandbyInProgress", 0);
            const ULONG dsDelaySec = EpiQueryDword(hParams, L"EpiDeepStandbyDelaySec", 0);
            EpiPofxInit(&pofxInit, dsMode, dsStrikes, dsInProg);
            EpiPofxSetDelaySec(&pofxInit, dsDelaySec);
            if (EpiPofxCheckBootStrike(&pofxInit))
            {
                const NTSTATUS modeWrite = EpiSetDword(hParams, L"EpiDeepStandby", pofxInit.Mode);
                EpiSetDword(hParams, L"EpiDeepStandbyStrikes", pofxInit.Strikes);
                // Keep a failed C1 marker until OFF is durable.
                if (dsMode != EPI_DEEP_STANDBY_POFX_PROBE ||
                    (NT_SUCCESS(modeWrite) && NT_SUCCESS(ZwFlushKey(hParams))))
                {
                    EpiSetDword(hParams, L"EpiDeepStandbyInProgress", pofxInit.InProgress);
                    ZwFlushKey(hParams);
                }
            }
            else if (pofxInit.Mode == EPI_DEEP_STANDBY_POFX_PROBE)
            {
                // Fail closed if the next boot cannot detect an interrupted probe.
                if (NT_SUCCESS(EpiSetDword(hParams, L"EpiDeepStandbyInProgress", 1)) &&
                    NT_SUCCESS(ZwFlushKey(hParams)))
                {
                    pofxInit.InProgress = 1u;
                }
                else
                {
                    EpiPofxInit(&pofxInit, EPI_DEEP_STANDBY_OFF, dsStrikes, 0u);
                }
            }
            EpiSetDword(hDiag, L"DeepStandbyMode", pofxInit.Mode);
            EpiSetDword(hDiag, L"DeepStandbyNumComp", EpiPofxGetNumComponents(&pofxInit));
            EpiSetDword(hDiag, L"DeepStandbyStrikes", pofxInit.Strikes);
            EpiSetDword(hDiag, L"DeepStandbyAutoDisabled", pofxInit.AutoDisabled);
            EpiSetDword(hDiag, L"DeepStandbyLastReason", pofxInit.LastReason);
            EpiSetDword(hDiag, L"DeepStandbyDelaySec", pofxInit.DelaySec);
            EpiSetDword(hDiag, L"DeepStandbyDelayArmed", pofxInit.DelayArmed);
            EpiSetDword(hDiag, L"DeepStandbyDelayFired", pofxInit.DelayFired);
            EpiSetDword(hDiag, L"DeepStandbyDelayCancelled", pofxInit.DelayCancelled);
            if (refresh == 2)
            {
                // One shot: only when the reset is on disk, so that a bad mode cannot come back at the next boot.
                if (!NT_SUCCESS(EpiSetDword(hParams, L"EpiDynamicRefresh", 1)) || !NT_SUCCESS(ZwFlushKey(hParams))) { refresh = 1; }
            }
            else if (refresh != 0) { refresh = 1; }
            if (mode == 2) { EpiSetDword(hParams, L"EpiBrightness", 0); }
            if (level != 0) { EpiSetDword(hParams, L"EpiBrightTest", 0); }
            if (mode == 2 || level != 0) { ZwFlushKey(hParams); }
            ZwClose(hDiag);
            ZwClose(hParams);
        }
        // Several rates need VSync control (real frequencies in the modes) and the 60 Hz panel timing of the POST mode.
        if (!g_EpiSoftVsync || !m_Panel.Valid || m_Panel.Timing.RefreshQ16 != EPI_REFRESH_DEFAULT_HZ << 16 ||
            m_Panel.Timing.HActive != m_CurrentModes[0].DispInfo.Width ||
            m_Panel.Timing.VActive != m_CurrentModes[0].DispInfo.Height)
        {
            refresh = 0;
        }
        if (mode == 1 || mode == 2 || panelPwr != 0 || refresh != 0 || pofxInit.Mode >= EPI_DEEP_STANDBY_POFX_PROBE ||
            (level != 0 && level <= EPI_BL_MAX_LEVEL))
        {
            NTSTATUS dst = EpiDsiStart(&m_Dsi, &m_EpiRes);
            m_Dsi.Pofx = pofxInit;
            m_Dsi.Enabled = (m_Dsi.Ready && (mode == 1 || mode == 2)) ? TRUE : FALSE;
            m_Dsi.PanelPowerEnabled = (m_Dsi.Ready && panelPwr != 0) ? TRUE : FALSE;
            EpiDsDelayInit((m_Dsi.Ready && pofxInit.Mode >= EPI_DEEP_STANDBY_ONESHOT && pofxInit.DelaySec > 0u) ? TRUE : FALSE);
            EpiTrace(L"DsiStart st%X ready%u bl%u pp%u ds%u dly%u", (ULONG)dst, (ULONG)m_Dsi.Ready,
                     (ULONG)m_Dsi.Enabled, (ULONG)m_Dsi.PanelPowerEnabled, m_Dsi.Pofx.Mode, m_Dsi.Pofx.DelaySec);
            if (NT_SUCCESS(dst))
            {
                if (refresh != 0 && NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hParams, &hDiag)))
                {
                    EpiDsiAuditLink(&m_Dsi, &m_EpiRes, hParams, hDiag);
                    ZwClose(hDiag);
                    ZwClose(hParams);
                }
                EpiDsiStartRefresh(&m_Dsi, &m_EpiRes, refresh);
                EpiTrace(L"Link boost%X step%u det%X mdp%u kHz div%u sent%u us of %u", m_Dsi.BoostStatus, m_Dsi.BoostStep,
                         m_Dsi.BoostDetail, m_Dsi.MdpKhz, m_Dsi.PllOutDiv, m_Dsi.MeasuredUs, m_Dsi.PeriodUs);
                // Milestone C (W-7b-2): Capture golden MDSS/DPU/DSC/DSI0/PHY/PLL snapshot AFTER 687 Mbps boost
                // into non-paged heap (m_Dsi.MdssSnap, never on stack). Zero extra MMIO when EpiDeepStandby == 0.
                if (m_Dsi.Ready && m_Dsi.Pofx.Mode >= EPI_DEEP_STANDBY_POFX_PROBE)
                {
                    NTSTATUS snapSt = STATUS_UNSUCCESSFUL;
                    if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hParams, &hDiag)))
                    {
                        snapSt = EpiDsiCaptureGoldenSnapshot(&m_Dsi, &m_EpiRes, hDiag);
                        ZwClose(hDiag);
                        ZwClose(hParams);
                    }
                    else
                    {
                        snapSt = EpiDsiCaptureGoldenSnapshot(&m_Dsi, &m_EpiRes, NULL);
                    }
                    const ULONG snapLines = (m_Dsi.MdssSnap != NULL && m_Dsi.MdssSnap->Valid != 0u) ? m_Dsi.MdssSnap->Lines : 0u;
                    EpiTrace(L"MdssSnap st%X rc%u lines%u ds%u ncomp%u", (ULONG)snapSt, m_Dsi.MdssSnapStatus,
                             snapLines, m_Dsi.Pofx.Mode, EpiPofxGetNumComponents(&m_Dsi.Pofx));
                }
            }
            if (m_Panel.Valid && (m_Dsi.RefreshMask & ~EPI_REFRESH_60) != 0)
            {
                EpiEdidAddRefreshRates(m_Panel.Edid, &m_Panel.Timing, m_Dsi.RefreshMask);
                if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hParams, &hDiag)))
                {
                    EpiSetValue(hDiag, L"Edid", REG_BINARY, m_Panel.Edid, EPI_EDID_SIZE);
                    ZwClose(hDiag);
                    ZwClose(hParams);
                }
            }
            EpiTrace(L"Refresh mode%u mask%X link%u kHz frame%u us te%X", m_Dsi.RefreshMode, m_Dsi.RefreshMask,
                     m_Dsi.LinkKhz, m_Dsi.TransferUs, m_Dsi.TeConfig);
            if (m_Dsi.Ready && level != 0 && level <= EPI_BL_MAX_LEVEL)
            {
                NTSTATUS bst = EpiDsiSendBrightness(&m_Dsi, level);
                EpiTrace(L"BrightTest %u st%X idle%u done%u", level, (ULONG)bst, m_Dsi.LastIdleUs, m_Dsi.LastDoneUs);
            }
        }
    }
    {
        // Device Parameters\EpiFastPresent: present path (blthw.cxx). Default 1.
        HANDLE hParams = NULL;
        HANDLE hDiag = NULL;
        if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hParams, &hDiag)))
        {
            const ULONG fp = EpiQueryDword(hParams, L"EpiFastPresent", 1);
            g_EpiFastPresent = (fp <= 2) ? fp : 1;
            EpiSetDword(hDiag, L"FastPresent", g_EpiFastPresent);
            EpiSetDword(hDiag, L"WddmMode", g_EpiWddmMode);   // W-1: 0 = display-only driver
            // Device Parameters\EpiGpuPresentVerify: P-2 compares the screen after each GPU present. Default 1.
            g_EpiGpuPresentVerify = EpiQueryDword(hParams, L"EpiGpuPresentVerify", 1) != 0 ? 1 : 0;
            EpiSetDword(hDiag, L"GpuPresentVerify", g_EpiGpuPresentVerify);
            ZwClose(hDiag);
            ZwClose(hParams);
        }
    }
    if (g_EpiWddmMode != 0)
    {
        // W-1 (section 9.21.72): video memory segment, CPU engine and CPU scanout. W-4a/W-4b add GPU/MDP scanout opt-in.
        const NTSTATUS wst = EpiWddmStart(this, &m_Wddm, preVidMem, preVidMemPa, preVidMemSize, &m_EpiRes, w4bFlip);
        if (NT_SUCCESS(wst)) { preVidMem = NULL; preVidMemSize = 0; }
        HANDLE hParams = NULL;
        HANDLE hDiag = NULL;
        if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hParams, &hDiag)))
        {
            EpiSetDword(hDiag, L"WddmStartStatus", (ULONG)wst);
            ZwClose(hDiag);
            ZwClose(hParams);
        }
        EpiTrace(L"WddmStart mode%u st%X", g_EpiWddmMode, (ULONG)wst);
        if (!NT_SUCCESS(wst))
        {
            EpiGpuWddmClearRestart();
            EpiGpuSessionStop(1);
            EpiWddmFreeVidMem(&preVidMem, &preVidMemSize);
            EpiDsDelayStop();
            EpiVsyncStop(&m_Vsync);
            EpiDsiStop(&m_Dsi);
            CleanUp();
            return wst;
        }
    }
    m_Flags.EDID_Attempted = FALSE;   // m_Panel.Edid was made again above
    m_Flags.DriverStarted = TRUE;
    EpiWddmSetIsrInterface(&m_DxgkInterface);   // W-3b: EpiWddmSyncIsr from here until StopDevice
    *pNumberOfViews = MAX_VIEWS;
    *pNumberOfChildren = MAX_CHILDREN;


   return STATUS_SUCCESS;
}

NTSTATUS BASIC_DISPLAY_DRIVER::StopDevice(VOID)
{
    PAGED_CODE();

    // Stop any pending delayed Deep Standby timer/DPC/workitem before tearing down WDDM/VSync/DSI.
    EpiDsDelayStop();
    // Stop the receiver first, while WDDM's borrowed root/data are still alive.
    // Clear saved warm-restart context first so no concurrent warm restart can start.
    // Detach completes/cancels any pending W-2b job before the worker is freed.
    EpiGpuWddmClearRestart();
    EpiGpuSessionStop(1);
    EpiWddmSetIsrInterface(NULL);   // the GPU owner (the only EpiWddmSyncIsr caller) is gone
    EpiWddmStop(&m_Wddm);
    EpiVsyncStop(&m_Vsync);
    EpiDsiStop(&m_Dsi);
    CleanUp();

    m_Flags.DriverStarted = FALSE;

    return STATUS_SUCCESS;
}

VOID BASIC_DISPLAY_DRIVER::CleanUp()
{
    PAGED_CODE();

    for (UINT Source = 0; Source < MAX_VIEWS; ++Source)
    {
        if (m_CurrentModes[Source].FrameBuffer.Ptr)
        {
            UnmapFrameBuffer(m_CurrentModes[Source].FrameBuffer.Ptr, m_CurrentModes[Source].DispInfo.Height * m_CurrentModes[Source].DispInfo.Pitch);
            m_CurrentModes[Source].FrameBuffer.Ptr = NULL;
            m_CurrentModes[Source].Flags.FrameBufferIsActive = FALSE;
        }
    }

}


NTSTATUS BASIC_DISPLAY_DRIVER::DispatchIoRequest(_In_  ULONG                 VidPnSourceId,
                                                 _In_  VIDEO_REQUEST_PACKET* pVideoRequestPacket)
{
    PAGED_CODE();

    BDD_ASSERT(pVideoRequestPacket != NULL);
    BDD_ASSERT(VidPnSourceId < MAX_VIEWS);

    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS BASIC_DISPLAY_DRIVER::SetPowerState(_In_  ULONG              HardwareUid,
                                             _In_  DEVICE_POWER_STATE DevicePowerState,
                                             _In_  POWER_ACTION       ActionType)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(ActionType);

    BDD_ASSERT((HardwareUid < MAX_CHILDREN) || (HardwareUid == DISPLAY_ADAPTER_HW_ID));

    if (HardwareUid == DISPLAY_ADAPTER_HW_ID)
    {
        const DEVICE_POWER_STATE prev = m_AdapterPowerState;
        // Modern Standby sends Adapter D3 (PowerActionNone / PowerActionSleep) shortly after Monitor D3.
        // Only cancel a pending delayed-collapse timer on shutdown/restart/hibernate transitions.
        if (DevicePowerState != PowerDeviceD0 &&
            ActionType != PowerActionNone &&
            ActionType != PowerActionSleep)
        {
            EpiDsDelayCancel(FALSE);
        }
        if (DevicePowerState != PowerDeviceD0) { EpiGpuSessionStop(2); } // P-1: no GPU session across D3
        if (DevicePowerState != PowerDeviceD0) { EpiVsyncPowerDown(&m_Vsync); }   // section 9.21.94
        if (DevicePowerState == PowerDeviceD0)
        {

            // When returning from D3 the device visibility defined to be off for all targets
            if (m_AdapterPowerState == PowerDeviceD3)
            {
                DXGKARG_SETVIDPNSOURCEVISIBILITY Visibility;
                Visibility.VidPnSourceId = D3DDDI_ID_ALL;
                Visibility.Visible = FALSE;
                SetVidPnSourceVisibility(&Visibility);
            }
        }

        // Store new adapter power state
        m_AdapterPowerState = DevicePowerState;
        EpiTrace(L"PwrAdp D%u->D%u act%u", (ULONG)prev - 1, (ULONG)DevicePowerState - 1, (ULONG)ActionType);
        return STATUS_SUCCESS;
    }
    else
    {
        const DEVICE_POWER_STATE prev = m_MonitorPowerState;
        m_MonitorPowerState = DevicePowerState;
        NTSTATUS pst = STATUS_SUCCESS;
        if (DevicePowerState != PowerDeviceD0)
        {
            // Milestone C (W-7b-2): Mode 2 (one-shot) or Mode 3 (persistent) with registered PoFx & golden snapshot.
            // Mode 0 (OFF) and Mode 1 (Stage C1 probe) stay 100% on the proven W-7b-1 panel-off path!
            if (DevicePowerState == PowerDeviceD3 && EpiPofxShouldCollapseOnStandby(&m_Dsi.Pofx) && m_Dsi.Pofx.RegisteredWithDxgk != 0u &&
                m_Dsi.MdssSnap != NULL && m_Dsi.MdssSnap->Valid != 0u)
            {
                if (m_Dsi.Pofx.DelaySec > 0u && m_DsDelayWorkItem != NULL)
                {
                    // W-7b-2 Delayed Deep Standby: immediate fast panel-off (0 nit), defer GDSC collapse.
                    EpiDsDelayCancel(FALSE);
                    if (m_Dsi.PanelPowerEnabled)
                    {
                        pst = EpiDsiSetPanelPower(&m_Dsi, FALSE);
                    }
                    (void)EpiDsDelayArm();
                }
                else
                {
                    m_Dsi.VsyncWasEnabled = (InterlockedCompareExchange(&m_Vsync.Enabled, 0, 0) != 0) ? TRUE : FALSE;
                    if (m_Dsi.VsyncWasEnabled) { (void)EpiVsyncControl(&m_Vsync, FALSE); }
                    else { EpiVsyncPowerDown(&m_Vsync); }
                    pst = EpiDsiEnterDeepStandby(&m_Dsi, &m_DxgkInterface, m_DeviceInfo.PhysicalDeviceObject);
                    if (DevicePowerState == PowerDeviceD3 && NT_SUCCESS(pst) &&
                        m_DxgkInterface.DxgkCbSetPowerComponentIdle != NULL && EpiPofxChangeRef(&m_Dsi.Pofx, false))
                    {
                        if (m_DxgkInterface.DxgkCbSetPowerComponentLatency != NULL)
                        {
                            m_DxgkInterface.DxgkCbSetPowerComponentLatency(
                                m_DxgkInterface.DeviceHandle, EPI_POFX_COMP_G0MD, 10000000ULL);
                        }
                        m_DxgkInterface.DxgkCbSetPowerComponentIdle(m_DxgkInterface.DeviceHandle, EPI_POFX_COMP_G0MD);
                    }
                }
            }
            else if (m_Dsi.PanelPowerEnabled)
            {
                pst = EpiDsiSetPanelPower(&m_Dsi, FALSE);
            }
        }
        else
        {
            // Cancel any pending delayed-collapse timer and wait for an in-flight workitem
            // at PASSIVE_LEVEL WITHOUT holding m_Dsi.Lock.
            EpiDsDelayCancel(TRUE);
            // Active can synchronously finish F0. Preserve the need to restore vsync.
            const bool restoring = !EpiMdssGuardIsPowered(&g_EpiMdssGuard) ||
                m_Dsi.Pofx.FState[EPI_POFX_COMP_G0MD] != 0u || m_Dsi.Pofx.TeardownPrepared != 0u;
            const BOOLEAN wasInF1 = (m_Dsi.Pofx.FState[EPI_POFX_COMP_G0MD] != 0u) ? TRUE : FALSE;
            if (m_Dsi.Pofx.RegisteredWithDxgk != 0u && m_DxgkInterface.DxgkCbSetPowerComponentActive != NULL &&
                EpiPofxChangeRef(&m_Dsi.Pofx, true))
            {
                if (wasInF1) { EpiWddmResetPofxF0(m_Wddm); }
                if (m_DxgkInterface.DxgkCbSetPowerComponentLatency != NULL)
                {
                    m_DxgkInterface.DxgkCbSetPowerComponentLatency(
                        m_DxgkInterface.DeviceHandle, EPI_POFX_COMP_G0MD, 0ULL);
                }
                m_DxgkInterface.DxgkCbSetPowerComponentActive(m_DxgkInterface.DeviceHandle, EPI_POFX_COMP_G0MD);
                if (wasInF1) { (void)EpiWddmWaitPofxF0(m_Wddm, 2000u); }
            }
            if (restoring)
            {
                // Fallback for rapid D3->D0 double-tap inside PoFx's residency window (when FState[0] stayed 0
                // so PoFx skipped SetPowerComponentFState(0, 0), leaving TeardownPrepared == 1).
                if (m_Dsi.Pofx.TeardownPrepared != 0u)
                {
                    pst = EpiDsiExitDeepStandby(&m_Dsi, m_DeviceInfo.PhysicalDeviceObject, EPI_VIG0_BOOT_FB_PA);
                }
                if (EpiMdssGuardIsPowered(&g_EpiMdssGuard) && m_Dsi.VsyncWasEnabled)
                {
                    (void)EpiVsyncControl(&m_Vsync, TRUE);
                    m_Dsi.VsyncWasEnabled = FALSE;
                }
            }
            else if (m_Dsi.PanelPowerEnabled)
            {
                pst = EpiDsiSetPanelPower(&m_Dsi, TRUE);
            }
        }
        EpiTrace(L"PwrMon u%u D%u->D%u st%X ctrl%X off%u on%u ds%u reg%u f0%u dly%u/%u/%u/%u",
                 HardwareUid, (ULONG)prev - 1, (ULONG)DevicePowerState - 1, (ULONG)pst,
                 m_Dsi.LastCtrlOnWake, m_Dsi.PowerOffs, m_Dsi.PowerOns,
                 m_Dsi.Pofx.Mode, m_Dsi.Pofx.RegisteredWithDxgk, m_Dsi.Pofx.FState[EPI_POFX_COMP_G0MD],
                 m_Dsi.Pofx.DelaySec, m_Dsi.Pofx.DelayArmed, m_Dsi.Pofx.DelayFired, m_Dsi.Pofx.DelayCancelled);
        return STATUS_SUCCESS;
    }
}

NTSTATUS BASIC_DISPLAY_DRIVER::QueryChildRelations(_Out_writes_bytes_(ChildRelationsSize) DXGK_CHILD_DESCRIPTOR* pChildRelations,
                                                   _In_                             ULONG                  ChildRelationsSize)
{
    PAGED_CODE();

    BDD_ASSERT(pChildRelations != NULL);

    // The last DXGK_CHILD_DESCRIPTOR in the array of pChildRelations must remain zeroed out, so we subtract this from the count
    ULONG ChildRelationsCount = (ChildRelationsSize / sizeof(DXGK_CHILD_DESCRIPTOR)) - 1;
    BDD_ASSERT(ChildRelationsCount <= MAX_CHILDREN);

    for (UINT ChildIndex = 0; ChildIndex < ChildRelationsCount; ++ChildIndex)
    {
        pChildRelations[ChildIndex].ChildDeviceType = TypeVideoOutput;
        pChildRelations[ChildIndex].ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;
        pChildRelations[ChildIndex].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = (m_CurrentModes[0].Flags.IsInternal || m_Dsi.Enabled) ? D3DKMDT_VOT_INTERNAL : D3DKMDT_VOT_OTHER;
        pChildRelations[ChildIndex].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
        pChildRelations[ChildIndex].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
        // TODO: Replace 0 with the actual ACPI ID of the child device, if available
        pChildRelations[ChildIndex].AcpiUid = 0;
        pChildRelations[ChildIndex].ChildUid = ChildIndex;
    }

    return STATUS_SUCCESS;
}

NTSTATUS BASIC_DISPLAY_DRIVER::QueryInterface(_Inout_ PQUERY_INTERFACE pQueryInterface)
{
    PAGED_CODE();
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    if (m_Dsi.Enabled)
    {
        st = EpiBrightnessQueryInterface(this, pQueryInterface);
    }
    const ULONG g = (pQueryInterface->InterfaceType != NULL) ? pQueryInterface->InterfaceType->Data1 : 0;
    EpiTrace(L"QI %08X v%u sz%u st%X", g, (ULONG)pQueryInterface->Version, (ULONG)pQueryInterface->Size, (ULONG)st);
    return st;
}

NTSTATUS BASIC_DISPLAY_DRIVER::EpiBrightnessSet(UCHAR Percent)
{
    PAGED_CODE();
    if (Percent > 100) { return STATUS_INVALID_PARAMETER; }
    const ULONG level = EpiDsiPercentToLevel(Percent);
    NTSTATUS st = EpiDsiSendBrightness(&m_Dsi, level);
    if (NT_SUCCESS(st)) { m_Dsi.Percent = Percent; }
    EpiTrace(L"Bl %u lv%u st%X idle%u done%u", (ULONG)Percent, level, (ULONG)st, m_Dsi.LastIdleUs, m_Dsi.LastDoneUs);
    return st;
}

NTSTATUS BASIC_DISPLAY_DRIVER::QueryChildStatus(_Inout_ DXGK_CHILD_STATUS* pChildStatus,
                                                _In_    BOOLEAN            NonDestructiveOnly)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(NonDestructiveOnly);
    BDD_ASSERT(pChildStatus != NULL);
    BDD_ASSERT(pChildStatus->ChildUid < MAX_CHILDREN);

    switch (pChildStatus->Type)
    {
        case StatusConnection:
        {
            // HpdAwarenessInterruptible was reported since HpdAwarenessNone is deprecated.
            // However, BDD has no knowledge of HotPlug events, so just always return connected.
            pChildStatus->HotPlug.Connected = IsDriverActive();
            return STATUS_SUCCESS;
        }

        case StatusRotation:
        {
            // D3DKMDT_MOA_NONE was reported, so this should never be called
            BDD_LOG_ERROR0("Child status being queried for StatusRotation even though D3DKMDT_MOA_NONE was reported");
            return STATUS_INVALID_PARAMETER;
        }

        default:
        {
            BDD_LOG_WARNING1("Unknown pChildStatus->Type (0x%I64x) requested.", pChildStatus->Type);
            return STATUS_NOT_SUPPORTED;
        }
    }
}

// EDID retrieval
NTSTATUS BASIC_DISPLAY_DRIVER::QueryDeviceDescriptor(_In_    ULONG                   ChildUid,
                                                     _Inout_ DXGK_DEVICE_DESCRIPTOR* pDeviceDescriptor)
{
    PAGED_CODE();

    BDD_ASSERT(pDeviceDescriptor != NULL);
    BDD_ASSERT(ChildUid < MAX_CHILDREN);

    // If we haven't successfully retrieved an EDID yet (invalid ones are ok, so long as it was retrieved)
    if (!m_Flags.EDID_Attempted)
    {
        GetEdid(ChildUid);
    }
    EpiTrace(L"Desc c%u off%u len%u ok%u d2tag%X", ChildUid, pDeviceDescriptor->DescriptorOffset, pDeviceDescriptor->DescriptorLength,
             (ULONG)(m_Flags.EDID_Retrieved && m_Flags.EDID_ValidHeader && m_Flags.EDID_ValidChecksum), (ULONG)m_EDIDs[ChildUid][75]);

    if (!m_Flags.EDID_Retrieved || !m_Flags.EDID_ValidHeader || !m_Flags.EDID_ValidChecksum)
    {
        // Report no EDID if a valid one wasn't retrieved
        return STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED;
    }
    else if (pDeviceDescriptor->DescriptorOffset == 0)
    {
        // Only the base block is supported
        RtlCopyMemory(pDeviceDescriptor->DescriptorBuffer,
                      m_EDIDs[ChildUid],
                      min(pDeviceDescriptor->DescriptorLength, EDID_V1_BLOCK_SIZE));

        return STATUS_SUCCESS;
    }
    else
    {
        return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    }
}

NTSTATUS BASIC_DISPLAY_DRIVER::QueryAdapterInfo(_In_ CONST DXGKARG_QUERYADAPTERINFO* pQueryAdapterInfo)
{
    PAGED_CODE();

    BDD_ASSERT(pQueryAdapterInfo != NULL);

    switch (pQueryAdapterInfo->Type)
    {
        case DXGKQAITYPE_DRIVERCAPS:
        {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DRIVERCAPS))
            {
                BDD_LOG_ERROR2("pQueryAdapterInfo->OutputDataSize (0x%I64x) is smaller than sizeof(DXGK_DRIVERCAPS) (0x%I64x)", pQueryAdapterInfo->OutputDataSize, sizeof(DXGK_DRIVERCAPS));
                return STATUS_BUFFER_TOO_SMALL;
            }

            DXGK_DRIVERCAPS* pDriverCaps = (DXGK_DRIVERCAPS*)pQueryAdapterInfo->pOutputData;

            // Nearly all fields must be initialized to zero, so zero out to start and then change those that are non-zero.
            // Fields are zero since BDD is Display-Only and therefore does not support any of the render related fields.
            // It also doesn't support hardware interrupts, gamma ramps, etc.
            RtlZeroMemory(pDriverCaps, sizeof(DXGK_DRIVERCAPS));

            pDriverCaps->WDDMVersion = DXGKDDI_WDDMv1_2;
            pDriverCaps->HighestAcceptableAddress.QuadPart = -1;

            pDriverCaps->SupportNonVGA = TRUE;
            pDriverCaps->SupportSmoothRotation = TRUE;

            return STATUS_SUCCESS;
        }

        case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
        {
            DXGK_DISPLAY_DRIVERCAPS_EXTENSION* pDriverDisplayCaps;

            if (pQueryAdapterInfo->OutputDataSize < sizeof(*pDriverDisplayCaps))
            {
                BDD_LOG_ERROR2("pQueryAdapterInfo->OutputDataSize (0x%I64x) is smaller than sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION) (0x%I64x)",
                               pQueryAdapterInfo->OutputDataSize,
                               sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION));

                return STATUS_INVALID_PARAMETER;
            }

            pDriverDisplayCaps = (DXGK_DISPLAY_DRIVERCAPS_EXTENSION*)pQueryAdapterInfo->pOutputData;

            // Reset all caps values
            RtlZeroMemory(pDriverDisplayCaps, pQueryAdapterInfo->OutputDataSize);

            // We claim to support virtual display mode.
            pDriverDisplayCaps->VirtualModeSupport = 1;

            return STATUS_SUCCESS;
        }

        default:
        {
            // BDD does not need to support any other adapter information types
            BDD_LOG_WARNING1("Unknown QueryAdapterInfo Type (0x%I64x) requested", pQueryAdapterInfo->Type);
            return STATUS_NOT_SUPPORTED;
        }
    }
}


NTSTATUS BASIC_DISPLAY_DRIVER::CheckHardware()
{
    PAGED_CODE();

    NTSTATUS Status;
    ULONG VendorID;
    ULONG DeviceID;

// TODO: If developing a driver for PCI based hardware, then use the second method to retrieve Vendor/Device IDs.
// If developing for non-PCI based hardware (i.e. ACPI based hardware), use the first method to retrieve the IDs.
#if 1 // ACPI-based device

    // Get the Vendor & Device IDs on non-PCI system
    ACPI_EVAL_INPUT_BUFFER_COMPLEX AcpiInputBuffer = {0};
    AcpiInputBuffer.Signature = ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE;
    AcpiInputBuffer.MethodNameAsUlong = ACPI_METHOD_HARDWARE_ID;
    AcpiInputBuffer.Size = 0;
    AcpiInputBuffer.ArgumentCount = 0;

    BYTE OutputBuffer[sizeof(ACPI_EVAL_OUTPUT_BUFFER) + 0x10];
    RtlZeroMemory(OutputBuffer, sizeof(OutputBuffer));
    ACPI_EVAL_OUTPUT_BUFFER* pAcpiOutputBuffer = reinterpret_cast<ACPI_EVAL_OUTPUT_BUFFER*>(&OutputBuffer);

    Status = m_DxgkInterface.DxgkCbEvalAcpiMethod(m_DxgkInterface.DeviceHandle,
                                                  DISPLAY_ADAPTER_HW_ID,
                                                  &AcpiInputBuffer,
                                                  sizeof(AcpiInputBuffer),
                                                  pAcpiOutputBuffer,
                                                  sizeof(OutputBuffer));
    if (!NT_SUCCESS(Status))
    {
        BDD_LOG_ERROR1("DxgkCbReadDeviceSpace failed to get hardware IDs with status 0x%I64x", Status);
        return Status;
    }

    VendorID = ((ULONG*)(pAcpiOutputBuffer->Argument[0].Data))[0];
    DeviceID = ((ULONG*)(pAcpiOutputBuffer->Argument[0].Data))[1];

#else // PCI-based device

    // Get the Vendor & Device IDs on PCI system
    PCI_COMMON_HEADER Header = {0};
    ULONG BytesRead;

    Status = m_DxgkInterface.DxgkCbReadDeviceSpace(m_DxgkInterface.DeviceHandle,
                                                   DXGK_WHICHSPACE_CONFIG,
                                                   &Header,
                                                   0,
                                                   sizeof(Header),
                                                   &BytesRead);

    if (!NT_SUCCESS(Status))
    {
        BDD_LOG_ERROR1("DxgkCbReadDeviceSpace failed with status 0x%I64x", Status);
        return Status;
    }

    VendorID = Header.VendorID;
    DeviceID = Header.DeviceID;

#endif

    // TODO: Replace 0x1414 with your Vendor ID
    if (VendorID == 0x1414)
    {
        switch (DeviceID)
        {
            // TODO: Replace the case statements below with the Device IDs supported by this driver
            case 0x0000:
            case 0xFFFF: return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_DRIVER_MISMATCH;
}

// Even though Sample Basic Display Driver does not support hardware cursors, and reports such
// in QueryAdapterInfo. This function can still be called to set the pointer to not visible
NTSTATUS BASIC_DISPLAY_DRIVER::SetPointerPosition(_In_ CONST DXGKARG_SETPOINTERPOSITION* pSetPointerPosition)
{
    PAGED_CODE();

    BDD_ASSERT(pSetPointerPosition != NULL);
    BDD_ASSERT(pSetPointerPosition->VidPnSourceId < MAX_VIEWS);

    if (!(pSetPointerPosition->Flags.Visible))
    {
        return STATUS_SUCCESS;
    }
    else
    {
        BDD_LOG_ASSERTION0("SetPointerPosition should never be called to set the pointer to visible since BDD doesn't support hardware cursors.");
        return STATUS_UNSUCCESSFUL;
    }
}

// Basic Sample Display Driver does not support hardware cursors, and reports such
// in QueryAdapterInfo. Therefore this function should never be called.
NTSTATUS BASIC_DISPLAY_DRIVER::SetPointerShape(_In_ CONST DXGKARG_SETPOINTERSHAPE* pSetPointerShape)
{
    PAGED_CODE();

    BDD_ASSERT(pSetPointerShape != NULL);
    BDD_LOG_ASSERTION0("SetPointerShape should never be called since BDD doesn't support hardware cursors.");

    return STATUS_NOT_IMPLEMENTED;
}
NTSTATUS BASIC_DISPLAY_DRIVER::PresentDisplayOnly(_In_ CONST DXGKARG_PRESENT_DISPLAYONLY* pPresentDisplayOnly)
{
    PAGED_CODE();

    BDD_ASSERT(pPresentDisplayOnly != NULL);
    BDD_ASSERT(pPresentDisplayOnly->VidPnSourceId < MAX_VIEWS);

    if (pPresentDisplayOnly->BytesPerPixel < MIN_BYTES_PER_PIXEL_REPORTED)
    {
        // Only >=32bpp modes are reported, therefore this Present should never pass anything less than 4 bytes per pixel
        BDD_LOG_ERROR1("pPresentDisplayOnly->BytesPerPixel is 0x%I64x, which is lower than the allowed.", pPresentDisplayOnly->BytesPerPixel);
        return STATUS_INVALID_PARAMETER;
    }

    // If it is in monitor off state or source is not supposed to be visible, don't present anything to the screen
    if ((m_MonitorPowerState > PowerDeviceD0) ||
        (m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].Flags.SourceNotVisible))
    {
        return STATUS_SUCCESS;
    }

    // Present is only valid if the target is actively connected to this source
    if (m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].Flags.FrameBufferIsActive)
    {

        // If actual pixels are coming through, will need to completely zero out physical address next time in BlackOutScreen
        m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].ZeroedOutStart.QuadPart = 0;
        m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].ZeroedOutEnd.QuadPart = 0;


        D3DKMDT_VIDPN_PRESENT_PATH_ROTATION RotationNeededByFb = pPresentDisplayOnly->Flags.Rotate ?
                                                                 m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].Rotation :
                                                                 D3DKMDT_VPPR_IDENTITY;
            BYTE* pDst = (BYTE*)m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].FrameBuffer.Ptr;
            UINT DstBitPerPixel = BPPFromPixelFormat(m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].DispInfo.ColorFormat);
            if (m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].Scaling == D3DKMDT_VPPS_CENTERED)
            {
                UINT CenterShift = (m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].DispInfo.Height -
                    m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].SrcModeHeight)*m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].DispInfo.Pitch;
                CenterShift += (m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].DispInfo.Width -
                    m_CurrentModes[pPresentDisplayOnly->VidPnSourceId].SrcModeWidth)*DstBitPerPixel/8;
                pDst += (int)CenterShift/2;
            }
            return m_HardwareBlt[pPresentDisplayOnly->VidPnSourceId].ExecutePresentDisplayOnly(pDst,
                                                                    DstBitPerPixel,
                                                                    (BYTE*)pPresentDisplayOnly->pSource,
                                                                    pPresentDisplayOnly->BytesPerPixel,
                                                                    pPresentDisplayOnly->Pitch,
                                                                    pPresentDisplayOnly->NumMoves,
                                                                    pPresentDisplayOnly->pMoves,
                                                                    pPresentDisplayOnly->NumDirtyRects,
                                                                    pPresentDisplayOnly->pDirtyRect,
                                                                    RotationNeededByFb);
    }

    return STATUS_SUCCESS;
}

NTSTATUS BASIC_DISPLAY_DRIVER::StopDeviceAndReleasePostDisplayOwnership(_In_  D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                                                        _Out_ DXGK_DISPLAY_INFORMATION*      pDisplayInfo)
{
    PAGED_CODE();

    BDD_ASSERT(TargetId < MAX_CHILDREN);


    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId = FindSourceForTarget(TargetId, TRUE);

    // In case BDD is the next driver to run, the monitor should not be off, since
    // this could cause the BIOS to hang when the EDID is retrieved on Start.
    if (m_MonitorPowerState > PowerDeviceD0)
    {
        SetPowerState(TargetId, PowerDeviceD0, PowerActionNone);
    }

    // The driver has to black out the display and ensure it is visible when releasing ownership
    BlackOutScreen(SourceId);

    *pDisplayInfo = m_CurrentModes[SourceId].DispInfo;

    return StopDevice();
}

NTSTATUS BASIC_DISPLAY_DRIVER::QueryVidPnHWCapability(_Inout_ DXGKARG_QUERYVIDPNHWCAPABILITY* pVidPnHWCaps)
{
    PAGED_CODE();

    BDD_ASSERT(pVidPnHWCaps != NULL);
    BDD_ASSERT(pVidPnHWCaps->SourceId < MAX_VIEWS);
    BDD_ASSERT(pVidPnHWCaps->TargetId < MAX_CHILDREN);

    pVidPnHWCaps->VidPnHWCaps.DriverRotation             = 1; // BDD does rotation in software
    pVidPnHWCaps->VidPnHWCaps.DriverScaling              = 0; // BDD does not support scaling
    pVidPnHWCaps->VidPnHWCaps.DriverCloning              = 0; // BDD does not support clone
    pVidPnHWCaps->VidPnHWCaps.DriverColorConvert         = 1; // BDD does color conversions in software
    pVidPnHWCaps->VidPnHWCaps.DriverLinkedAdapaterOutput = 0; // BDD does not support linked adapters
    pVidPnHWCaps->VidPnHWCaps.DriverRemoteDisplay        = 0; // BDD does not support remote displays

    return STATUS_SUCCESS;
}

NTSTATUS BASIC_DISPLAY_DRIVER::GetEdid(D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    PAGED_CODE();

    BDD_ASSERT_CHK(!m_Flags.EDID_Attempted);

    NTSTATUS Status = STATUS_SUCCESS;
    RtlZeroMemory(m_EDIDs[TargetId], sizeof(m_EDIDs[TargetId]));

    // Epinephrine: the integrated panel EDID is synthesized from PCFG in StartDevice (EpiPanelLoad).
    if (m_Panel.Valid && m_Panel.UseEdid && TargetId < MAX_CHILDREN)
    {
        RtlCopyMemory(m_EDIDs[TargetId], m_Panel.Edid, EDID_V1_BLOCK_SIZE);
        m_Flags.EDID_Retrieved = TRUE;
        m_Flags.EDID_ValidHeader = IsEdidHeaderValid(m_EDIDs[TargetId]);
        m_Flags.EDID_ValidChecksum = IsEdidChecksumValid(m_EDIDs[TargetId]);
    }

    m_Flags.EDID_Attempted = TRUE;

    return Status;
}

VOID BASIC_DISPLAY_DRIVER::BlackOutScreen(D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId)
{
    PAGED_CODE();


    UINT ScreenHeight = m_CurrentModes[SourceId].DispInfo.Height;
    UINT ScreenPitch = m_CurrentModes[SourceId].DispInfo.Pitch;

    PHYSICAL_ADDRESS NewPhysAddrStart = m_CurrentModes[SourceId].DispInfo.PhysicAddress;
    PHYSICAL_ADDRESS NewPhysAddrEnd;
    NewPhysAddrEnd.QuadPart = NewPhysAddrStart.QuadPart + (ScreenHeight * ScreenPitch);

    if (m_CurrentModes[SourceId].Flags.FrameBufferIsActive)
    {
        BYTE* MappedAddr = reinterpret_cast<BYTE*>(m_CurrentModes[SourceId].FrameBuffer.Ptr);

        // Zero any memory at the start that hasn't been zeroed recently
        if (NewPhysAddrStart.QuadPart < m_CurrentModes[SourceId].ZeroedOutStart.QuadPart)
        {
            if (NewPhysAddrEnd.QuadPart < m_CurrentModes[SourceId].ZeroedOutStart.QuadPart)
            {
                // No overlap
                RtlZeroMemory(MappedAddr, ScreenHeight * ScreenPitch);
            }
            else
            {
                RtlZeroMemory(MappedAddr, (UINT)(m_CurrentModes[SourceId].ZeroedOutStart.QuadPart - NewPhysAddrStart.QuadPart));
            }
        }

        // Zero any memory at the end that hasn't been zeroed recently
        if (NewPhysAddrEnd.QuadPart > m_CurrentModes[SourceId].ZeroedOutEnd.QuadPart)
        {
            if (NewPhysAddrStart.QuadPart > m_CurrentModes[SourceId].ZeroedOutEnd.QuadPart)
            {
                // No overlap
                // NOTE: When actual pixels were the most recent thing drawn, ZeroedOutStart & ZeroedOutEnd will both be 0
                // and this is the path that will be used to black out the current screen.
                RtlZeroMemory(MappedAddr, ScreenHeight * ScreenPitch);
            }
            else
            {
                RtlZeroMemory(MappedAddr, (UINT)(NewPhysAddrEnd.QuadPart - m_CurrentModes[SourceId].ZeroedOutEnd.QuadPart));
            }
        }
    }

    m_CurrentModes[SourceId].ZeroedOutStart.QuadPart = NewPhysAddrStart.QuadPart;
    m_CurrentModes[SourceId].ZeroedOutEnd.QuadPart = NewPhysAddrEnd.QuadPart;

}

NTSTATUS BASIC_DISPLAY_DRIVER::WriteHWInfoStr(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _In_ PCSTR pszValue)
{
    PAGED_CODE();

    NTSTATUS Status;
    ANSI_STRING AnsiStrValue;
    UNICODE_STRING UnicodeStrValue;
    UNICODE_STRING UnicodeStrValueName;

    // ZwSetValueKey wants the ValueName as a UNICODE_STRING
    RtlInitUnicodeString(&UnicodeStrValueName, pszwValueName);

    // REG_SZ is for WCHARs, there is no equivalent for CHARs
    // Use the ansi/unicode conversion functions to get from PSTR to PWSTR
    RtlInitAnsiString(&AnsiStrValue, pszValue);
    Status = RtlAnsiStringToUnicodeString(&UnicodeStrValue, &AnsiStrValue, TRUE);
    if (!NT_SUCCESS(Status))
    {
        BDD_LOG_ERROR1("RtlAnsiStringToUnicodeString failed with Status: 0x%I64x", Status);
        return Status;
    }

    // Write the value to the registry
    Status = ZwSetValueKey(DevInstRegKeyHandle,
                           &UnicodeStrValueName,
                           0,
                           REG_SZ,
                           UnicodeStrValue.Buffer,
                           UnicodeStrValue.MaximumLength);

    // Free the earlier allocated unicode string
    RtlFreeUnicodeString(&UnicodeStrValue);

    if (!NT_SUCCESS(Status))
    {
        BDD_LOG_ERROR1("ZwSetValueKey failed with Status: 0x%I64x", Status);
    }

    return Status;
}

NTSTATUS BASIC_DISPLAY_DRIVER::RegisterHWInfo()
{
    PAGED_CODE();

    NTSTATUS Status;

    PCSTR StrHWInfoChipType = "Qualcomm Adreno 642L";
    PCSTR StrHWInfoDacType = "Internal";
    PCSTR StrHWInfoAdapterString = "Epinephrine Adreno 642L (Akatsuki)";
    PCSTR StrHWInfoBiosString = "SM7325 / Akatsuki";

    HANDLE DevInstRegKeyHandle;
    Status = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &DevInstRegKeyHandle);
    if (!NT_SUCCESS(Status))
    {
        BDD_LOG_ERROR2("IoOpenDeviceRegistryKey failed for PDO: 0x%I64x, Status: 0x%I64x", m_pPhysicalDevice, Status);
        return Status;
    }

    Status = WriteHWInfoStr(DevInstRegKeyHandle, L"HardwareInformation.ChipType", StrHWInfoChipType);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = WriteHWInfoStr(DevInstRegKeyHandle, L"HardwareInformation.DacType", StrHWInfoDacType);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = WriteHWInfoStr(DevInstRegKeyHandle, L"HardwareInformation.AdapterString", StrHWInfoAdapterString);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = WriteHWInfoStr(DevInstRegKeyHandle, L"HardwareInformation.BiosString", StrHWInfoBiosString);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    // MemorySize is a ULONG, unlike the others which are all strings
    UNICODE_STRING ValueNameMemorySize;
    RtlInitUnicodeString(&ValueNameMemorySize, L"HardwareInformation.MemorySize");
    DWORD MemorySize = 0; // BDD has no access to video memory
    Status = ZwSetValueKey(DevInstRegKeyHandle,
                           &ValueNameMemorySize,
                           0,
                           REG_DWORD,
                           &MemorySize,
                           sizeof(MemorySize));
    if (!NT_SUCCESS(Status))
    {
        BDD_LOG_ERROR1("ZwSetValueKey for MemorySize failed with Status: 0x%I64x", Status);
        return Status;
    }

    return Status;
}

//
// Delayed Deep Standby (W-7b-2, Device Parameters\EpiDeepStandbyDelaySec)
//
#pragma code_seg(push)
#pragma code_seg()
static VOID EpiDsDelayTimerDpc(_In_ PKDPC Dpc,
                               _In_opt_ PVOID DeferredContext,
                               _In_opt_ PVOID SystemArgument1,
                               _In_opt_ PVOID SystemArgument2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
    BASIC_DISPLAY_DRIVER* self = static_cast<BASIC_DISPLAY_DRIVER*>(DeferredContext);
    if (self == NULL) { return; }
    self->EpiDsDelayTimerDpcRun();
}

static VOID EpiDsDelayWorkItemCb(_In_ PDEVICE_OBJECT DeviceObject, _In_opt_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    BASIC_DISPLAY_DRIVER* self = static_cast<BASIC_DISPLAY_DRIVER*>(Context);
    if (self == NULL) { return; }
    self->EpiDsDelayWorkItemRun();
}

VOID BASIC_DISPLAY_DRIVER::EpiDsDelayTimerDpcRun(VOID)
{
    KeAcquireSpinLockAtDpcLevel(&m_DsDelayLock);
    const ULONGLONG now = KeQueryInterruptTime();
    const ULONG gen = m_Dsi.Pofx.DelayGeneration;
    if (m_DsDelayWorkItem != NULL &&
        (m_DsDelayDeadline100Ns == 0ULL || (LONGLONG)(m_DsDelayDeadline100Ns - now) <= 500000LL) &&
        EpiPofxDelayCanFire(&m_Dsi.Pofx, gen, m_DsDelayMonitorD3 != FALSE))
    {
        m_DsDelayWorkGen = gen;
        if (!m_DsDelayWorkQueued)
        {
            m_DsDelayWorkQueued = TRUE;
            KeClearEvent(&m_DsDelayWorkIdle);
            IoQueueWorkItem(m_DsDelayWorkItem, EpiDsDelayWorkItemCb, DelayedWorkQueue, this);
        }
    }
    KeReleaseSpinLockFromDpcLevel(&m_DsDelayLock);
}

VOID BASIC_DISPLAY_DRIVER::EpiDsDelayWorkItemRun(VOID)
{
    for (;;)
    {
        KIRQL irql;
        KeAcquireSpinLock(&m_DsDelayLock, &irql);
        const ULONG gen = m_DsDelayWorkGen;
        const BOOLEAN stopping = (m_Dsi.Pofx.DelayStopping != 0u) ? TRUE : FALSE;
        m_DsDelayWorkGen = 0u;
        KeReleaseSpinLock(&m_DsDelayLock, irql);

        if (!stopping && gen != 0u)
        {
            EpiDsDelayExecuteCollapse(gen);
        }

        KeAcquireSpinLock(&m_DsDelayLock, &irql);
        if (m_DsDelayWorkGen == 0u || m_Dsi.Pofx.DelayStopping != 0u)
        {
            m_DsDelayWorkQueued = FALSE;
            m_DsDelayWorkGen = 0u;
            KeSetEvent(&m_DsDelayWorkIdle, 0, FALSE);
            KeReleaseSpinLock(&m_DsDelayLock, irql);
            return;
        }
        KeReleaseSpinLock(&m_DsDelayLock, irql);
    }
}
#pragma code_seg(pop)

VOID BASIC_DISPLAY_DRIVER::EpiDsDelayInit(BOOLEAN AllocWorkItem)
{
    PAGED_CODE();
    KeInitializeSpinLock(&m_DsDelayLock);
    KeInitializeTimer(&m_DsDelayTimer);
    KeInitializeDpc(&m_DsDelayDpc, EpiDsDelayTimerDpc, this);
    KeInitializeEvent(&m_DsDelayWorkIdle, NotificationEvent, TRUE);
    m_DsDelayDeadline100Ns = 0ULL;
    m_DsDelayWorkGen = 0u;
    m_DsDelayMonitorD3 = FALSE;
    m_DsDelayWorkQueued = FALSE;
    m_DsDelayWorkItem = (AllocWorkItem && m_DeviceInfo.PhysicalDeviceObject != NULL)
        ? IoAllocateWorkItem(m_DeviceInfo.PhysicalDeviceObject)
        : NULL;
    m_DsDelayInitialized = TRUE;
}

BOOLEAN BASIC_DISPLAY_DRIVER::EpiDsDelayArm(VOID)
{
    PAGED_CODE();
    if (!m_DsDelayInitialized || m_DsDelayWorkItem == NULL) { return FALSE; }
    KIRQL irql;
    KeAcquireSpinLock(&m_DsDelayLock, &irql);
    m_DsDelayMonitorD3 = TRUE;
    unsigned int gen = 0u;
    const BOOLEAN armed = EpiPofxDelayArm(&m_Dsi.Pofx, &gen) ? TRUE : FALSE;
    if (armed)
    {
        const LONGLONG delay100Ns = 10000000LL * static_cast<LONGLONG>(m_Dsi.Pofx.DelaySec);
        m_DsDelayDeadline100Ns = KeQueryInterruptTime() + static_cast<ULONGLONG>(delay100Ns);
        LARGE_INTEGER due;
        due.QuadPart = -delay100Ns;
        (void)KeSetTimer(&m_DsDelayTimer, due, &m_DsDelayDpc);
    }
    KeReleaseSpinLock(&m_DsDelayLock, irql);
    return armed;
}

VOID BASIC_DISPLAY_DRIVER::EpiDsDelayCancel(BOOLEAN CountAsCancel)
{
    PAGED_CODE();
    if (!m_DsDelayInitialized) { return; }
    KIRQL irql;
    KeAcquireSpinLock(&m_DsDelayLock, &irql);
    m_DsDelayMonitorD3 = FALSE;
    m_DsDelayDeadline100Ns = 0ULL;
    (void)EpiPofxDelayCancel(&m_Dsi.Pofx, CountAsCancel != FALSE);
    const BOOLEAN cancelled = KeCancelTimer(&m_DsDelayTimer);
    KeReleaseSpinLock(&m_DsDelayLock, irql);
    if (!cancelled)
    {
        KeFlushQueuedDpcs();
    }
    (void)KeWaitForSingleObject(&m_DsDelayWorkIdle, Executive, KernelMode, FALSE, NULL);
}

VOID BASIC_DISPLAY_DRIVER::EpiDsDelayStop(VOID)
{
    PAGED_CODE();
    if (!m_DsDelayInitialized) { return; }
    KIRQL irql;
    KeAcquireSpinLock(&m_DsDelayLock, &irql);
    m_DsDelayMonitorD3 = FALSE;
    m_DsDelayDeadline100Ns = 0ULL;
    (void)EpiPofxDelaySetStopping(&m_Dsi.Pofx);
    (void)KeCancelTimer(&m_DsDelayTimer);
    KeReleaseSpinLock(&m_DsDelayLock, irql);
    KeFlushQueuedDpcs();
    (void)KeWaitForSingleObject(&m_DsDelayWorkIdle, Executive, KernelMode, FALSE, NULL);
    if (m_DsDelayWorkItem != NULL)
    {
        IoFreeWorkItem(m_DsDelayWorkItem);
        m_DsDelayWorkItem = NULL;
    }
    m_DsDelayInitialized = FALSE;
}

VOID BASIC_DISPLAY_DRIVER::EpiDsDelayExecuteCollapse(ULONG TokenGen)
{
    PAGED_CODE();
    if (TokenGen == 0u) { return; }

    KIRQL irql;
    KeAcquireSpinLock(&m_DsDelayLock, &irql);
    const BOOLEAN fire = (EpiPofxDelayTryBeginFire(&m_Dsi.Pofx, TokenGen, m_DsDelayMonitorD3 != FALSE) &&
                          m_Dsi.Pofx.RegisteredWithDxgk != 0u &&
                          m_Dsi.MdssSnap != NULL && m_Dsi.MdssSnap->Valid != 0u) ? TRUE : FALSE;
    KeReleaseSpinLock(&m_DsDelayLock, irql);
    if (!fire) { return; }

    m_Dsi.VsyncWasEnabled = (InterlockedCompareExchange(&m_Vsync.Enabled, 0, 0) != 0) ? TRUE : FALSE;
    if (m_Dsi.VsyncWasEnabled) { (void)EpiVsyncControl(&m_Vsync, FALSE); }
    else { EpiVsyncPowerDown(&m_Vsync); }
    const NTSTATUS pst = EpiDsiEnterDeepStandby(&m_Dsi, &m_DxgkInterface, m_DeviceInfo.PhysicalDeviceObject);

    KeAcquireSpinLock(&m_DsDelayLock, &irql);
    const BOOLEAN stillD3 = (m_Dsi.Pofx.DelayStopping == 0u &&
                             m_DsDelayMonitorD3 != FALSE &&
                             m_Dsi.Pofx.DelayGeneration == TokenGen) ? TRUE : FALSE;
    KeReleaseSpinLock(&m_DsDelayLock, irql);

    if (stillD3 && NT_SUCCESS(pst) &&
        m_DxgkInterface.DxgkCbSetPowerComponentIdle != NULL && EpiPofxChangeRef(&m_Dsi.Pofx, false))
    {
        if (m_DxgkInterface.DxgkCbSetPowerComponentLatency != NULL)
        {
            m_DxgkInterface.DxgkCbSetPowerComponentLatency(
                m_DxgkInterface.DeviceHandle, EPI_POFX_COMP_G0MD, 10000000ULL);
        }
        m_DxgkInterface.DxgkCbSetPowerComponentIdle(m_DxgkInterface.DeviceHandle, EPI_POFX_COMP_G0MD);
    }

    HANDLE hParams = NULL, hDiag = NULL;
    if (NT_SUCCESS(EpiOpenDiag(m_DeviceInfo.PhysicalDeviceObject, &hParams, &hDiag)))
    {
        EpiSetDword(hDiag, L"DeepStandbyDelaySec", m_Dsi.Pofx.DelaySec);
        EpiSetDword(hDiag, L"DeepStandbyDelayArmed", m_Dsi.Pofx.DelayArmed);
        EpiSetDword(hDiag, L"DeepStandbyDelayFired", m_Dsi.Pofx.DelayFired);
        EpiSetDword(hDiag, L"DeepStandbyDelayCancelled", m_Dsi.Pofx.DelayCancelled);
        ZwFlushKey(hDiag);
        ZwClose(hDiag);
        ZwClose(hParams);
    }
    EpiTrace(L"DsDelayFire gen%u st%X d3%u armed%u fired%u canc%u",
             TokenGen, (ULONG)pst, (ULONG)stillD3,
             m_Dsi.Pofx.DelayArmed, m_Dsi.Pofx.DelayFired, m_Dsi.Pofx.DelayCancelled);
}

//
// Non-Paged Code
//
#pragma code_seg(push)
#pragma code_seg()
D3DDDI_VIDEO_PRESENT_SOURCE_ID BASIC_DISPLAY_DRIVER::FindSourceForTarget(D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, BOOLEAN DefaultToZero)
{
    UNREFERENCED_PARAMETER(TargetId);
    BDD_ASSERT_CHK(TargetId < MAX_CHILDREN);

    for (UINT SourceId = 0; SourceId < MAX_VIEWS; ++SourceId)
    {
        if (m_CurrentModes[SourceId].FrameBuffer.Ptr != NULL)
        {
            return SourceId;
        }
    }

    return DefaultToZero ? 0 : D3DDDI_ID_UNINITIALIZED;
}

VOID BASIC_DISPLAY_DRIVER::DpcRoutine(VOID)
{
    m_DxgkInterface.DxgkCbNotifyDpc((HANDLE)m_DxgkInterface.DeviceHandle);
    EpiWddmDpc();   // W-3b-1 (section 9.21.97): wake the WDDM worker after an ISR-reported fence
}

NTSTATUS BASIC_DISPLAY_DRIVER::ControlInterrupt(DXGK_INTERRUPT_TYPE InterruptType, BOOLEAN EnableInterrupt)
{
    const BOOLEAN ok = (g_EpiWddmMode != 0)
        ? (InterruptType == DXGK_INTERRUPT_CRTC_VSYNC ||
           InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2)
        : (InterruptType == DXGK_INTERRUPT_DISPLAYONLY_VSYNC);
    if (!ok)
    {
        return STATUS_NOT_IMPLEMENTED;
    }
    return EpiVsyncControl(&m_Vsync, EnableInterrupt);
}

NTSTATUS BASIC_DISPLAY_DRIVER::GetScanLine(_Inout_ DXGKARG_GETSCANLINE* pGetScanLine)
{
    if (pGetScanLine->VidPnTargetId != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!EpiMdssGuardIsPowered(&g_EpiMdssGuard))
    {
        pGetScanLine->InVerticalBlank = TRUE;
        pGetScanLine->ScanLine = m_CurrentModes[0].DispInfo.Height;
        return STATUS_SUCCESS;
    }
    BOOLEAN inVBlank = FALSE;
    UINT line = 0;
    NTSTATUS st = EpiVsyncScanLine(&m_Vsync, &inVBlank, &line);
    pGetScanLine->InVerticalBlank = inVBlank;
    pGetScanLine->ScanLine = line;
    return st;
}

BOOLEAN BASIC_DISPLAY_DRIVER::InterruptRoutine(_In_  ULONG MessageNumber)
{
    // Epinephrine W-3b-0 (section 9.21.97): the GPU first (EpiGpuIsr checks GDSCR/HM before GX MMIO when armed), then the INTF1
    // frame interrupt in hardware VSync mode (WP2b-3e). Both are asked every time: whether IRQ 332 and the MDP
    // interrupt share a line is not known.
    // Anti-SError invariant (W-7b-2): NEVER touch MDSS/INTF1 MMIO when MdssPowered == 0!
    ULONG64 qpc = 0;
    const ULONGLONG t0 = KeQueryInterruptTimePrecise(&qpc);
    EPI_GPU_ISR_RESULT gpuResult = {};
    const BOOLEAN gpu = EpiGpuIsr(&gpuResult);
    const BOOLEAN vsync = EpiMdssGuardIsPowered(&g_EpiMdssGuard) ? EpiVsyncIsr(&m_Vsync) : FALSE;
    EpiWddmIsrRecord(MessageNumber, gpu, vsync, &gpuResult, t0);
    return (gpu || vsync) ? TRUE : FALSE;
}

VOID BASIC_DISPLAY_DRIVER::ResetDevice(VOID)
{
}

// Must be Non-Paged, as it sets up the display for a bugcheck
NTSTATUS BASIC_DISPLAY_DRIVER::SystemDisplayEnable(_In_  D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                                   _In_  PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS Flags,
                                                   _Out_ UINT* pWidth,
                                                   _Out_ UINT* pHeight,
                                                   _Out_ D3DDDIFORMAT* pColorFormat)
{
    UNREFERENCED_PARAMETER(Flags);

    m_SystemDisplaySourceId = D3DDDI_ID_UNINITIALIZED;

    BDD_ASSERT((TargetId < MAX_CHILDREN) || (TargetId == D3DDDI_ID_UNINITIALIZED));

    // Find the frame buffer for displaying the bugcheck, if it was successfully mapped
    if (TargetId == D3DDDI_ID_UNINITIALIZED)
    {
        for (UINT SourceIdx = 0; SourceIdx < MAX_VIEWS; ++SourceIdx)
        {
            if (m_CurrentModes[SourceIdx].FrameBuffer.Ptr != NULL)
            {
                m_SystemDisplaySourceId = SourceIdx;
                break;
            }
        }
    }
    else
    {
        m_SystemDisplaySourceId = FindSourceForTarget(TargetId, FALSE);
    }

    if (m_SystemDisplaySourceId == D3DDDI_ID_UNINITIALIZED)
    {
        {
            return STATUS_UNSUCCESSFUL;
        }
    }

    if ((m_CurrentModes[m_SystemDisplaySourceId].Rotation == D3DKMDT_VPPR_ROTATE90) ||
        (m_CurrentModes[m_SystemDisplaySourceId].Rotation == D3DKMDT_VPPR_ROTATE270))
    {
        *pHeight = m_CurrentModes[m_SystemDisplaySourceId].DispInfo.Width;
        *pWidth = m_CurrentModes[m_SystemDisplaySourceId].DispInfo.Height;
    }
    else
    {
        *pWidth = m_CurrentModes[m_SystemDisplaySourceId].DispInfo.Width;
        *pHeight = m_CurrentModes[m_SystemDisplaySourceId].DispInfo.Height;
    }

    *pColorFormat = m_CurrentModes[m_SystemDisplaySourceId].DispInfo.ColorFormat;


    return STATUS_SUCCESS;
}

// Must be Non-Paged, as it is called to display the bugcheck screen
VOID BASIC_DISPLAY_DRIVER::SystemDisplayWrite(_In_reads_bytes_(SourceHeight * SourceStride) VOID* pSource,
                                              _In_ UINT SourceWidth,
                                              _In_ UINT SourceHeight,
                                              _In_ UINT SourceStride,
                                              _In_ INT PositionX,
                                              _In_ INT PositionY)
{

    // Rect will be Offset by PositionX/Y in the src to reset it back to 0
    RECT Rect;
    Rect.left = PositionX;
    Rect.top = PositionY;
    Rect.right =  Rect.left + SourceWidth;
    Rect.bottom = Rect.top + SourceHeight;

    // Set up destination blt info
    BLT_INFO DstBltInfo;
    DstBltInfo.pBits = m_CurrentModes[m_SystemDisplaySourceId].FrameBuffer.Ptr;
    DstBltInfo.Pitch = m_CurrentModes[m_SystemDisplaySourceId].DispInfo.Pitch;
    DstBltInfo.BitsPerPel = BPPFromPixelFormat(m_CurrentModes[m_SystemDisplaySourceId].DispInfo.ColorFormat);
    DstBltInfo.Offset.x = 0;
    DstBltInfo.Offset.y = 0;
    DstBltInfo.Rotation = m_CurrentModes[m_SystemDisplaySourceId].Rotation;
    DstBltInfo.Width = m_CurrentModes[m_SystemDisplaySourceId].DispInfo.Width;
    DstBltInfo.Height = m_CurrentModes[m_SystemDisplaySourceId].DispInfo.Height;

    // Set up source blt info
    BLT_INFO SrcBltInfo;
    SrcBltInfo.pBits = pSource;
    SrcBltInfo.Pitch = SourceStride;
    SrcBltInfo.BitsPerPel = 32;

    SrcBltInfo.Offset.x = -PositionX;
    SrcBltInfo.Offset.y = -PositionY;
    SrcBltInfo.Rotation = D3DKMDT_VPPR_IDENTITY;
    SrcBltInfo.Width = SourceWidth;
    SrcBltInfo.Height = SourceHeight;

    BltBits(&DstBltInfo,
            &SrcBltInfo,
            1, // NumRects
            &Rect);
}

#pragma code_seg(pop) // End Non-Paged Code

