// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - panel refresh rate over DSI0. Included by epi_dsi.cxx (or the host refresh_test.cxx)
// after Rd, Wr, WaitBits, EpiDsiDelayMs and EpiDsiCommitDmaLocked. "Locked": the caller holds pDsi->Lock.

// DCS short write, 1 parameter (0x15).
static NTSTATUS EpiDsiSendDcsParamLocked(_Inout_ EPI_DSI* pDsi, UCHAR Reg, UCHAR Value)
{
    PAGED_CODE();
    if (!pDsi->Ready || pDsi->Regs == NULL || pDsi->Buf == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiRefreshEncodeDcs(pDsi->Buf, Reg, Value);
    return EpiDsiCommitDmaLocked(pDsi, 4);
}

// The panel must be on the user page (0x00) before any other command: 0x51 and the others mean something else on page
// 0x40. Normally nothing to do; sends FE 00 again when the one that ends a rate switch did not go out.
static NTSTATUS EpiDsiUserPageLocked(_Inout_ EPI_DSI* pDsi)
{
    PAGED_CODE();
    if (!pDsi->PageDirty) { return STATUS_SUCCESS; }
    NTSTATUS st = STATUS_DEVICE_BUSY;
    for (ULONG i = 0; i < 3 && st == STATUS_DEVICE_BUSY; ++i)
    {
        if (i != 0) { EpiDsiDelayMs(5); }
        st = EpiDsiSendDcsParamLocked(pDsi, EPI_PANEL_REG_PAGE, EPI_PANEL_PAGE_USER);
    }
    if (NT_SUCCESS(st)) { pDsi->PageDirty = FALSE; }
    return st;
}

// Clocks per line of the read pointer in the INTF1 tear check, which models the panel scan. External TE restarts that
// pointer, so the frame rate follows the panel without this; it only keeps the model right. Left alone unless the
// register is in the state UEFI sets up, and when the link cannot carry the rate (the model would run ahead of the data).
static VOID EpiDsiUpdateTeLocked(_Inout_ EPI_DSI* pDsi, _In_ const EPI_REFRESH_RATE* Rate)
{
    PAGED_CODE();
    if (pDsi->Tear == NULL || pDsi->Regs == NULL || (pDsi->LinkMask & Rate->Bit) == 0) { return; }
    const ULONG old = Rd(pDsi->Tear, 0);
    const ULONG cfg = EpiRefreshTeConfig(old, pDsi->Lines, Rate->Hz);
    if ((old & EPI_TE_ENABLED) == EPI_TE_ENABLED && cfg != old &&
        WaitBits(pDsi->Regs, DSI_STATUS0, DSI_STATUS0_MDP_BUSY, 0, 40000) != MAXULONG)
    {
        Wr(pDsi->Tear, 0, cfg);
        pDsi->TeWrites++;
    }
    pDsi->TeConfig = Rd(pDsi->Tear, 0);
}

// FE 40, BD <rate>, FE 00. The page is always restored, also when the rate was not accepted.
static NTSTATUS EpiDsiApplyRefreshLocked(_Inout_ EPI_DSI* pDsi, _In_ const EPI_REFRESH_RATE* Rate)
{
    PAGED_CODE();
    NTSTATUS st = EpiDsiSendDcsParamLocked(pDsi, EPI_PANEL_REG_PAGE, EPI_PANEL_PAGE_RATE);
    if (!NT_SUCCESS(st) && st != STATUS_IO_TIMEOUT) { return st; }   // not sent
    pDsi->PageDirty = TRUE;
    if (!NT_SUCCESS(st)) { return st; }
    st = EpiDsiSendDcsParamLocked(pDsi, EPI_PANEL_REG_RATE, Rate->PanelCode);
    if (NT_SUCCESS(st)) { pDsi->PanelRefreshHz = Rate->Hz; }
    else if (st == STATUS_IO_TIMEOUT) { pDsi->PanelRefreshHz = 0; }  // unknown
    const NTSTATUS page = EpiDsiUserPageLocked(pDsi);
    if (!NT_SUCCESS(st)) { return st; }
    EpiDsiDelayMs(Rate->SettleMs);
    EpiDsiUpdateTeLocked(pDsi, Rate);
    return page;
}

// Wake from SLEEP_IN: the panel gets the rate Windows uses. Nothing is sent while it has only ever run at 60 Hz.
static VOID EpiDsiWakeRefreshLocked(_Inout_ EPI_DSI* pDsi)
{
    PAGED_CODE();
    const EPI_REFRESH_RATE* const rate = EpiRefreshFind(pDsi->ActiveRefreshHz);
    if (pDsi->RefreshMode == 0 || rate == NULL ||
        (rate->Hz == EPI_REFRESH_DEFAULT_HZ && pDsi->PanelRefreshHz == EPI_REFRESH_DEFAULT_HZ))
    {
        return;
    }
    if (NT_SUCCESS(EpiDsiApplyRefreshLocked(pDsi, rate))) { pDsi->RefreshSwitches++; }
    else { pDsi->RefreshFails++; }
}

// Driver stop: the next driver, and the next start of this one, expect the 60 Hz that UEFI sets.
static VOID EpiDsiStopRefreshLocked(_Inout_ EPI_DSI* pDsi)
{
    PAGED_CODE();
    if (pDsi->Ready && !pDsi->PanelOff && pDsi->RefreshMode != 0 && pDsi->PanelRefreshHz != EPI_REFRESH_DEFAULT_HZ)
    {
        (void)EpiDsiApplyRefreshLocked(pDsi, EpiRefreshFind(EPI_REFRESH_DEFAULT_HZ));
    }
}

// What the link can carry, from the clocks UEFI left (read only). Phy = DSI0 + 0x400, Pll = DSI0 + 0x900.
static VOID EpiDsiReadLink(_Inout_ EPI_DSI* pDsi, volatile ULONG* Phy, volatile ULONG* Pll)
{
    PAGED_CODE();
    const ULONG laneBits = (Rd(pDsi->Regs, DSI_CTRL) >> 4) & 0xF;
    const ULONG lanes = (laneBits & 1) + ((laneBits >> 1) & 1) + ((laneBits >> 2) & 1) + ((laneBits >> 3) & 1);
    const ULONG total = Rd(pDsi->Regs, DSI_STREAM0_TOTAL);
    pDsi->Lines = total >> 16;
    pDsi->LinkKhz = 0;
    if ((Rd(Pll, DSI_PLL_STATUS) & DSI_PLL_LOCKED) != 0)
    {
        pDsi->LinkKhz = EpiRefreshBitClockKhz(Rd(Pll, DSI_PLL_DEC), Rd(Pll, DSI_PLL_FRAC_LOW), Rd(Pll, DSI_PLL_FRAC_MID),
                                              Rd(Pll, DSI_PLL_FRAC_HIGH), Rd(Pll, DSI_PLL_OUTDIV), Rd(Phy, DSI_PHY_CLK_CFG0));
    }
    pDsi->TransferUs = EpiRefreshTransferUs(pDsi->LinkKhz, lanes, Rd(pDsi->Regs, DSI_STREAM0_CTRL), total);
    pDsi->LinkMask = EpiRefreshLinkMask(pDsi->TransferUs);
}

NTSTATUS EpiDsiSetRefreshRate(_Inout_ EPI_DSI* pDsi, ULONG Hz)
{
    PAGED_CODE();
    if (pDsi->RefreshMode == 0)   // switched off, or DSI0 not started: 60 Hz only
    {
        return (Hz == EPI_REFRESH_DEFAULT_HZ) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
    }
    const EPI_REFRESH_RATE* const rate = EpiRefreshFind(Hz);
    NTSTATUS st = STATUS_SUCCESS;
    ExAcquireFastMutex(&pDsi->Lock);
    if (rate == NULL || (pDsi->RefreshMask & rate->Bit) == 0) { st = STATUS_NOT_SUPPORTED; }
    else if (pDsi->PanelOff) { pDsi->ActiveRefreshHz = Hz; }          // sent by the wake sequence
    else if (pDsi->ActiveRefreshHz != Hz || pDsi->PanelRefreshHz != Hz)
    {
        st = EpiDsiApplyRefreshLocked(pDsi, rate);
        if (NT_SUCCESS(st)) { pDsi->ActiveRefreshHz = Hz; pDsi->RefreshSwitches++; }
        pDsi->LastStatus = st;
    }
    if (!NT_SUCCESS(st)) { pDsi->RefreshFails++; }
    ExReleaseFastMutex(&pDsi->Lock);
    return st;
}
