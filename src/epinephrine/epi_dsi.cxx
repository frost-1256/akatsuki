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

// Registry flushes under this lock require PASSIVE_LEVEL and special kernel APCs.
static inline void EpiDsiLock(EPI_DSI* pDsi)
{
    PAGED_CODE();
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL && !KeAreAllApcsDisabled());
    (void)KeWaitForSingleObject(&pDsi->Lock, Executive, KernelMode, FALSE, NULL);
}

static inline void EpiDsiUnlock(EPI_DSI* pDsi)
{
    PAGED_CODE();
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    (void)KeReleaseMutex(&pDsi->Lock, FALSE);
}

// Tear check: SYNC_CONFIG_VSYNC only.
#define EPI_INTF1_TE_CFG_OFF    (EPI_INTF1_REG_OFF + INTF_TE_CONFIG)
#define EPI_INTF1_TE_CFG_SIZE   4
#define EPI_MDSS_SNAP_TAG       'pSnE'

static ULONG Rd(volatile ULONG* b, ULONG off) { return READ_REGISTER_ULONG(b + off / 4); }
static VOID Wr(volatile ULONG* b, ULONG off, ULONG v) { WRITE_REGISTER_ULONG(b + off / 4, v); }

// Resident non-paged DIRQL ISR synchronization barrier (used by T6/T7 power collapse).
#pragma code_seg(push)
#pragma code_seg()
static BOOLEAN EpiDsiSyncIsrBarrier(_In_opt_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    return TRUE;
}
#pragma code_seg(pop)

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
    KeInitializeMutex(&pDsi->Lock, 0);
    pDsi->Level = (panel->BacklightDefaultLevel != 0u) ? panel->BacklightDefaultLevel : EPI_BL_DEFAULT;
    pDsi->Percent = 50;
    pDsi->FodHbm.Init(pDsi->Level);
    if (!panel->SupportsDcs) { return STATUS_NOT_SUPPORTED; }
    if (!pRes->MdpFound || pRes->MdpLength < EPI_DSI0_OFF + EPI_DSI0_SIZE) { return STATUS_DEVICE_CONFIGURATION_ERROR; }

    pDsi->MdpBasePa = static_cast<ULONGLONG>(pRes->MdpBase.QuadPart);
    pDsi->MdpLength = pRes->MdpLength;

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
    EPI_MDSS_MMIO_LEASE lease(pDsi->ColdWakeOwner ? NULL : &g_EpiMdssGuard);
    if (!pDsi->ColdWakeOwner && !lease) { return STATUS_DEVICE_NOT_READY; }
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

// The shared refresh fragment still spells the two DSI lock operations as fast-mutex calls.
// Keep the adaptation local to this include until the fragment can use the helpers directly.
#define ExAcquireFastMutex(LockPtr) EpiDsiLock(CONTAINING_RECORD((LockPtr), EPI_DSI, Lock))
#define ExReleaseFastMutex(LockPtr) EpiDsiUnlock(CONTAINING_RECORD((LockPtr), EPI_DSI, Lock))
#include "epi_dsi_refresh.inc"
#undef ExReleaseFastMutex
#undef ExAcquireFastMutex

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
        EpiDsiLock(pDsi);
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
        EpiDsiUnlock(pDsi);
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
    if (pDsi->MdssSnap != NULL)
    {
        ExFreePoolWithTag(pDsi->MdssSnap, EPI_MDSS_SNAP_TAG);
        pDsi->MdssSnap = NULL;
    }
    if (pDsi->Regs == NULL && pDsi->Buf == NULL) { return; }
    EpiDsiLock(pDsi);
    {
        unsigned int restoreLevel = 0;
        if (pDsi->FodHbm.ForceOffOnD3(&restoreLevel))
        {
            pDsi->Level = restoreLevel;
            if (pDsi->Ready && !pDsi->PanelOff && EpiMdssGuardIsPowered(&g_EpiMdssGuard) &&
                NT_SUCCESS(EpiDsiUserPageLocked(pDsi)))
            {
                (void)EpiDsiSendBrightnessLocked(pDsi, restoreLevel);
            }
        }
    }
    if (EpiMdssGuardIsPowered(&g_EpiMdssGuard))
    {
        EpiDsiStopRefreshLocked(pDsi);
    }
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
    EpiDsiUnlock(pDsi);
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
    EpiDsiLock(pDsi);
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
    if (pDsi->PanelOff || !EpiMdssGuardIsPowered(&g_EpiMdssGuard))
    {
        // Panel is sleeping or MDSS GDSC is collapsed; level is cached and replayed on D0 wake.
        st = STATUS_SUCCESS;
        goto out;
    }
    st = EpiDsiUserPageLocked(pDsi);
    if (!NT_SUCCESS(st)) { goto out; }
    st = EpiDsiSendBrightnessLocked(pDsi, levelToSend);

out:
    if (!NT_SUCCESS(st)) { pDsi->Fails++; }
    pDsi->LastStatus = st;
    EpiDsiUnlock(pDsi);
    return st;
}

NTSTATUS EpiDsiSetFodHbm(_Inout_ EPI_DSI* pDsi, BOOLEAN Enable)
{
    PAGED_CODE();
    if (pDsi == NULL) { return STATUS_INVALID_PARAMETER; }
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    if (!panel->SupportsDcs || !panel->SupportsBrightness) { return STATUS_NOT_SUPPORTED; }
    NTSTATUS st = STATUS_SUCCESS;
    EpiDsiLock(pDsi);
    if (!pDsi->Ready || pDsi->Regs == NULL || pDsi->Buf == NULL || pDsi->PanelOff ||
        !EpiMdssGuardIsPowered(&g_EpiMdssGuard))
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
    EpiDsiUnlock(pDsi);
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
    EpiDsiLock(pDsi);
    unsigned int restoreLevel = 0;
    if (pDsi->FodHbm.CheckWatchdog(EpiDsiNowMs(), &restoreLevel))
    {
        pDsi->Level = restoreLevel;
        if (pDsi->Ready && !pDsi->PanelOff && pDsi->Regs != NULL && pDsi->Buf != NULL &&
            EpiMdssGuardIsPowered(&g_EpiMdssGuard))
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
    EpiDsiUnlock(pDsi);
    return st;
}

ULONG EpiDsiReadCtrl(_In_ const EPI_DSI* pDsi)
{
    PAGED_CODE();
    if (pDsi == NULL || pDsi->Regs == NULL) { return 0; }
    EPI_MDSS_MMIO_LEASE lease(&g_EpiMdssGuard);
    if (!lease) { return 0; }
    return Rd(pDsi->Regs, DSI_CTRL);
}

NTSTATUS EpiDsiSetPanelPower(_Inout_ EPI_DSI* pDsi, BOOLEAN On)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    NTSTATUS st = STATUS_SUCCESS;
    EpiDsiLock(pDsi);
    if (!On)
    {
        // Milestone C0: always clear FOD HBM on D3 even if MDSS is already unpowered.
        unsigned int restoreLevel = 0;
        if (pDsi->FodHbm.ForceOffOnD3(&restoreLevel))
        {
            pDsi->Level = restoreLevel;
        }
    }
    EPI_MDSS_MMIO_LEASE lease(&g_EpiMdssGuard);
    if (!lease)
    {
        st = STATUS_DEVICE_NOT_READY;
        goto out;
    }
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
    EpiDsiUnlock(pDsi);
    return st;
}

// ============================================================================
// Milestone C (W-7b-2): Golden MDSS Snapshot, TLMM GPIO 44 Reset,
// T3-T6 Deep Standby Teardown & R1-R7 Cold Re-Init
// ============================================================================

struct EPI_MDSS_KMAP
{
    volatile ULONG* Base[EPI_MDSS_BLK_COUNT];
    ULONG           Size[EPI_MDSS_BLK_COUNT];
    BOOLEAN         Owned[EPI_MDSS_BLK_COUNT];
};

static VOID EpiMdssKmapClose(_Inout_ EPI_MDSS_KMAP* M)
{
    PAGED_CODE();
    for (ULONG i = 0; i < EPI_MDSS_BLK_COUNT; ++i)
    {
        if (M->Owned[i] && M->Base[i] != NULL && M->Size[i] != 0)
        {
            MmUnmapIoSpace(const_cast<ULONG*>(M->Base[i]), M->Size[i]);
        }
        M->Base[i] = NULL;
        M->Size[i] = 0;
        M->Owned[i] = FALSE;
    }
}

static BOOLEAN EpiMdssKmapOpen(_Out_ EPI_MDSS_KMAP* M, _In_ const EPI_DSI* pDsi, ULONGLONG MdpBasePa,
                               ULONG MdpLength, BOOLEAN Writable)
{
    PAGED_CODE();
    RtlZeroMemory(M, sizeof(*M));
    if (MdpBasePa == 0ULL || MdpLength < EPI_DSI0_PHY_OFF + EPI_DSI0_PHY_SIZE) { return FALSE; }

    static const struct { ULONG Blk; ULONG Rel; ULONG Len; } kSub[] =
    {
        { EPI_MDSS_BLK_WRAP,     0x00000u, 0x0020u },
        { EPI_MDSS_BLK_MDP_TOP,  0x01000u, 0x0500u },
        { EPI_MDSS_BLK_VIG0,     0x05000u, 0x0200u },
        { EPI_MDSS_BLK_CTL0,     0x16000u, 0x0200u },
        { EPI_MDSS_BLK_INTF1,    0x36000u, 0x0300u },
        { EPI_MDSS_BLK_LM0,      0x45000u, 0x0100u },
        { EPI_MDSS_BLK_PP0,      0x6A000u, 0x0100u },
        { EPI_MDSS_BLK_DSC0,     0x81000u, 0x1000u },
        { EPI_MDSS_BLK_DSI0_PHY, EPI_DSI0_PHY_OFF, EPI_DSI0_PHY_SIZE },
    };
    const ULONG prot = (Writable ? PAGE_READWRITE : PAGE_READONLY) | PAGE_NOCACHE;

    PHYSICAL_ADDRESS pa;
    pa.QuadPart = static_cast<LONGLONG>(EPI_DISPCC_PA);
    M->Base[EPI_MDSS_BLK_DISP_CC] = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, EPI_DISPCC_SIZE, prot));
    if (M->Base[EPI_MDSS_BLK_DISP_CC] == NULL) { return FALSE; }
    M->Size[EPI_MDSS_BLK_DISP_CC] = EPI_DISPCC_SIZE;
    M->Owned[EPI_MDSS_BLK_DISP_CC] = TRUE;

    for (ULONG i = 0; i < RTL_NUMBER_OF(kSub); ++i)
    {
        pa.QuadPart = static_cast<LONGLONG>(MdpBasePa + kSub[i].Rel);
        volatile ULONG* ptr = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, kSub[i].Len, prot));
        if (ptr == NULL)
        {
            EpiMdssKmapClose(M);
            return FALSE;
        }
        M->Base[kSub[i].Blk] = ptr;
        M->Size[kSub[i].Blk] = kSub[i].Len;
        M->Owned[kSub[i].Blk] = TRUE;
    }

    // DSI0_PLL is embedded inside the DSI0_PHY mapping (+0x500); DSI0_CTRL reuses pDsi->Regs when mapped.
    M->Base[EPI_MDSS_BLK_DSI0_PLL] = M->Base[EPI_MDSS_BLK_DSI0_PHY] + (EPI_DSI0_PLL_REL / 4u);
    M->Size[EPI_MDSS_BLK_DSI0_PLL] = EPI_DSI0_PHY_SIZE - EPI_DSI0_PLL_REL;
    M->Owned[EPI_MDSS_BLK_DSI0_PLL] = FALSE;

    if (pDsi != NULL && pDsi->Regs != NULL)
    {
        M->Base[EPI_MDSS_BLK_DSI0_CTRL] = pDsi->Regs;
        M->Size[EPI_MDSS_BLK_DSI0_CTRL] = EPI_DSI0_SIZE;
        M->Owned[EPI_MDSS_BLK_DSI0_CTRL] = FALSE;
    }
    else
    {
        pa.QuadPart = static_cast<LONGLONG>(MdpBasePa + EPI_DSI0_OFF);
        M->Base[EPI_MDSS_BLK_DSI0_CTRL] = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, EPI_DSI0_SIZE, prot));
        if (M->Base[EPI_MDSS_BLK_DSI0_CTRL] == NULL)
        {
            EpiMdssKmapClose(M);
            return FALSE;
        }
        M->Size[EPI_MDSS_BLK_DSI0_CTRL] = EPI_DSI0_SIZE;
        M->Owned[EPI_MDSS_BLK_DSI0_CTRL] = TRUE;
    }
    return TRUE;
}

static unsigned int EpiMdssKmapRead32(void* Ctx, unsigned int Block, unsigned int Offset)
{
    PAGED_CODE();
    const EPI_MDSS_KMAP* m = static_cast<const EPI_MDSS_KMAP*>(Ctx);
    if (m == NULL || Block >= EPI_MDSS_BLK_COUNT || m->Base[Block] == NULL || Offset + 4u > m->Size[Block])
    {
        return 0u;
    }
    return Rd(m->Base[Block], Offset);
}

static void EpiMdssKmapWrite32(void* Ctx, unsigned int Block, unsigned int Offset, unsigned int Value)
{
    PAGED_CODE();
    const EPI_MDSS_KMAP* m = static_cast<const EPI_MDSS_KMAP*>(Ctx);
    if (m == NULL || Block >= EPI_MDSS_BLK_COUNT || m->Base[Block] == NULL || Offset + 4u > m->Size[Block])
    {
        return;
    }
    Wr(m->Base[Block], Offset, Value);
    KeMemoryBarrier();
}

static void EpiMdssKmapDelayUs(void* Ctx, unsigned int Us)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Ctx);
    if (Us >= 2000u)
    {
        EpiDsiDelayMs(Us / 1000u);
        const ULONG rem = Us % 1000u;
        if (rem != 0u) { KeStallExecutionProcessor(rem); }
    }
    else if (Us != 0u)
    {
        KeStallExecutionProcessor(Us);
    }
}

// Drives SM7325 TLMM pin (0x0F100000 + Gpio*0x1000) glitch-free to output LOW/HIGH.
static void EpiDsiTlmmSetGpio(void* Ctx, unsigned int Gpio, unsigned int High)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Ctx);
    const ULONGLONG pinPa = EpiTlmmPinPhysAddr(Gpio);
    if (pinPa == 0ULL) { return; }
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = static_cast<LONGLONG>(pinPa);
    volatile ULONG* reg = static_cast<volatile ULONG*>(MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE));
    if (reg == NULL) { return; }
    // Glitch-free output drive: latch desired IO_OUT level before asserting FUNC_SEL=0 & OE=1.
    Wr(reg, EPI_TLMM_GPIO_IN_OUT, (High != 0u) ? EPI_TLMM_IO_OUT : 0u);
    KeMemoryBarrier();
    const ULONG ctl = Rd(reg, EPI_TLMM_GPIO_CTL);
    const ULONG wantCtl = (ctl & ~EPI_TLMM_CTL_FUNC_MASK) | EPI_TLMM_CTL_OE;
    if (wantCtl != ctl)
    {
        Wr(reg, EPI_TLMM_GPIO_CTL, wantCtl);
        KeMemoryBarrier();
    }
    MmUnmapIoSpace(const_cast<ULONG*>(reg), PAGE_SIZE);
}

static void EpiDsiColdDelayMs(void* Ctx, unsigned int Ms)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Ctx);
    if (Ms != 0u) { EpiDsiDelayMs(Ms); }
}

struct EPI_COLD_KERNEL_CTX
{
    EPI_DSI*                 Dsi;
    EPI_MDSS_KMAP*           Kmap;
    const DXGKRNL_INTERFACE* Dxgk;
    PVOID                    Pdo;
};

static unsigned int EpiDsiColdPanelOffCb(void* Ctx)
{
    PAGED_CODE();
    EPI_DSI* pDsi = static_cast<EPI_COLD_KERNEL_CTX*>(Ctx)->Dsi;
    unsigned int restoreLevel = 0;
    if (pDsi->FodHbm.ForceOffOnD3(&restoreLevel))
    {
        pDsi->Level = restoreLevel;
    }
    if (pDsi->PanelOff) { return EPI_DS_REASON_OK; }
    NTSTATUS st = EpiDsiUserPageLocked(pDsi);
    if (!NT_SUCCESS(st)) { return EPI_DS_REASON_PANEL_FAIL; }
    st = EpiDsiSendDcsShortLocked(pDsi, 0x28);
    if (!NT_SUCCESS(st)) { return EPI_DS_REASON_PANEL_FAIL; }
    EpiDsiDelayMs(20);
    st = EpiDsiSendDcsShortLocked(pDsi, 0x10);
    if (!NT_SUCCESS(st)) { return EPI_DS_REASON_PANEL_FAIL; }
    EpiDsiDelayMs(120);
    pDsi->PanelOff = TRUE;
    pDsi->PowerOffs++;
    return EPI_DS_REASON_OK;
}

static void EpiDsiColdIsrBarrierCb(void* Ctx)
{
    PAGED_CODE();
    const DXGKRNL_INTERFACE* dxgk = static_cast<const EPI_COLD_KERNEL_CTX*>(Ctx)->Dxgk;
    if (dxgk != NULL && dxgk->DxgkCbSynchronizeExecution != NULL)
    {
        BOOLEAN ret = FALSE;
        (void)dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, EpiDsiSyncIsrBarrier, NULL, 0, &ret);
    }
}

static bool EpiDsiColdCommitChunkCb(void* Ctx, const unsigned char* Buf, unsigned int Bytes)
{
    PAGED_CODE();
    EPI_DSI* pDsi = static_cast<EPI_COLD_KERNEL_CTX*>(Ctx)->Dsi;
    if (pDsi == NULL || pDsi->Buf == NULL || Bytes == 0u || Bytes > PAGE_SIZE) { return false; }
    if (Buf != pDsi->Buf)
    {
        RtlCopyMemory(pDsi->Buf, Buf, Bytes);
    }
    return NT_SUCCESS(EpiDsiCommitDmaLocked(pDsi, Bytes));
}

static unsigned int EpiDsiColdVerifyFramesCb(void* Ctx, unsigned int MinFrames, unsigned int TimeoutMs)
{
    PAGED_CODE();
    EPI_COLD_KERNEL_CTX* kc = static_cast<EPI_COLD_KERNEL_CTX*>(Ctx);
    EPI_DSI_IO io;
    io.Phy = kc->Kmap->Base[EPI_MDSS_BLK_DSI0_PHY];
    io.Pll = kc->Kmap->Base[EPI_MDSS_BLK_DSI0_PLL];
    io.Intf = kc->Kmap->Base[EPI_MDSS_BLK_INTF1];
    ULONG periodUs = 0, activeUs = 0;
    return EpiDsiWatchFrames(kc->Dsi, &io, MinFrames, TimeoutMs, &periodUs, &activeUs);
}

BOOLEAN EpiDsiPersistDeepStandby(_In_opt_ PVOID Pdo, _In_ const EPI_POFX_STATE* pPofx)
{
    PAGED_CODE();
    if (Pdo == NULL || pPofx == NULL) { return FALSE; }
    HANDLE hParams = NULL, hDiag = NULL;
    if (!NT_SUCCESS(EpiOpenDiag(static_cast<PDEVICE_OBJECT>(Pdo), &hParams, &hDiag)))
    {
        return FALSE;
    }
    BOOLEAN ok = TRUE;
    if (!NT_SUCCESS(EpiSetDword(hParams, L"EpiDeepStandby", pPofx->Mode))) { ok = FALSE; }
    if (!NT_SUCCESS(EpiSetDword(hParams, L"EpiDeepStandbyStrikes", pPofx->Strikes))) { ok = FALSE; }
    if (!NT_SUCCESS(EpiSetDword(hParams, L"EpiDeepStandbyInProgress", pPofx->InProgress))) { ok = FALSE; }
    if (!NT_SUCCESS(ZwFlushKey(hParams))) { ok = FALSE; }

    EpiSetDword(hDiag, L"DeepStandbyMode", pPofx->Mode);
    EpiSetDword(hDiag, L"DeepStandbyNumComp", EpiPofxGetNumComponents(pPofx));
    EpiSetDword(hDiag, L"DeepStandbyRegistered", pPofx->RegisteredWithDxgk);
    EpiSetDword(hDiag, L"DeepStandbyStrikes", pPofx->Strikes);
    EpiSetDword(hDiag, L"DeepStandbyCollapses", pPofx->GdscCollapseCount);
    EpiSetDword(hDiag, L"DeepStandbyWakes", pPofx->ColdWakeCount);
    EpiSetDword(hDiag, L"DeepStandbyWakeFails", pPofx->ColdWakeFailCount);
    EpiSetDword(hDiag, L"DeepStandbyLastStep", pPofx->LastColdWakeStep);
    EpiSetDword(hDiag, L"DeepStandbyLastGdsc", pPofx->LastGdscReg);
    EpiSetDword(hDiag, L"DeepStandbyLastPll", pPofx->LastPllStatus);
    EpiSetDword(hDiag, L"DeepStandbyLastDsiCtrl", pPofx->LastDsiCtrlOnWake);
    EpiSetDword(hDiag, L"DeepStandbyLastReason", pPofx->LastReason);
    EpiSetDword(hDiag, L"DeepStandbyAutoDisabled", pPofx->AutoDisabled);
    EpiSetDword(hDiag, L"DeepStandbyOneShotUsed", pPofx->OneShotConsumed);
    EpiSetDword(hDiag, L"DeepStandbyDelaySec", pPofx->DelaySec);
    EpiSetDword(hDiag, L"DeepStandbyDelayArmed", pPofx->DelayArmed);
    EpiSetDword(hDiag, L"DeepStandbyDelayFired", pPofx->DelayFired);
    EpiSetDword(hDiag, L"DeepStandbyDelayCancelled", pPofx->DelayCancelled);
    (void)ZwFlushKey(hDiag);

    ZwClose(hDiag);
    ZwClose(hParams);
    return ok;
}

static bool EpiDsiPofxPersistCb(void* Ctx, const EPI_POFX_STATE* State)
{
    PAGED_CODE();
    const EPI_COLD_KERNEL_CTX* kc = static_cast<const EPI_COLD_KERNEL_CTX*>(Ctx);
    return EpiDsiPersistDeepStandby(kc->Pdo, State) ? true : false;
}

NTSTATUS EpiDsiCaptureGoldenSnapshot(_Inout_ EPI_DSI* pDsi, _In_ const EPI_HW_RESOURCES* pRes, _In_opt_ HANDLE hDiag)
{
    PAGED_CODE();
    if (pDsi == NULL || pRes == NULL || !pRes->MdpFound) { return STATUS_INVALID_PARAMETER; }

    EpiDsiLock(pDsi);
    if (pDsi->MdssSnap == NULL)
    {
        pDsi->MdssSnap = static_cast<EPI_MDSS_SNAPSHOT*>(
            ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EPI_MDSS_SNAPSHOT), EPI_MDSS_SNAP_TAG));
    }
    if (pDsi->MdssSnap == NULL)
    {
        pDsi->MdssSnapStatus = EPI_MDSS_ERR_SNAP_INVALID;
        EpiDsiUnlock(pDsi);
        return STATUS_NO_MEMORY;
    }

    EPI_MDSS_KMAP kmap;
    NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
    if (EpiMdssKmapOpen(&kmap, pDsi, static_cast<ULONGLONG>(pRes->MdpBase.QuadPart), pRes->MdpLength, FALSE))
    {
        EPI_MDSS_MMIO_OPS ops = { &kmap, EpiMdssKmapRead32, EpiMdssKmapWrite32, EpiMdssKmapDelayUs };
        const unsigned int rc = EpiMdssSnapshotCapture(&ops, pDsi->MdssSnap);
        pDsi->MdssSnapStatus = rc;
        st = (rc == EPI_MDSS_OK) ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
        EpiMdssKmapClose(&kmap);
    }
    else
    {
        pDsi->MdssSnapStatus = EPI_MDSS_ERR_SNAP_INVALID;
    }
    const ULONG snapLines = (pDsi->MdssSnap != NULL && pDsi->MdssSnap->Valid != 0u) ? pDsi->MdssSnap->Lines : 0u;
    const ULONG snapStatus = pDsi->MdssSnapStatus;
    EpiDsiUnlock(pDsi);

    if (hDiag != NULL)
    {
        EpiSetDword(hDiag, L"MdssSnapStatus", snapStatus);
        EpiSetDword(hDiag, L"MdssSnapLines", snapLines);
    }
    return st;
}

// Caller holds pDsi->Lock. Executes T3..T6 + atomic MdssPowered=0 barrier + ISR sync.
static unsigned int EpiDsiEnterDeepStandbyLocked(_Inout_ EPI_DSI* pDsi, _In_opt_ const DXGKRNL_INTERFACE* pDxgk,
                                                 _In_opt_ PVOID Pdo)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    if (pDsi == NULL || !pDsi->Ready || pDsi->Regs == NULL || pDsi->Buf == NULL ||
        pDsi->MdssSnap == NULL || pDsi->MdssSnap->Valid == 0u || !panel->SupportsDcs ||
        !panel->SupportsPanelPower || panel->ResetGpio >= EPI_TLMM_GPIO_MAX)
    {
        return EPI_DS_REASON_NO_SNAPSHOT;
    }

    EPI_MDSS_KMAP kmap;
    if (!EpiMdssKmapOpen(&kmap, pDsi, pDsi->MdpBasePa, pDsi->MdpLength, TRUE))
    {
        return EPI_DS_REASON_TEARDOWN_FAIL;
    }

    EPI_COLD_KERNEL_CTX kctx = { pDsi, &kmap, pDxgk, Pdo };
    EPI_COLD_REINIT_OPS cops = {};
    cops.Ctx = &kctx;
    cops.Mmio.Ctx = &kmap;
    cops.Mmio.Read32 = EpiMdssKmapRead32;
    cops.Mmio.Write32 = EpiMdssKmapWrite32;
    cops.Mmio.DelayUs = EpiMdssKmapDelayUs;
    cops.GpioSet = EpiDsiTlmmSetGpio;
    cops.DelayMs = EpiDsiColdDelayMs;
    cops.PanelOffDcs = EpiDsiColdPanelOffCb;
    cops.IsrSyncBarrier = EpiDsiColdIsrBarrierCb;

    const ULONG lines = (pDsi->Lines != 0u) ? pDsi->Lines : pDsi->MdssSnap->Lines;
    const unsigned int rc = EpiPofxRunTeardown(&pDsi->Pofx, &g_EpiMdssGuard, &cops, lines, panel->ResetGpio);
    EpiMdssKmapClose(&kmap);
    return rc;
}

// Caller holds pDsi->Lock. Executes R1..R7 cold re-init (GDSC poll -> PHY/PLL -> DSI LP11 -> GPIO 44 -> 106 DCS -> MDP -> >=2 frames -> MdssPowered=1).
static unsigned int EpiDsiExitDeepStandbyLocked(_Inout_ EPI_DSI* pDsi, _In_opt_ PVOID Pdo, ULONG LiveSrc0Addr)
{
    PAGED_CODE();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();
    if (pDsi == NULL || pDsi->Regs == NULL || pDsi->Buf == NULL ||
        pDsi->MdssSnap == NULL || pDsi->MdssSnap->Valid == 0u || panel->ResetGpio >= EPI_TLMM_GPIO_MAX)
    {
        return EPI_DS_REASON_NO_SNAPSHOT;
    }

    EPI_MDSS_KMAP kmap;
    if (!EpiMdssKmapOpen(&kmap, pDsi, pDsi->MdpBasePa, pDsi->MdpLength, TRUE))
    {
        return EPI_DS_REASON_GDSC_FAIL;
    }

    EPI_COLD_KERNEL_CTX kctx = { pDsi, &kmap, NULL, Pdo };
    EPI_COLD_REINIT_OPS cops = {};
    cops.Ctx = &kctx;
    cops.Mmio.Ctx = &kmap;
    cops.Mmio.Read32 = EpiMdssKmapRead32;
    cops.Mmio.Write32 = EpiMdssKmapWrite32;
    cops.Mmio.DelayUs = EpiMdssKmapDelayUs;
    cops.GpioSet = EpiDsiTlmmSetGpio;
    cops.DelayMs = EpiDsiColdDelayMs;
    cops.CommitDmaChunk = EpiDsiColdCommitChunkCb;
    cops.VerifyLiveFrames = EpiDsiColdVerifyFramesCb;

    const ULONG refreshHz = (pDsi->ActiveRefreshHz != 0u) ? pDsi->ActiveRefreshHz : EPI_REFRESH_DEFAULT_HZ;
    pDsi->ColdWakeOwner = TRUE;
    pDsi->Ready = TRUE;
    const unsigned int rc = EpiPofxRunColdReinit(&pDsi->Pofx, pDsi->MdssSnap, &g_EpiMdssGuard, &cops,
                                                 pDsi->Buf, PAGE_SIZE, panel->ResetGpio,
                                                 refreshHz, pDsi->Level, LiveSrc0Addr);
    pDsi->ColdWakeOwner = FALSE;

    if (rc == EPI_DS_REASON_OK)
    {
        pDsi->PanelRefreshHz = refreshHz;
        pDsi->PageDirty = FALSE;
        pDsi->LastCtrlOnWake = pDsi->Pofx.LastDsiCtrlOnWake;
        pDsi->TeConfig = Rd(kmap.Base[EPI_MDSS_BLK_INTF1], INTF_TE_CONFIG);
        pDsi->PanelOff = FALSE;
        pDsi->PowerOns++;
    }
    EpiMdssKmapClose(&kmap);
    return rc;
}

NTSTATUS EpiDsiEnterDeepStandby(_Inout_ EPI_DSI* pDsi, _In_opt_ const DXGKRNL_INTERFACE* pDxgk, _In_opt_ PVOID Pdo)
{
    PAGED_CODE();
    if (pDsi == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDsiLock(pDsi);
    EPI_COLD_KERNEL_CTX kctx = { pDsi, NULL, pDxgk, Pdo };
    EPI_POFX_OPS pops = { &kctx, NULL, NULL, EpiDsiPofxPersistCb };
    const unsigned int armRc = EpiPofxArmCollapse(&pDsi->Pofx, &pops);
    if (armRc != EPI_POFX_OK)
    {
        EpiDsiUnlock(pDsi);
        return STATUS_DEVICE_NOT_READY;
    }
    const unsigned int tdRc = EpiDsiEnterDeepStandbyLocked(pDsi, pDxgk, Pdo);
    if (tdRc != EPI_DS_REASON_OK)
    {
        pDsi->Pofx.InProgress = 0u;
        pDsi->Pofx.LastReason = tdRc;
        (void)EpiDsiPersistDeepStandby(Pdo, &pDsi->Pofx);
        EpiDsiUnlock(pDsi);
        return STATUS_UNSUCCESSFUL;
    }
    EpiDsiUnlock(pDsi);
    return STATUS_SUCCESS;
}

NTSTATUS EpiDsiExitDeepStandby(_Inout_ EPI_DSI* pDsi, _In_opt_ PVOID Pdo, ULONG LiveSrc0Addr)
{
    PAGED_CODE();
    if (pDsi == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDsiLock(pDsi);
    const unsigned int rc = EpiDsiExitDeepStandbyLocked(pDsi, Pdo, LiveSrc0Addr);
    pDsi->Pofx.FState[EPI_POFX_COMP_G0MD] = 0u;
    pDsi->Pofx.Comp0Active = 1u;
    pDsi->Pofx.TeardownPrepared = 0u;
    pDsi->Pofx.InProgress = 0u;
    if (rc == EPI_DS_REASON_OK)
    {
        pDsi->Pofx.ColdWakeCount++;
        pDsi->Pofx.Strikes = 0u;
        pDsi->Pofx.LastReason = EPI_DS_REASON_OK;
    }
    else
    {
        pDsi->Pofx.ColdWakeFailCount++;
        pDsi->Pofx.Strikes++;
        pDsi->Pofx.LastReason = rc;
        if (pDsi->Pofx.Mode == EPI_DEEP_STANDBY_PERSISTENT && pDsi->Pofx.Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
        {
            pDsi->Pofx.Mode = EPI_DEEP_STANDBY_OFF;
            pDsi->Pofx.AutoDisabled = 1u;
            pDsi->Pofx.LastReason = EPI_DS_REASON_STRIKE_LIMIT;
        }
    }
    (void)EpiDsiPersistDeepStandby(Pdo, &pDsi->Pofx);
    EpiDsiUnlock(pDsi);
    return (rc == EPI_DS_REASON_OK) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static unsigned int EpiDsiPofxEnterF1Cb(void* Ctx, EPI_POFX_STATE* State)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(State);
    EPI_COLD_KERNEL_CTX* kc = static_cast<EPI_COLD_KERNEL_CTX*>(Ctx);
    return EpiDsiEnterDeepStandbyLocked(kc->Dsi, kc->Dxgk, kc->Pdo);
}

static unsigned int EpiDsiPofxExitF1Cb(void* Ctx, EPI_POFX_STATE* State)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(State);
    EPI_COLD_KERNEL_CTX* kc = static_cast<EPI_COLD_KERNEL_CTX*>(Ctx);
    return EpiDsiExitDeepStandbyLocked(kc->Dsi, kc->Pdo, EPI_VIG0_BOOT_FB_PA);
}

NTSTATUS EpiDsiHandlePofxFState(_Inout_ EPI_DSI* pDsi, _In_opt_ const DXGKRNL_INTERFACE* pDxgk, _In_opt_ PVOID Pdo,
                                ULONG ComponentIndex, ULONG FState)
{
    PAGED_CODE();
    if (pDsi == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDsiLock(pDsi);
    EPI_COLD_KERNEL_CTX kctx = { pDsi, NULL, pDxgk, Pdo };
    EPI_POFX_OPS pops = { &kctx, EpiDsiPofxEnterF1Cb, EpiDsiPofxExitF1Cb, EpiDsiPofxPersistCb };
    const unsigned int rc = EpiPofxHandleSetFState(&pDsi->Pofx, ComponentIndex, FState, &pops);
    EpiDsiUnlock(pDsi);
    return (rc == EPI_POFX_OK) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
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
