// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - DSI0 DCS brightness (WP2b-5). New file, not derived from KMDOD.
// Register layout and the MSM in-memory command format follow the mainline Linux msm DSI 6G host
// (drivers/gpu/drm/msm/dsi: dsi.xml offsets + DSI_6G_REG_SHIFT 4, dsi_cmd_dma_add, msm_dsi_host_cmd_xfer_commit).

#include "BDD.hxx"
#include "epi_hw.hxx"
#include "epi_dsi.hxx"
#include "epi_dsi_regs.hxx"
#include "epi_dsi_boost.hxx"
#include "epi_panel_profile.hxx"

#pragma code_seg("PAGE")

// Tear check: SYNC_CONFIG_VSYNC only.
#define EPI_INTF1_TE_CFG_OFF    (EPI_INTF1_REG_OFF + INTF_TE_CONFIG)
#define EPI_INTF1_TE_CFG_SIZE   4

static ULONG Rd(volatile ULONG* b, ULONG off) { return READ_REGISTER_ULONG(b + off / 4); }
static VOID Wr(volatile ULONG* b, ULONG off, ULONG v) { WRITE_REGISTER_ULONG(b + off / 4, v); }

// Busy-wait until (reg & mask) == want. Returns elapsed microseconds, or MAXULONG on timeout.
static ULONG WaitBits(volatile ULONG* b, ULONG off, ULONG mask, ULONG want, ULONG timeoutUs)
{
    for (ULONG us = 0; us <= timeoutUs; us += 10)
    {
        if ((Rd(b, off) & mask) == want) { return us; }
        KeStallExecutionProcessor(10);
    }
    return MAXULONG;
}

ULONG EpiDsiPercentToLevel(UCHAR Percent)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    const ULONG minLevel = (panel->BacklightMaxLevel != 0u) ? panel->BacklightMinLevel : EPI_BL_MIN_LEVEL;
    const ULONG maxLevel = (panel->BacklightMaxLevel != 0u) ? panel->BacklightMaxLevel : EPI_BL_MAX_LEVEL;
    if (Percent > 100) { Percent = 100; }
    return minLevel + ((ULONG)Percent * (maxLevel - minLevel) + 50) / 100;
}

NTSTATUS EpiDsiStart(_Out_ EPI_DSI* pDsi, _In_ const EPI_HW_RESOURCES* pRes)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    RtlZeroMemory(pDsi, sizeof(*pDsi));
    ExInitializeFastMutex(&pDsi->Lock);
    pDsi->Level = (panel->BacklightDefaultLevel != 0u) ? panel->BacklightDefaultLevel : EPI_BL_DEFAULT;
    pDsi->Percent = 50;
    pDsi->FodHbm.Init(pDsi->Level);
    if (!panel->SupportsDcs) { return STATUS_NOT_SUPPORTED; }
    if (!pRes->MdpFound || pRes->MdpLength < EPI_DSI0_OFF + EPI_DSI0_SIZE) { return STATUS_DEVICE_CONFIGURATION_ERROR; }

    PHYSICAL_ADDRESS pa;
    pa.QuadPart = pRes->MdpBase.QuadPart + EPI_DSI0_OFF;
    pDsi->Regs = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, EPI_DSI0_SIZE, PAGE_READWRITE | PAGE_NOCACHE));
    if (pDsi->Regs == NULL) { return STATUS_INSUFFICIENT_RESOURCES; }

    PHYSICAL_ADDRESS lo; lo.QuadPart = 0;
    PHYSICAL_ADDRESS hi; hi.QuadPart = 0xFFFFFFFFULL;
    PHYSICAL_ADDRESS bd; bd.QuadPart = 0;
    pDsi->Buf = static_cast<UCHAR*>(MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lo, hi, bd, MmNonCached));
    if (pDsi->Buf == NULL)
    {
        MmUnmapIoSpace((PVOID)pDsi->Regs, EPI_DSI0_SIZE);
        pDsi->Regs = NULL;
        return STATUS_NO_MEMORY;
    }
    pDsi->BufPa = (ULONG)MmGetPhysicalAddress(pDsi->Buf).QuadPart;

    // Only drive the controller in the state UEFI left it in (and used itself).
    const ULONG ctrl = Rd(pDsi->Regs, DSI_CTRL);
    const ULONG trig = Rd(pDsi->Regs, DSI_TRIG_CTRL);
    if ((ctrl & (DSI_CTRL_ENABLE | DSI_CTRL_CMD_MODE_EN)) != (DSI_CTRL_ENABLE | DSI_CTRL_CMD_MODE_EN) ||
        (trig & DSI_TRIG_DMA_MASK) != DSI_TRIGGER_SW)
    {
        return STATUS_DEVICE_NOT_READY;   // mapped but not Ready; EpiDsiStop releases
    }
    pDsi->Ready = TRUE;
    return STATUS_SUCCESS;
}

static VOID EpiDsiDelayMs(ULONG Ms)
{
    PAGED_CODE();
    LARGE_INTEGER interval;
    interval.QuadPart = -10000LL * (LONGLONG)Ms;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

// Commits Len bytes already prepared in pDsi->Buf over DSI0 CMD DMA. Caller holds pDsi->Lock.
static NTSTATUS EpiDsiCommitDmaLocked(_Inout_ EPI_DSI* pDsi, ULONG Len)
{
    PAGED_CODE();
    volatile ULONG* const r = pDsi->Regs;
    if (!pDsi->Ready || r == NULL || pDsi->Buf == NULL) { return STATUS_DEVICE_NOT_READY; }
    if ((Rd(r, DSI_CTRL) & (DSI_CTRL_ENABLE | DSI_CTRL_CMD_MODE_EN)) != (DSI_CTRL_ENABLE | DSI_CTRL_CMD_MODE_EN))
    {
        return STATUS_DEVICE_NOT_READY;
    }
    if ((Rd(r, DSI_STATUS0) & DSI_STATUS0_DMA_BUSY) != 0) { return STATUS_DEVICE_BUSY; }

    KeMemoryBarrier();
    // Clear a stale DMA_DONE (keep the mask bits), let the MDP frame transfer finish, then trigger.
    Wr(r, DSI_INTR_CTRL, (Rd(r, DSI_INTR_CTRL) & DSI_IRQ_MASK_BITS) | DSI_IRQ_CMD_DMA_DONE);
    pDsi->LastIdleUs = WaitBits(r, DSI_STATUS0, DSI_STATUS0_MDP_BUSY, 0, 40000);
    Wr(r, DSI_DMA_BASE, pDsi->BufPa);
    Wr(r, DSI_DMA_LEN, Len);
    KeMemoryBarrier();
    Wr(r, DSI_TRIG_DMA, 1);
    KeMemoryBarrier();
    pDsi->LastDoneUs = WaitBits(r, DSI_INTR_CTRL, DSI_IRQ_CMD_DMA_DONE, DSI_IRQ_CMD_DMA_DONE, 50000);
    if (pDsi->LastDoneUs != MAXULONG)
    {
        Wr(r, DSI_INTR_CTRL, (Rd(r, DSI_INTR_CTRL) & DSI_IRQ_MASK_BITS) | DSI_IRQ_CMD_DMA_DONE);
        return STATUS_SUCCESS;
    }
    pDsi->Ready = FALSE;
    pDsi->DmaTimedOut = TRUE;
    return STATUS_IO_TIMEOUT;
}

#include "epi_dsi_refresh.inc"

static VOID EpiDsiStallUs(ULONG Us)
{
    PAGED_CODE();
    KeStallExecutionProcessor(Us);
}

static ULONGLONG EpiDsiNowUs(VOID)
{
    PAGED_CODE();
    ULONGLONG qpc = 0;
    return KeQueryInterruptTimePrecise(&qpc) / 10;
}

static ULONGLONG EpiDsiNowMs(VOID)
{
    PAGED_CODE();
    return KeQueryInterruptTime() / 10000ULL;
}

// Milestone C0: lazy-started background watchdog thread so a crashed FOD overlay
// auto-restores after 10 s even if no escape or brightness event occurs.
static EPI_DSI* g_FodWatchDsi = NULL;
static KEVENT   g_FodWatchStop;
static KEVENT   g_FodWatchWake;
static PKTHREAD g_FodWatchThread = NULL;

_Function_class_(KSTART_ROUTINE)
static VOID NTAPI EpiDsiFodWatchThread(_In_ PVOID Context)
{
    PAGED_CODE();
    EPI_DSI* pDsi = static_cast<EPI_DSI*>(Context);
    PVOID objs[2] = { &g_FodWatchStop, &g_FodWatchWake };
    for (;;)
    {
        LARGE_INTEGER timeout;
        PLARGE_INTEGER pTimeout = NULL;
        if ((*static_cast<volatile const unsigned int*>(&pDsi->FodHbm.HbmActive)) != 0u)
        {
            timeout.QuadPart = -10000000LL; // 1 s poll while FOD HBM is armed
            pTimeout = &timeout;
        }
        const NTSTATUS w = KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE, pTimeout, NULL);
        if (w == STATUS_WAIT_0)
        {
            break;
        }
        (void)EpiDsiCheckFodHbmWatchdog(pDsi);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID EpiDsiEnsureFodWatchThreadLocked(_In_ EPI_DSI* pDsi)
{
    PAGED_CODE();
    if (g_FodWatchThread != NULL)
    {
        if (g_FodWatchDsi == pDsi)
        {
            KeSetEvent(&g_FodWatchWake, 0, FALSE);
        }
        return;
    }
    KeInitializeEvent(&g_FodWatchStop, NotificationEvent, FALSE);
    KeInitializeEvent(&g_FodWatchWake, SynchronizationEvent, FALSE);
    g_FodWatchDsi = pDsi;
    HANDLE hThread = NULL;
    const NTSTATUS st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, EpiDsiFodWatchThread, pDsi);
    if (!NT_SUCCESS(st))
    {
        g_FodWatchDsi = NULL;
        return;
    }
    PVOID obj = NULL;
    if (NT_SUCCESS(ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &obj, NULL)))
    {
        g_FodWatchThread = static_cast<PKTHREAD>(obj);
        KeSetEvent(&g_FodWatchWake, 0, FALSE);
    }
    else
    {
        KeSetEvent(&g_FodWatchStop, 0, FALSE);
        g_FodWatchDsi = NULL;
    }
    ZwClose(hThread);
}

static VOID EpiDsiStopFodWatchThread(_In_ const EPI_DSI* pDsi)
{
    PAGED_CODE();
    if (g_FodWatchThread != NULL && g_FodWatchDsi == pDsi)
    {
        KeSetEvent(&g_FodWatchStop, 0, FALSE);
        KeWaitForSingleObject(g_FodWatchThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_FodWatchThread);
        g_FodWatchThread = NULL;
        g_FodWatchDsi = NULL;
    }
}

#include "epi_dsi_boost.inc"

// MDP core clock. DISP_CC was not read by earlier versions: Device Parameters\EpiDispCcRead is 1 on disk while the first
// read runs and 2 after it, so an access that takes the machine down is not repeated at the next boot.
static VOID EpiDsiReadMdpClock(_Inout_ EPI_DSI* pDsi, _In_ HANDLE hParams, _In_ HANDLE hDiag)
{
    PAGED_CODE();
    pDsi->MdpKhz = 0;
    const ULONG seen = EpiQueryDword(hParams, L"EpiDispCcRead", 0);
    if (seen == 1) { return; }
    if (seen != 2 && (!NT_SUCCESS(EpiSetDword(hParams, L"EpiDispCcRead", 1)) || !NT_SUCCESS(ZwFlushKey(hParams))))
    {
        EpiSetDword(hParams, L"EpiDispCcRead", 0);
        return;
    }
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = EPI_DISPCC_PA;
    PVOID map = MmMapIoSpaceEx(pa, EPI_DISPCC_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (map != NULL)
    {
        volatile ULONG* const r = static_cast<volatile ULONG*>(map);
        const ULONG cfg = Rd(r, DISPCC_MDP_CFG);
        const ULONG mode = Rd(r, DISPCC_PLL0_MODE), l = Rd(r, DISPCC_PLL0_L), alpha = Rd(r, DISPCC_PLL0_ALPHA);
        MmUnmapIoSpace(map, EPI_DISPCC_SIZE);
        pDsi->MdpKhz = EpiMdpClockKhz(mode, l, alpha, cfg);
        EpiSetDword(hDiag, L"DispCcMdpCfg", cfg);
        EpiSetDword(hDiag, L"DispCcPll0Mode", mode);
        EpiSetDword(hDiag, L"DispCcPll0L", l);
        EpiSetDword(hDiag, L"DispCcPll0Alpha", alpha);
    }
    if (seen != 2)
    {
        EpiSetDword(hParams, L"EpiDispCcRead", map != NULL ? 2 : 0);
        ZwFlushKey(hParams);
    }
}

VOID EpiDsiAuditLink(_Inout_ EPI_DSI* pDsi, _In_ const EPI_HW_RESOURCES* pRes, _In_ HANDLE hParams, _In_ HANDLE hDiag)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    if (!panel->SupportsDcs || !pDsi->Ready || pRes->MdpLength < EPI_DSI0_PHY_OFF + EPI_DSI0_PHY_SIZE) { return; }
    EpiDsiReadMdpClock(pDsi, hParams, hDiag);
    ULONG status = EPI_BOOST_NOT_REQUESTED;
    const BOOLEAN boost = panel->SupportsDsiBoost ? EpiDsiBoostTakeRequest(hParams, &status) : FALSE;
    const ULONG access = (boost ? PAGE_READWRITE : PAGE_READONLY) | PAGE_NOCACHE;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = pRes->MdpBase.QuadPart + EPI_DSI0_PHY_OFF;
    PVOID phy = MmMapIoSpaceEx(pa, EPI_DSI0_PHY_SIZE, access);
    pa.QuadPart = pRes->MdpBase.QuadPart + EPI_INTF1_REG_OFF;
    PVOID intf = MmMapIoSpaceEx(pa, EPI_INTF1_REG_SIZE, access);
    if (phy == NULL || intf == NULL)
    {
        if (boost) { status = EPI_BOOST_R_MAP; }
    }
    else
    {
        EPI_DSI_IO io;
        io.Phy = static_cast<volatile ULONG*>(phy);
        io.Pll = io.Phy + EPI_DSI0_PLL_REL / 4;
        io.Intf = static_cast<volatile ULONG*>(intf);
        ExAcquireFastMutex(&pDsi->Lock);
        EpiDsiReadLink(pDsi, io.Phy, io.Pll);
        if (boost)
        {
            EpiDsiBoostLocked(pDsi, &io);
            status = pDsi->BoostStatus;
            EpiDsiReadLink(pDsi, io.Phy, io.Pll);
        }
        // Measured, not calculated: a link that is slower than its clocks say does not get the higher rates.
        EpiDsiWatchFrames(pDsi, &io, 4, 100, &pDsi->PeriodUs, &pDsi->MeasuredUs);
        pDsi->PllOutDiv = Rd(io.Pll, DSI_PLL_OUTDIV);
        UCHAR timing[DSI_PHY_TIMINGS];
        for (ULONG i = 0; i < DSI_PHY_TIMINGS; ++i) { timing[i] = (UCHAR)Rd(io.Phy, DSI_PHY_TIMING0 + 4 * i); }
        ExReleaseFastMutex(&pDsi->Lock);
        EpiSetValue(hDiag, L"DsiPhyTiming", REG_BINARY, timing, sizeof(timing));
        if (pDsi->TransferUs != 0)
        {
            const ULONG mdpUs = EpiMdpFrameUs(pDsi->Lines, pDsi->MdpKhz);
            pDsi->LinkMask = EpiRefreshLinkMask(max(pDsi->TransferUs, max(pDsi->MeasuredUs, mdpUs)));
        }
    }
    if (intf != NULL) { MmUnmapIoSpace(intf, EPI_INTF1_REG_SIZE); }
    if (phy != NULL) { MmUnmapIoSpace(phy, EPI_DSI0_PHY_SIZE); }
    pDsi->BoostStatus = status;
    if (boost) { EpiDsiBoostEnd(hParams, status); }
}

VOID EpiDsiStartRefresh(_Inout_ EPI_DSI* pDsi, _In_ const EPI_HW_RESOURCES* pRes, ULONG Mode)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    pDsi->ActiveRefreshHz = (panel->DefaultRefreshHz != 0u) ? panel->DefaultRefreshHz : EPI_REFRESH_DEFAULT_HZ;
    pDsi->PanelRefreshHz = pDsi->ActiveRefreshHz;
    if (!panel->SupportsDcs || !panel->SupportsDynamicRefresh || Mode == 0 || !pDsi->Ready ||
        pRes->MdpLength < EPI_INTF1_REG_OFF + EPI_INTF1_REG_SIZE)
    {
        return;
    }
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = pRes->MdpBase.QuadPart + EPI_INTF1_TE_CFG_OFF;
    pDsi->Tear = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, EPI_INTF1_TE_CFG_SIZE, PAGE_READWRITE | PAGE_NOCACHE));
    if (pDsi->Tear != NULL) { pDsi->TeConfig = Rd(pDsi->Tear, 0); }
    const ULONG rawMask = (Mode == 2) ? EPI_REFRESH_ALL : (pDsi->LinkMask | EPI_REFRESH_60);
    pDsi->RefreshMask = (rawMask & panel->RefreshMask) | EPI_REFRESH_60;
    pDsi->RefreshMode = Mode;
}

static NTSTATUS EpiDsiSendBrightnessLocked(_Inout_ EPI_DSI* pDsi, ULONG Level);

VOID EpiDsiStop(_Inout_ EPI_DSI* pDsi)
{
    PAGED_CODE();
    EpiDsiStopFodWatchThread(pDsi);
    if (pDsi->Regs == NULL && pDsi->Buf == NULL) { return; }
    ExAcquireFastMutex(&pDsi->Lock);
    {
        unsigned int restoreLevel = 0;
        if (pDsi->FodHbm.ForceOffOnD3(&restoreLevel))
        {
            pDsi->Level = restoreLevel;
            if (pDsi->Ready && !pDsi->PanelOff && NT_SUCCESS(EpiDsiUserPageLocked(pDsi)))
            {
                (void)EpiDsiSendBrightnessLocked(pDsi, restoreLevel);
            }
        }
    }
    EpiDsiStopRefreshLocked(pDsi);
    pDsi->RefreshMode = 0;
    pDsi->RefreshMask = 0;
    pDsi->Ready = FALSE;
    pDsi->Enabled = FALSE;
    if (pDsi->Tear != NULL) { MmUnmapIoSpace((PVOID)pDsi->Tear, EPI_INTF1_TE_CFG_SIZE); }
    pDsi->Tear = NULL;
    // After a DMA timeout the engine may still own the page: leak it rather than free memory under DMA.
    if (pDsi->Buf != NULL && !pDsi->DmaTimedOut)
    {
        MmFreeContiguousMemorySpecifyCache(pDsi->Buf, PAGE_SIZE, MmNonCached);
    }
    pDsi->Buf = NULL;
    if (pDsi->Regs != NULL) { MmUnmapIoSpace((PVOID)pDsi->Regs, EPI_DSI0_SIZE); }
    pDsi->Regs = NULL;
    ExReleaseFastMutex(&pDsi->Lock);
}

// DCS short write, 0 parameters (DT=0x05, VC0, flags=0x80 last short packet). Caller holds pDsi->Lock.
static NTSTATUS EpiDsiSendDcsShortLocked(_Inout_ EPI_DSI* pDsi, UCHAR Cmd)
{
    PAGED_CODE();
    if (!pDsi->Ready || pDsi->Regs == NULL || pDsi->Buf == NULL) { return STATUS_DEVICE_NOT_READY; }
    UCHAR* b = pDsi->Buf;
    b[0] = Cmd;
    b[1] = 0x00;
    b[2] = 0x05;
    b[3] = 0x80;
    return EpiDsiCommitDmaLocked(pDsi, 4);
}

// DCS long write (0x39, VC0), payload {0x51, level[11:8], level[7:0]}. Caller holds pDsi->Lock.
static NTSTATUS EpiDsiSendBrightnessLocked(_Inout_ EPI_DSI* pDsi, ULONG Level)
{
    PAGED_CODE();
    if (!pDsi->Ready || pDsi->Regs == NULL || pDsi->Buf == NULL) { return STATUS_DEVICE_NOT_READY; }
    UCHAR* b = pDsi->Buf;
    b[0] = 3; b[1] = 0; b[2] = 0x39; b[3] = 0xC0;
    b[4] = 0x51; b[5] = (UCHAR)(Level >> 8); b[6] = (UCHAR)(Level & 0xFF); b[7] = 0xFF;
    const NTSTATUS st = EpiDsiCommitDmaLocked(pDsi, 8);
    if (NT_SUCCESS(st))
    {
        pDsi->Level = Level;
        pDsi->Sends++;
    }
    return st;
}

NTSTATUS EpiDsiSendBrightness(_Inout_ EPI_DSI* pDsi, ULONG Level)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    if (!panel->SupportsDcs || !panel->SupportsBrightness) { return STATUS_NOT_SUPPORTED; }
    const ULONG maxLevel = (panel->BacklightMaxLevel != 0u) ? panel->BacklightMaxLevel : EPI_BL_MAX_LEVEL;
    if (Level > maxLevel) { Level = maxLevel; }
    NTSTATUS st;
    ExAcquireFastMutex(&pDsi->Lock);
    {
        // Expire any stale FOD HBM before evaluating user brightness update.
        unsigned int expiredRestore = 0;
        (void)pDsi->FodHbm.CheckWatchdog(EpiDsiNowMs(), &expiredRestore);
    }
    bool applyNow = true;
    unsigned int levelToSend = Level;
    pDsi->FodHbm.UpdateUserBrightness(Level, &applyNow, &levelToSend);
    if (!applyNow)
    {
        // FOD Global HBM is active: preserve user slider level without overriding 0x0FFE on panel.
        st = STATUS_SUCCESS;
        goto out;
    }
    pDsi->Level = levelToSend;
    if (pDsi->PanelOff)
    {
        // Panel is sleeping; level is cached and replayed on D0 wake before DISPLAY_ON.
        st = STATUS_SUCCESS;
        goto out;
    }
    st = EpiDsiUserPageLocked(pDsi);
    if (!NT_SUCCESS(st)) { goto out; }
    st = EpiDsiSendBrightnessLocked(pDsi, levelToSend);

out:
    if (!NT_SUCCESS(st)) { pDsi->Fails++; }
    pDsi->LastStatus = st;
    ExReleaseFastMutex(&pDsi->Lock);
    return st;
}

NTSTATUS EpiDsiSetFodHbm(_Inout_ EPI_DSI* pDsi, BOOLEAN Enable)
{
    PAGED_CODE();
    if (pDsi == NULL) { return STATUS_INVALID_PARAMETER; }
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    if (!panel->SupportsDcs || !panel->SupportsBrightness) { return STATUS_NOT_SUPPORTED; }
    NTSTATUS st = STATUS_SUCCESS;
    ExAcquireFastMutex(&pDsi->Lock);
    if (!pDsi->Ready || pDsi->Regs == NULL || pDsi->Buf == NULL || pDsi->PanelOff)
    {
        st = STATUS_DEVICE_NOT_READY;
        goto out;
    }
    if (Enable)
    {
        const BOOLEAN wasActive = (pDsi->FodHbm.HbmActive != 0u) ? TRUE : FALSE;
        unsigned int targetLevel = EPI_FOD_HBM_LEVEL;
        pDsi->FodHbm.Enable(EpiDsiNowMs(), &targetLevel);
        st = EpiDsiUserPageLocked(pDsi);
        if (NT_SUCCESS(st))
        {
            st = EpiDsiSendBrightnessLocked(pDsi, targetLevel);
        }
        if (!NT_SUCCESS(st) && !wasActive)
        {
            unsigned int revertLevel = 0;
            (void)pDsi->FodHbm.Disable(&revertLevel);
        }
        else if (NT_SUCCESS(st))
        {
            EpiDsiEnsureFodWatchThreadLocked(pDsi);
        }
    }
    else
    {
        unsigned int restoreLevel = pDsi->Level;
        if (pDsi->FodHbm.Disable(&restoreLevel))
        {
            pDsi->Level = restoreLevel;
            st = EpiDsiUserPageLocked(pDsi);
            if (NT_SUCCESS(st))
            {
                st = EpiDsiSendBrightnessLocked(pDsi, restoreLevel);
            }
        }
    }

out:
    if (!NT_SUCCESS(st)) { pDsi->Fails++; }
    pDsi->LastStatus = st;
    ExReleaseFastMutex(&pDsi->Lock);
    return st;
}

NTSTATUS EpiDsiCheckFodHbmWatchdog(_Inout_ EPI_DSI* pDsi)
{
    PAGED_CODE();
    if (pDsi == NULL || (*static_cast<volatile const unsigned int*>(&pDsi->FodHbm.HbmActive)) == 0u)
    {
        return STATUS_SUCCESS;
    }
    NTSTATUS st = STATUS_SUCCESS;
    ExAcquireFastMutex(&pDsi->Lock);
    unsigned int restoreLevel = 0;
    if (pDsi->FodHbm.CheckWatchdog(EpiDsiNowMs(), &restoreLevel))
    {
        pDsi->Level = restoreLevel;
        if (pDsi->Ready && !pDsi->PanelOff && pDsi->Regs != NULL && pDsi->Buf != NULL)
        {
            st = EpiDsiUserPageLocked(pDsi);
            if (NT_SUCCESS(st))
            {
                st = EpiDsiSendBrightnessLocked(pDsi, restoreLevel);
            }
            if (!NT_SUCCESS(st)) { pDsi->Fails++; }
            pDsi->LastStatus = st;
        }
    }
    ExReleaseFastMutex(&pDsi->Lock);
    return st;
}

ULONG EpiDsiReadCtrl(_In_ const EPI_DSI* pDsi)
{
    PAGED_CODE();
    if (pDsi == NULL || pDsi->Regs == NULL) { return 0; }
    return Rd(pDsi->Regs, DSI_CTRL);
}

NTSTATUS EpiDsiSetPanelPower(_Inout_ EPI_DSI* pDsi, BOOLEAN On)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    NTSTATUS st = STATUS_SUCCESS;
    ExAcquireFastMutex(&pDsi->Lock);
    if (pDsi->Regs != NULL && On)
    {
        pDsi->LastCtrlOnWake = Rd(pDsi->Regs, DSI_CTRL);
    }
    if (!pDsi->PanelPowerEnabled || !panel->SupportsDcs || !panel->SupportsPanelPower)
    {
        goto out;
    }
    if (!pDsi->Ready || pDsi->Regs == NULL || pDsi->Buf == NULL)
    {
        st = STATUS_DEVICE_NOT_READY;
        goto out;
    }
    if (!On)
    {
        // Milestone C0: force FOD Global HBM off before D3 so pDsi->Level holds the true user brightness on D0 wake.
        unsigned int restoreLevel = 0;
        if (pDsi->FodHbm.ForceOffOnD3(&restoreLevel))
        {
            pDsi->Level = restoreLevel;
        }
        if (pDsi->PanelOff) { goto out; }
        st = EpiDsiUserPageLocked(pDsi);
        if (!NT_SUCCESS(st)) { goto out; }
        // RM692E5 DSITermSequence: DCS 0x28 DISPLAY_OFF -> 20 ms -> DCS 0x10 SLEEP_IN -> 120 ms.
        st = EpiDsiSendDcsShortLocked(pDsi, 0x28);
        if (!NT_SUCCESS(st)) { goto out; }
        EpiDsiDelayMs(20);
        st = EpiDsiSendDcsShortLocked(pDsi, 0x10);
        if (!NT_SUCCESS(st)) { goto out; }
        EpiDsiDelayMs(120);
        pDsi->PanelOff = TRUE;
        pDsi->PowerOffs++;
    }
    else
    {
        if (!pDsi->PanelOff) { goto out; }
        // RM692E5 wake: DCS 0x11 SLEEP_OUT -> 60 ms (PCFG 0x32=50ms + margin) -> refresh rate (if not 60 Hz)
        // -> restore brightness -> DCS 0x29 DISPLAY_ON.
        st = EpiDsiUserPageLocked(pDsi);
        if (!NT_SUCCESS(st)) { goto out; }
        st = EpiDsiSendDcsShortLocked(pDsi, 0x11);
        if (!NT_SUCCESS(st)) { goto out; }
        EpiDsiDelayMs(60);
        EpiDsiWakeRefreshLocked(pDsi);
        if (NT_SUCCESS(EpiDsiUserPageLocked(pDsi))) { (void)EpiDsiSendBrightnessLocked(pDsi, pDsi->Level); }
        st = EpiDsiSendDcsShortLocked(pDsi, 0x29);
        if (!NT_SUCCESS(st)) { goto out; }
        EpiDsiDelayMs(20);
        pDsi->PanelOff = FALSE;
        pDsi->PowerOns++;
    }

out:
    if (!NT_SUCCESS(st)) { pDsi->PowerFails++; }
    pDsi->LastStatus = st;
    ExReleaseFastMutex(&pDsi->Lock);
    return st;
}

// ---- Brightness interface (monitor.sys -> dxgkrnl -> DxgkDdiQueryInterface) ----
static VOID EpiBlRef(PVOID) {}
static VOID EpiBlDeref(PVOID) {}

static NTSTATUS EpiBlGetPossible(PVOID Context, ULONG BufferSize, PUCHAR LevelCount, PUCHAR BrightnessLevels)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);
    // 0..100 in steps of 1, or of 5 when the buffer is small.
    const ULONG step = (BufferSize >= 101) ? 1 : (BufferSize >= 21 ? 5 : 0);
    if (step == 0) { return STATUS_BUFFER_TOO_SMALL; }
    UCHAR n = 0;
    for (ULONG v = 0; v <= 100; v += step) { BrightnessLevels[n++] = (UCHAR)v; }
    *LevelCount = n;
    return STATUS_SUCCESS;
}

static NTSTATUS EpiBlSet(PVOID Context, UCHAR Brightness)
{
    PAGED_CODE();
    return static_cast<BASIC_DISPLAY_DRIVER*>(Context)->EpiBrightnessSet(Brightness);
}

static NTSTATUS EpiBlGet(PVOID Context, PUCHAR Brightness)
{
    PAGED_CODE();
    *Brightness = static_cast<BASIC_DISPLAY_DRIVER*>(Context)->EpiBrightnessGet();
    return STATUS_SUCCESS;
}

static NTSTATUS EpiBlGetCaps(PVOID Context, DXGK_BRIGHTNESS_CAPS* Caps)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);
    Caps->Value = 0;        // no smooth brightness, no adaptive brightness, no nits
    return STATUS_SUCCESS;
}

static NTSTATUS EpiBlSetState(PVOID Context, DXGK_BRIGHTNESS_STATE* State)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(State);
    return STATUS_SUCCESS;
}

static NTSTATUS EpiBlSetOptimization(PVOID Context, DXGK_BACKLIGHT_OPTIMIZATION_LEVEL Level)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Level);
    return STATUS_SUCCESS;  // no content-adaptive backlight reduction
}

static NTSTATUS EpiBlGetReduction(PVOID Context, DXGK_BACKLIGHT_INFO* Info)
{
    PAGED_CODE();
    const USHORT v = (USHORT)((ULONG)static_cast<BASIC_DISPLAY_DRIVER*>(Context)->EpiBrightnessGet() * 0xFFFF / 100);
    Info->BacklightUsersetting = v;
    Info->BacklightEffective = v;
    for (ULONG i = 0; i < 256; i++)
    {
        const WORD g = (WORD)(i * 0x101);
        Info->GammaRamp.Red[i] = g;
        Info->GammaRamp.Green[i] = g;
        Info->GammaRamp.Blue[i] = g;
    }
    return STATUS_SUCCESS;
}

NTSTATUS EpiBrightnessQueryInterface(_In_ PVOID Context, _Inout_ PQUERY_INTERFACE pQi)
{
    PAGED_CODE();
    if (pQi->InterfaceType == NULL || pQi->Interface == NULL) { return STATUS_NOT_SUPPORTED; }
    if ((RtlCompareMemory(pQi->InterfaceType, &GUID_DEVINTERFACE_BRIGHTNESS_2, sizeof(GUID)) == sizeof(GUID)) &&
        pQi->Version == DXGK_BRIGHTNESS_INTERFACE_VERSION_2 && pQi->Size >= sizeof(DXGK_BRIGHTNESS_INTERFACE_2))
    {
        DXGK_BRIGHTNESS_INTERFACE_2* p = reinterpret_cast<DXGK_BRIGHTNESS_INTERFACE_2*>(pQi->Interface);
        p->Size = sizeof(*p);
        p->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
        p->Context = Context;
        p->InterfaceReference = EpiBlRef;
        p->InterfaceDereference = EpiBlDeref;
        p->GetPossibleBrightness = EpiBlGetPossible;
        p->SetBrightness = EpiBlSet;
        p->GetBrightness = EpiBlGet;
        p->GetBrightnessCaps = EpiBlGetCaps;
        p->SetBrightnessState = EpiBlSetState;
        p->SetBacklightOptimization = EpiBlSetOptimization;
        p->GetBacklightReduction = EpiBlGetReduction;
        return STATUS_SUCCESS;
    }
    if ((RtlCompareMemory(pQi->InterfaceType, &GUID_DEVINTERFACE_BRIGHTNESS, sizeof(GUID)) == sizeof(GUID)) &&
        pQi->Version == DXGK_BRIGHTNESS_INTERFACE_VERSION_1 && pQi->Size >= sizeof(DXGK_BRIGHTNESS_INTERFACE))
    {
        DXGK_BRIGHTNESS_INTERFACE* p = reinterpret_cast<DXGK_BRIGHTNESS_INTERFACE*>(pQi->Interface);
        p->Size = sizeof(*p);
        p->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
        p->Context = Context;
        p->InterfaceReference = EpiBlRef;
        p->InterfaceDereference = EpiBlDeref;
        p->GetPossibleBrightness = EpiBlGetPossible;
        p->SetBrightness = EpiBlSet;
        p->GetBrightness = EpiBlGet;
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_SUPPORTED;
}
