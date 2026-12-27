// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - DSI0 link speed-up with rollback (epi_dsi_boost.hxx). Included by epi_dsi.cxx (or the
// host dsi_boost_test.cxx) after Rd, Wr, EpiDsiDelayMs, EpiDsiStallUs, EpiDsiNowUs and epi_dsi_refresh.inc.
//
// StartDevice only, before the first flip and before any DSI command, with the panel on. The order of the register
// writes is the one of Qualcomm's display driver: autorefresh off with TE disconnected (sde_encoder_phys_cmd
// prepare_commit), PHY clocks off, PLL stop, resync FIFO off, timings, dividers, PLL start, lock, clocks on, FIFO on
// (dynamic refresh of the 5 nm PHY).

struct EPI_DSI_IO
{
    volatile ULONG* Phy;
    volatile ULONG* Pll;
    volatile ULONG* Intf;
};

struct EPI_DSI_SAVED
{
    ULONG TeConfig, AutoRefresh, ClkCfg1, OutDiv;
    UCHAR Timing[DSI_PHY_TIMINGS];
};

// Watches frames for up to WindowMs, or until Frames frames are complete. Returns the complete frames seen between two
// frame counter steps, their mean period and the mean time the MDP spent sending one.
static ULONG EpiDsiWatchFrames(_In_ const EPI_DSI* pDsi, _In_ const EPI_DSI_IO* Io, ULONG Frames, ULONG WindowMs,
                               _Out_ ULONG* PeriodUs, _Out_ ULONG* ActiveUs)
{
    PAGED_CODE();
    *PeriodUs = 0;
    *ActiveUs = 0;
    const ULONGLONG begin = EpiDsiNowUs();
    ULONGLONG now = begin, first = 0, last = 0, active = 0, activeAtLast = 0;
    const ULONG f0 = Rd(Io->Intf, INTF_FRAMES);
    ULONG frame = f0, firstFrame = 0;
    while (now - begin < (ULONGLONG)WindowMs * 1000)
    {
        EpiDsiStallUs(20);
        const ULONG f = Rd(Io->Intf, INTF_FRAMES);
        const ULONG line = Rd(Io->Intf, INTF_WR_LINE) & 0xFFFF;
        const ULONGLONG t = EpiDsiNowUs();
        if (line > 0 && line < pDsi->Lines) { active += t - now; }
        now = t;
        if (f == frame) { continue; }
        frame = f;
        if (first == 0) { first = t; firstFrame = f; active = 0; }
        last = t;
        activeAtLast = active;
        if (frame - firstFrame >= Frames) { break; }
    }
    const ULONG n = (first != 0) ? frame - firstFrame : 0;
    if (n != 0)
    {
        *PeriodUs = (ULONG)((last - first) / n);
        *ActiveUs = (ULONG)(activeAtLast / n);
    }
    return n;
}

// Nothing is being sent: no transfer, controller idle, all lanes in stop state.
static BOOLEAN EpiDsiLinkIdle(_In_ const EPI_DSI* pDsi, _In_ const EPI_DSI_IO* Io)
{
    PAGED_CODE();
    const ULONG line = Rd(Io->Intf, INTF_WR_LINE) & 0xFFFF;
    return ((line == 0 || line >= pDsi->Lines) && (Rd(pDsi->Regs, DSI_STATUS0) & DSI_STATUS0_ANY_BUSY) == 0 &&
            (Rd(pDsi->Regs, DSI_LANE_STATUS) & DSI_LANES_STOPPED) == DSI_LANES_STOPPED) ? TRUE : FALSE;
}

// Stops new frames and waits for the running one. FALSE: the link did not become idle within 60 ms.
static BOOLEAN EpiDsiStopFrames(_In_ const EPI_DSI* pDsi, _In_ const EPI_DSI_IO* Io)
{
    PAGED_CODE();
    Wr(Io->Intf, INTF_TE_CONFIG, Rd(Io->Intf, INTF_TE_CONFIG) & ~INTF_TE_EXTERNAL);
    Wr(Io->Intf, INTF_AUTOREFRESH, Rd(Io->Intf, INTF_AUTOREFRESH) & ~INTF_AUTOREFRESH_ON);
    KeMemoryBarrier();
    EpiDsiDelayMs(2);
    ULONG idle = 0;
    for (ULONG us = 0; us < 60000 && idle < 5; us += 100)
    {
        idle = EpiDsiLinkIdle(pDsi, Io) ? idle + 1 : 0;   // 5 in a row: 0.5 ms
        EpiDsiStallUs(100);
    }
    return idle >= 5 ? TRUE : FALSE;
}

static VOID EpiDsiStartFrames(_In_ const EPI_DSI_IO* Io, _In_ const EPI_DSI_SAVED* Saved)
{
    PAGED_CODE();
    Wr(Io->Intf, INTF_TE_CONFIG, Saved->TeConfig);
    KeMemoryBarrier();
    Wr(Io->Intf, INTF_AUTOREFRESH, Saved->AutoRefresh);
    KeMemoryBarrier();
}

// Restarts the PLL with another output divider and other D-PHY timings. The link is idle.
// 0 or EPI_BOOST_B_READBACK / EPI_BOOST_B_NO_LOCK. Without a lock the link clocks stay off.
static ULONG EpiDsiSwitchPll(_In_ const EPI_DSI_IO* Io, _In_ const EPI_DSI_SAVED* Saved, ULONG OutDiv,
                             _In_reads_(DSI_PHY_TIMINGS) const UCHAR* Timing)
{
    PAGED_CODE();
    Wr(Io->Phy, DSI_PHY_CLK_CFG1, Saved->ClkCfg1 & ~DSI_PHY_CLKS_ON);
    KeMemoryBarrier();
    EpiDsiStallUs(10);
    Wr(Io->Phy, DSI_PHY_PLL_CNTRL, 0);
    Wr(Io->Phy, DSI_PHY_RBUF_CTRL, 0);
    KeMemoryBarrier();
    EpiDsiStallUs(10);
    for (ULONG i = 0; i < DSI_PHY_TIMINGS; ++i) { Wr(Io->Phy, DSI_PHY_TIMING0 + 4 * i, Timing[i]); }
    Wr(Io->Pll, DSI_PLL_OUTDIV, OutDiv);
    KeMemoryBarrier();
    ULONG result = ((Rd(Io->Pll, DSI_PLL_OUTDIV) & 3) == (OutDiv & 3)) ? 0 : EPI_BOOST_B_READBACK;
    for (ULONG i = 0; i < DSI_PHY_TIMINGS; ++i)
    {
        if ((Rd(Io->Phy, DSI_PHY_TIMING0 + 4 * i) & 0xFF) != Timing[i]) { result = EPI_BOOST_B_READBACK; }
    }
    Wr(Io->Phy, DSI_PHY_PLL_CNTRL, 1);
    KeMemoryBarrier();
    BOOLEAN locked = FALSE;
    for (ULONG us = 0; us < 5000 && !locked; us += 100)
    {
        EpiDsiStallUs(100);
        locked = (us >= 400 && (Rd(Io->Pll, DSI_PLL_STATUS) & DSI_PLL_LOCKED) != 0) ? TRUE : FALSE;   // not a stale bit
    }
    if (!locked) { return EPI_BOOST_B_NO_LOCK; }
    Wr(Io->Phy, DSI_PHY_CLK_CFG1, Saved->ClkCfg1);
    KeMemoryBarrier();
    EpiDsiStallUs(10);
    Wr(Io->Phy, DSI_PHY_RBUF_CTRL, 0);
    KeMemoryBarrier();
    Wr(Io->Phy, DSI_PHY_RBUF_CTRL, 1);
    KeMemoryBarrier();
    EpiDsiStallUs(10);
    return result;
}

// Controller state machines and FIFOs only; the configuration registers keep their values.
static VOID EpiDsiSoftReset(_In_ const EPI_DSI* pDsi)
{
    PAGED_CODE();
    const ULONG ctrl = Rd(pDsi->Regs, DSI_CTRL), clk = Rd(pDsi->Regs, DSI_CLK_CTRL);
    Wr(pDsi->Regs, DSI_CTRL, ctrl & ~DSI_CTRL_MODES);
    KeMemoryBarrier();
    Wr(pDsi->Regs, DSI_CLK_CTRL, clk | DSI_CLK_FORCE_ON);
    KeMemoryBarrier();
    Wr(pDsi->Regs, DSI_SOFT_RESET, 1);
    KeMemoryBarrier();
    EpiDsiStallUs(1);
    Wr(pDsi->Regs, DSI_SOFT_RESET, 0);
    KeMemoryBarrier();
    Wr(pDsi->Regs, DSI_CLK_CTRL, clk);
    KeMemoryBarrier();
    Wr(pDsi->Regs, DSI_CTRL, ctrl);
    KeMemoryBarrier();
}

// Back to the saved clocks and timings. TRUE: frames are running again.
static BOOLEAN EpiDsiRollback(_Inout_ EPI_DSI* pDsi, _In_ const EPI_DSI_IO* Io, _In_ const EPI_DSI_SAVED* Saved)
{
    PAGED_CODE();
    pDsi->BoostStep = EPI_BOOST_S_ROLLBACK;
    for (ULONG attempt = 0; attempt < 2; ++attempt)
    {
        // The second time in any case with a controller reset.
        const BOOLEAN idle = EpiDsiStopFrames(pDsi, Io);
        const ULONG pll = EpiDsiSwitchPll(Io, Saved, Saved->OutDiv, Saved->Timing);
        if (!idle || attempt != 0) { EpiDsiSoftReset(pDsi); }
        Wr(pDsi->Regs, DSI_FIFO_STATUS, DSI_FIFO_ERRORS);
        Wr(pDsi->Regs, DSI_CLK_STATUS, DSI_CLK_PLL_UNLOCKED);
        EpiDsiStartFrames(Io, Saved);
        ULONG period = 0, active = 0;
        if (EpiDsiWatchFrames(pDsi, Io, 3, 100, &period, &active) >= 2 && pll == 0) { return TRUE; }
    }
    return FALSE;
}

// The state UEFI leaves, and nothing else. Returns 0 or EPI_BOOST_R_* with the register in Detail.
static ULONG EpiDsiCheckBaseline(_Inout_ EPI_DSI* pDsi, _In_ const EPI_DSI_IO* Io)
{
    PAGED_CODE();
    static const struct { ULONG Off, Mask, Want; } dsi[] =
    {
        { DSI_CTRL,           0xFFFFFFFFu,     0x000001F5u },
        { DSI_STREAM0_CTRL,   0xFFFFFFFFu,     0x04390039u },
        { DSI_STREAM0_TOTAL,  0xFFFFFFFFu,     0x096000B4u },
        { DSI_LANE_CTRL,      0xFFFFFFFFu,     0 },           // clock lane goes to stop state between frames
        { DSI_CLKOUT_TIMING,  0xFFFFFFFFu,     0 },           // T_CLK_PRE / POST are PHY timings 12 and 13
        { DSI_CLK_CTRL,       0xFFFFFFFFu,     0x0000023Fu },
        { DSI_FIFO_STATUS,    DSI_FIFO_ERRORS, 0 },
    };
    static const struct { ULONG Off, Want; } phy[] =
    {
        { DSI_PHY_CLK_CFG0, 0x31 }, { DSI_PHY_CLK_CFG1, 0x31 }, { DSI_PHY_RBUF_CTRL, 0x01 }, { DSI_PHY_VREG_CTRL0, 0x53 },
        { DSI_PHY_CTRL0, 0x7F }, { DSI_PHY_CTRL3, 0x04 }, { DSI_PHY_PLL_CNTRL, 0x01 }, { DSI_PHY_LANE_CTRL0, 0x1F },
    };
    for (const auto& r : dsi)
    {
        if ((Rd(pDsi->Regs, r.Off) & r.Mask) != r.Want) { pDsi->BoostDetail = r.Off; return EPI_BOOST_R_DSI; }
    }
    for (const auto& r : phy)
    {
        if (Rd(Io->Phy, r.Off) != r.Want) { pDsi->BoostDetail = r.Off; return EPI_BOOST_R_PHY; }
    }
    for (ULONG i = 0; i < DSI_PHY_TIMINGS; ++i)
    {
        const ULONG off = DSI_PHY_TIMING0 + 4 * i;
        if (Rd(Io->Phy, off) != g_EpiPhyTimingUefi[i]) { pDsi->BoostDetail = off; return EPI_BOOST_R_PHY; }
    }
    if (Rd(Io->Pll, DSI_PLL_OUTDIV) != 1) { pDsi->BoostDetail = EPI_DSI0_PLL_REL + DSI_PLL_OUTDIV; return EPI_BOOST_R_PHY; }
    if (pDsi->LinkKhz < EPI_BOOST_LINK_KHZ - EPI_BOOST_LINK_TOL_KHZ || pDsi->LinkKhz > EPI_BOOST_LINK_KHZ + EPI_BOOST_LINK_TOL_KHZ)
    {
        pDsi->BoostDetail = EPI_DSI0_PLL_REL + DSI_PLL_DEC;   // VCO, or no lock (LinkKhz 0)
        return EPI_BOOST_R_PHY;
    }
    if (Rd(Io->Intf, INTF_TE_CONFIG) != 0x00180085u) { pDsi->BoostDetail = INTF_TE_CONFIG; return EPI_BOOST_R_INTF; }
    if (Rd(Io->Intf, INTF_AUTOREFRESH) != 0x80000001u) { pDsi->BoostDetail = INTF_AUTOREFRESH; return EPI_BOOST_R_INTF; }
    return 0;
}

// Doubles the link rate, verifies that frames arrive, and puts everything back when they do not. Sets BoostStatus.
static VOID EpiDsiBoostLocked(_Inout_ EPI_DSI* pDsi, _In_ const EPI_DSI_IO* Io)
{
    PAGED_CODE();
    pDsi->BoostStep = EPI_BOOST_S_CHECK;
    pDsi->BoostDetail = 0;
    if (Rd(Io->Pll, DSI_PLL_OUTDIV) == 0 && Rd(Io->Phy, DSI_PHY_TIMING0 + 4) == g_EpiPhyTiming687[1] &&
        pDsi->LinkKhz >= 2 * (EPI_BOOST_LINK_KHZ - EPI_BOOST_LINK_TOL_KHZ))
    {
        pDsi->BoostStatus = EPI_BOOST_ALREADY;
        return;
    }
    pDsi->BoostStatus = EpiDsiCheckBaseline(pDsi, Io);
    if (pDsi->BoostStatus != 0) { return; }
    const ULONG need = EpiMdpClockNeededKhz(pDsi->Lines, pDsi->TransferUs / 2);
    if (pDsi->MdpKhz < need)
    {
        pDsi->BoostDetail = need;
        pDsi->BoostStatus = EPI_BOOST_R_MDP_CLOCK;
        return;
    }
    ULONG period = 0, active = 0;
    ULONG frames = EpiDsiWatchFrames(pDsi, Io, 3, 100, &period, &active);
    if (frames < 2)
    {
        pDsi->BoostDetail = frames;
        pDsi->BoostStatus = EPI_BOOST_R_NO_FRAMES;
        return;
    }

    EPI_DSI_SAVED saved;
    saved.TeConfig = Rd(Io->Intf, INTF_TE_CONFIG);
    saved.AutoRefresh = Rd(Io->Intf, INTF_AUTOREFRESH);
    saved.ClkCfg1 = Rd(Io->Phy, DSI_PHY_CLK_CFG1);
    saved.OutDiv = Rd(Io->Pll, DSI_PLL_OUTDIV);
    for (ULONG i = 0; i < DSI_PHY_TIMINGS; ++i) { saved.Timing[i] = (UCHAR)Rd(Io->Phy, DSI_PHY_TIMING0 + 4 * i); }

    pDsi->BoostStep = EPI_BOOST_S_QUIESCE;
    if (!EpiDsiStopFrames(pDsi, Io))
    {
        EpiDsiStartFrames(Io, &saved);
        frames = EpiDsiWatchFrames(pDsi, Io, 3, 100, &period, &active);
        pDsi->BoostDetail = frames;
        pDsi->BoostStatus = EPI_BOOST_A_NOT_IDLE;
        return;
    }
    pDsi->BoostStep = EPI_BOOST_S_PLL;
    ULONG bad = EpiDsiSwitchPll(Io, &saved, 0, g_EpiPhyTiming687);
    if (bad == 0)
    {
        // Latched by stopping the clocks, not by a transfer.
        Wr(pDsi->Regs, DSI_CLK_STATUS, DSI_CLK_PLL_UNLOCKED);
        Wr(pDsi->Regs, DSI_FIFO_STATUS, DSI_FIFO_ERRORS);
        pDsi->BoostStep = EPI_BOOST_S_RESUME;
        EpiDsiStartFrames(Io, &saved);
        pDsi->BoostStep = EPI_BOOST_S_VERIFY;
        frames = EpiDsiWatchFrames(pDsi, Io, 4, 100, &period, &active);
        const ULONG fifo = Rd(pDsi->Regs, DSI_FIFO_STATUS);
        if (frames < 2) { bad = EPI_BOOST_B_NO_FRAMES; pDsi->BoostDetail = frames; }
        else if ((fifo & DSI_FIFO_ERRORS) != 0) { bad = EPI_BOOST_B_FIFO; pDsi->BoostDetail = fifo; }
    }
    if (bad != 0)
    {
        const BOOLEAN ok = EpiDsiRollback(pDsi, Io, &saved);
        pDsi->BoostStatus = ok ? bad : (EPI_BOOST_FAILED | (bad & 0xF));
        return;
    }
    pDsi->BoostStep = EPI_BOOST_S_END;
    pDsi->BoostStatus = EPI_BOOST_DONE;
}

// Device Parameters\EpiDsiBoost: 0 = read only (default), 1 = this start only, 2 = every start.
// Returns TRUE when the boost may run. Everything is on disk before that: 1 is already back at 0, and EpiDsiBoostState
// says "started". If mode 2 finds "started" the last attempt hung the machine, so it is switched off.
static BOOLEAN EpiDsiBoostTakeRequest(_In_ HANDLE hParams, _Out_ ULONG* Status)
{
    PAGED_CODE();
    *Status = EPI_BOOST_NOT_REQUESTED;
    const ULONG mode = EpiQueryDword(hParams, L"EpiDsiBoost", 0);
    if (mode != 1 && mode != 2) { return FALSE; }
    if (mode == 2 && EpiQueryDword(hParams, L"EpiDsiBoostState", 0) == EPI_BOOST_STATE_STARTED)
    {
        EpiSetDword(hParams, L"EpiDsiBoost", 0);
        EpiSetDword(hParams, L"EpiDsiBoostState", EPI_BOOST_STATE_ENDED);
        EpiSetDword(hParams, L"EpiDsiBoostLast", EPI_BOOST_R_UNFINISHED);
        ZwFlushKey(hParams);
        *Status = EPI_BOOST_R_UNFINISHED;
        return FALSE;
    }
    if ((mode == 1 && !NT_SUCCESS(EpiSetDword(hParams, L"EpiDsiBoost", 0))) ||
        !NT_SUCCESS(EpiSetDword(hParams, L"EpiDsiBoostState", EPI_BOOST_STATE_STARTED)) || !NT_SUCCESS(ZwFlushKey(hParams)))
    {
        // Nothing was touched, so this is not an unfinished attempt either.
        EpiSetDword(hParams, L"EpiDsiBoostState", EPI_BOOST_STATE_ENDED);
        *Status = EPI_BOOST_R_REGISTRY;
        return FALSE;
    }
    return TRUE;
}

// After the attempt. A persistent boost that had to be rolled back is switched off.
static VOID EpiDsiBoostEnd(_In_ HANDLE hParams, ULONG Status)
{
    PAGED_CODE();
    if (Status >= EPI_BOOST_B_FIRST) { EpiSetDword(hParams, L"EpiDsiBoost", 0); }
    EpiSetDword(hParams, L"EpiDsiBoostLast", Status);
    EpiSetDword(hParams, L"EpiDsiBoostState", EPI_BOOST_STATE_ENDED);
    ZwFlushKey(hParams);
}
