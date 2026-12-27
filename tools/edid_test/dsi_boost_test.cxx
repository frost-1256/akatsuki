// SPDX-License-Identifier: MIT
// Host test of the DSI link speed-up: D-PHY timing formula against real register sets, MDP clock arithmetic, and the
// switch / verify / rollback sequence (epi_dsi_boost.inc) against a model of DSI0, its PHY / PLL and INTF1. The model
// fails the test when the sequence touches the clocks while a frame can be sent.
#include <cmath>
#include <map>
#include <string>
#include <vector>
#include "dsi_shim.hxx"

static int g_Fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d [%s]: %s\n", __LINE__, g_Case, #c); ++g_Fail; } } while (0)
static const char* g_Case = "";

// ---- model ----
struct MODEL
{
    // faults
    bool NoLockFast = false, NoLockSlow = false;   // PLL does not lock with the divider at 1 / at 2 (rollback)
    bool StallFast = false;                        // no frames at 687 Mbit/s
    bool StallSlowOnce = false;                    // after a stall frames only come back with a controller reset
    bool StallForever = false;
    bool HangOnStop = false;                       // the frame that runs when autorefresh goes off does not end
    bool UnderflowFast = false, BadWrite = false, StuckBusy = false, NoFramesAtAll = false;
    // state
    uint64_t Now = 1000, NextTe = 5000, SendEnd = 0, SendStart = 0, LockAt = 0;
    ULONG Frame = 100; bool Sending = false, NeedReset = false, Touched = false;
    ULONG Writes = 0;
} M;
static ULONG R_dsi[0x400 / 4], R_phy[0x780 / 4], R_intf[0x300 / 4];
static volatile ULONG* const P_pll = R_phy + EPI_DSI0_PLL_REL / 4;
static ULONG& Pll(ULONG off) { return R_phy[(EPI_DSI0_PLL_REL + off) / 4]; }
static ULONG& Phy(ULONG off) { return R_phy[off / 4]; }
static ULONG& Intf(ULONG off) { return R_intf[off / 4]; }
static ULONG& Dsi(ULONG off) { return R_dsi[off / 4]; }

static bool Fast() { return (Pll(DSI_PLL_OUTDIV) & 3) == 0; }
static bool ClocksOn() { return (Phy(DSI_PHY_CLK_CFG1) & DSI_PHY_CLKS_ON) && (Phy(DSI_PHY_PLL_CNTRL) & 1) && (Pll(DSI_PLL_STATUS) & 1); }
static bool CanStart() { return (Intf(INTF_AUTOREFRESH) & INTF_AUTOREFRESH_ON) && (Intf(INTF_TE_CONFIG) & INTF_TE_EXTERNAL); }

static void Step()   // brings the registers up to M.Now
{
    if (M.LockAt != 0 && M.Now >= M.LockAt) { M.LockAt = 0; Pll(DSI_PLL_STATUS) |= 1; }
    for (;;)
    {
        if (M.Sending && M.Now >= M.SendEnd && !M.StuckBusy)
        {
            M.Sending = false; ++M.Frame; Intf(INTF_FRAMES) = M.Frame; Intf(INTF_WR_LINE) = 2400;
            if (M.UnderflowFast && Fast()) { Dsi(DSI_FIFO_STATUS) |= 0x80000000u; }
        }
        if (M.Now < M.NextTe) { break; }
        const uint64_t te = M.NextTe; M.NextTe += 16670;
        if (M.Sending || !CanStart() || !ClocksOn() || M.NoFramesAtAll) { continue; }
        if (Fast() && M.StallFast) { M.NeedReset = M.StallSlowOnce; continue; }
        if (M.StallForever && M.Touched) { continue; }
        if (M.NeedReset) { continue; }
        M.Sending = true; M.SendStart = te; M.SendEnd = te + (Fast() ? 7602 : 15204);
    }
    if (M.Sending)
    {
        const uint64_t line = 1 + (M.Now - M.SendStart) * 2398 / (M.SendEnd - M.SendStart);
        Intf(INTF_WR_LINE) = (ULONG)(line > 2399 ? 2399 : line);
    }
    Dsi(DSI_STATUS0) = M.Sending ? 5u : 0u;
    Dsi(DSI_LANE_STATUS) = M.Sending ? 0x1F00u : 0x1F1Fu;
}
static ULONG Rd(volatile ULONG* b, ULONG off) { Step(); return b[off / 4]; }
static std::string g_Order;   // registry and hardware accesses in order
static VOID Wr(volatile ULONG* b, ULONG off, ULONG v)
{
    Step(); ++M.Writes;
    if (g_Order.empty() || g_Order.back() != 'H') { g_Order += 'H'; }
    const bool phy = b == R_phy, pll = b == P_pll;
    if (phy || pll)
    {
        M.Touched = true;
        CHECK(!CanStart());                                   // autorefresh off and TE disconnected
        if (!M.StuckBusy) { CHECK(!M.Sending); }
    }
    if ((phy && off >= DSI_PHY_TIMING0 && off < DSI_PHY_TIMING0 + 56) || (pll && off == DSI_PLL_OUTDIV))
    {
        CHECK((Phy(DSI_PHY_PLL_CNTRL) & 1) == 0); CHECK((Phy(DSI_PHY_CLK_CFG1) & DSI_PHY_CLKS_ON) == 0);
        if (M.BadWrite && phy && off == DSI_PHY_TIMING0 + 4 && v == 0x18) { v = 0x19; }
    }
    if (phy && off == DSI_PHY_PLL_CNTRL)
    {
        CHECK((Phy(DSI_PHY_CLK_CFG1) & DSI_PHY_CLKS_ON) == 0);
        if (v & 1) { const bool fail = Fast() ? M.NoLockFast : M.NoLockSlow; M.LockAt = fail ? 0 : M.Now + 300; }
        else { Pll(DSI_PLL_STATUS) &= ~1u; M.LockAt = 0; Dsi(DSI_CLK_STATUS) |= DSI_CLK_PLL_UNLOCKED; Dsi(DSI_FIFO_STATUS) |= 0x400; }
    }
    if (phy && off == DSI_PHY_CLK_CFG1 && (v & DSI_PHY_CLKS_ON)) { CHECK(Pll(DSI_PLL_STATUS) & 1); }
    if (b == R_dsi && (off == DSI_FIFO_STATUS || off == DSI_CLK_STATUS)) { b[off / 4] = b[off / 4] & ~v; return; }   // W1C
    if (b == R_dsi && off == DSI_SOFT_RESET && v == 1)
    {
        CHECK((Dsi(DSI_CTRL) & 7) == 0); M.NeedReset = false; M.StuckBusy = false; M.Sending = false;
    }
    if (b == R_intf && off == INTF_AUTOREFRESH && M.HangOnStop)
    {
        M.StuckBusy = (v & INTF_AUTOREFRESH_ON) == 0;
        if (M.StuckBusy && !M.Sending) { M.Sending = true; M.SendStart = M.Now; M.SendEnd = M.Now + 15204; }
    }
    b[off / 4] = v; Step();
}
static VOID KeMemoryBarrier() {}
static VOID EpiDsiDelayMs(ULONG Ms) { M.Now += Ms * 1000ull; Step(); }
static VOID EpiDsiStallUs(ULONG Us) { M.Now += Us; Step(); }
static ULONGLONG EpiDsiNowUs() { return M.Now; }
static ULONG WaitBits(volatile ULONG* b, ULONG off, ULONG mask, ULONG want, ULONG) { return (Rd(b, off) & mask) == want ? 0 : MAXULONG; }
static std::string g_Dcs;
static NTSTATUS EpiDsiCommitDmaLocked(EPI_DSI* d, ULONG)
{
    char t[8]; std::snprintf(t, sizeof(t), "%02X%02X ", d->Buf[0], d->Buf[1]); g_Dcs += t;
    return STATUS_SUCCESS;
}

// ---- registry ----
static std::map<std::wstring, ULONG> g_Reg, g_Disk; static bool g_SetFails = false, g_FlushFails = false;
static ULONG EpiQueryDword(HANDLE, PCWSTR n, ULONG d) { const auto i = g_Reg.find(n); return i == g_Reg.end() ? d : i->second; }
static NTSTATUS EpiSetDword(HANDLE, PCWSTR n, ULONG v) { if (g_SetFails) { return STATUS_NOT_SUPPORTED; } g_Reg[n] = v; g_Order += 'S'; return 0; }
static NTSTATUS ZwFlushKey(HANDLE) { if (g_FlushFails) { return STATUS_NOT_SUPPORTED; } g_Disk = g_Reg; g_Order += 'F'; return 0; }

#include "../../src/epinephrine/epi_dsi_refresh.inc"
#include "../../src/epinephrine/epi_dsi_boost.inc"

static UCHAR g_Buf[16];
static EPI_DSI Start(const char* name)
{
    g_Case = name; M = MODEL(); g_Order.clear();
    for (auto& r : R_dsi) { r = 0; } for (auto& r : R_phy) { r = 0; } for (auto& r : R_intf) { r = 0; }
    Dsi(DSI_CTRL) = 0x1F5; Dsi(DSI_FIFO_STATUS) = 0x11111210; Dsi(DSI_STREAM0_CTRL) = 0x04390039; Dsi(DSI_STREAM0_TOTAL) = 0x096000B4;
    Dsi(DSI_CLK_CTRL) = 0x23F; Dsi(DSI_CLK_STATUS) = 0x2343;
    Phy(DSI_PHY_CLK_CFG0) = 0x31; Phy(DSI_PHY_CLK_CFG1) = 0x31; Phy(DSI_PHY_RBUF_CTRL) = 1; Phy(DSI_PHY_VREG_CTRL0) = 0x53;
    Phy(DSI_PHY_CTRL0) = 0x7F; Phy(DSI_PHY_CTRL3) = 4; Phy(DSI_PHY_PLL_CNTRL) = 1; Phy(DSI_PHY_LANE_CTRL0) = 0x1F;
    for (ULONG i = 0; i < 14; ++i) { Phy(DSI_PHY_TIMING0 + 4 * i) = g_EpiPhyTimingUefi[i]; }
    Pll(DSI_PLL_DEC) = 0x11; Pll(DSI_PLL_FRAC_LOW) = 7; Pll(DSI_PLL_FRAC_MID) = 0x90; Pll(DSI_PLL_FRAC_HIGH) = 3;
    Pll(DSI_PLL_OUTDIV) = 1; Pll(DSI_PLL_STATUS) = 0x51;
    Intf(INTF_TE_CONFIG) = 0x00180085; Intf(INTF_AUTOREFRESH) = 0x80000001; Intf(INTF_FRAMES) = M.Frame; Intf(INTF_WR_LINE) = 2400;
    EPI_DSI d = {}; d.Regs = R_dsi; d.Buf = g_Buf; d.Ready = TRUE; d.MdpKhz = 380000;
    EpiDsiReadLink(&d, R_phy, P_pll);
    return d;
}
static const EPI_DSI_IO g_Io = { R_phy, P_pll, R_intf };
static bool SameTiming(const UCHAR* t) { for (ULONG i = 0; i < 14; ++i) { if (Phy(DSI_PHY_TIMING0 + 4 * i) != t[i]) { return false; } } return true; }
static bool UefiState()
{
    return SameTiming(g_EpiPhyTimingUefi) && Pll(DSI_PLL_OUTDIV) == 1 && Phy(DSI_PHY_CLK_CFG1) == 0x31 && Phy(DSI_PHY_RBUF_CTRL) == 1 &&
        Phy(DSI_PHY_PLL_CNTRL) == 1 && Intf(INTF_TE_CONFIG) == 0x00180085 && Intf(INTF_AUTOREFRESH) == 0x80000001 &&
        Dsi(DSI_CTRL) == 0x1F5 && Dsi(DSI_CLK_CTRL) == 0x23F && (Dsi(DSI_FIFO_STATUS) & DSI_FIFO_ERRORS) == 0;
}
static ULONG FramesIn(ULONG ms) { const ULONG f = Rd(R_intf, INTF_FRAMES); EpiDsiDelayMs(ms); return Rd(R_intf, INTF_FRAMES) - f; }

// ---- D-PHY timing ----
// Values are byte clocks (8 UI). Each is a point between the shortest time the D-PHY specification allows and the longest
// one (or the register maximum), as in Qualcomm's calculation for this PHY.
struct RANGE { int Min, Max, Value; };
static void Timing(double mbps, RANGE t[14])
{
    const double ui = 1000.0 / mbps, clk = 8 * ui, eps = 1e-6;
    auto up = [&](double ns, double unit) { return (int)std::ceil(ns / unit - eps); };
    auto dn = [&](double ns, double unit) { return (int)std::floor(ns / unit + eps); };
    auto pick = [&](int min, int max, double percent) { return RANGE{ min, max, min + (int)std::ceil((max - min) * percent / 100 - eps) }; };
    for (int i = 0; i < 14; ++i) { t[i] = RANGE{ 0, 0, 0 }; }
    t[9] = RANGE{ 2, 2, 2 }; t[10] = RANGE{ 4, 4, 4 };
    t[2] = pick(up(38, clk), dn(95, clk), 50);                                              // clk_prepare
    t[1] = pick(up(300 - t[2].Value * clk, clk) - 1, 255, 2);                               // clk_zero
    t[3] = pick(up(60, clk) - 1, dn(105 + 12 * ui - 20, clk) - 1, 30);                      // clk_trail
    t[6] = pick(up(40 + 4 * ui, clk), dn(85 + 6 * ui, clk), 50);                            // hs_prepare
    t[5] = pick(up(145 + 10 * ui - t[6].Value * clk, clk) - 1, 255, 10);                    // hs_zero
    t[7] = pick(up(60 + 4 * ui, clk) - 1, dn(105 + 12 * ui - 20, clk) - 1, 30);             // hs_trail
    const int rq = up(50, clk) - 1; t[8] = RANGE{ rq, 255, rq };                            // hs_request
    t[4] = pick(up(100, clk) - 1, 255, 10);                                                 // hs_exit
    t[13] = pick(up(60 + 52 * ui + (t[7].Value + 1) * clk, 2 * clk) - 1, 255, 5);           // clk_post
    t[12] = pick(dn(52 + 54 + (t[2].Value + t[1].Value + 1) * clk, 2 * clk) - 1, 255, 1.25); // clk_pre
}
static void Show(const char* n, double mbps, const UCHAR* real)
{
    RANGE t[14]; Timing(mbps, t);
    std::printf("%-9s %5.1f calc", n, mbps); for (const auto& r : t) { std::printf(" %02X", r.Value); }
    std::printf("\n                real"); for (int i = 0; i < 14; ++i) { std::printf(" %02X", real[i]); } std::printf("\n");
}

int main()
{
    g_Case = "timing";
    {
        RANGE t[14];
        Timing(343.5, t); for (int i = 0; i < 14; ++i) { CHECK(t[i].Value == g_EpiPhyTimingUefi[i]); }          // exact
        Show("UEFI", 343.5, g_EpiPhyTimingUefi);
        // Android device tree (spacewar.dts, qcom,mdss-dsi-panel-phy-timings) and qcdxkm7325 (run5 "post", VCO 854.89 / 2):
        // other points of the same ranges.
        const UCHAR dts[14] = { 0x00, 0x1C, 0x07, 0x07, 0x17, 0x16, 0x07, 0x07, 0x08, 0x02, 0x04, 0x00, 0x18, 0x0C };
        const UCHAR qc[14] = { 0x00, 0x11, 0x04, 0x04, 0x12, 0x1E, 0x04, 0x04, 0x03, 0x02, 0x04, 0x00, 0x0F, 0x09 };
        Timing(897, t); for (int i = 0; i < 14; ++i) { CHECK(dts[i] >= t[i].Min && dts[i] <= t[i].Max); }
        Show("DTS", 897, dts);
        Timing(427.445, t); for (int i = 0; i < 14; ++i) { CHECK(qc[i] >= t[i].Min && qc[i] <= t[i].Max); }
        Show("qcdxkm", 427.445, qc);
        Timing(687, t);
        for (int i = 0; i < 14; ++i) { CHECK(t[i].Value == g_EpiPhyTiming687[i]); CHECK(g_EpiPhyTiming687[i] >= t[i].Min && g_EpiPhyTiming687[i] <= t[i].Max); }
        Show("new", 687, g_EpiPhyTiming687);
        // Not less than a value scaled between the two real sets would need: every new value lies between them or above.
        RANGE a[14], b[14]; Timing(343.5, a); Timing(897, b);
        for (int i = 0; i < 14; ++i) { CHECK(t[i].Min >= a[i].Min && t[i].Min <= b[i].Min); }
    }
    g_Case = "clocks";
    {
        CHECK(EpiMdpClockKhz(0x80000001, 0x4F, 0x2AAA, 0x107) == 379999);   // PLL0 1520 MHz / 4: the RCG UEFI leaves
        CHECK(EpiMdpClockKhz(0x80000001, 0x4F, 0x2AAA, 0x105) / 1000 == 506); CHECK(EpiMdpClockKhz(0, 0, 0, 0x405) == 200000);
        CHECK(EpiMdpClockKhz(0, 0, 0, 0x403) == 300000); CHECK(EpiMdpClockKhz(0, 0, 0, 0) == 19200);
        CHECK(EpiMdpClockKhz(0x00000001, 0x4F, 0x2AAA, 0x107) == 0);        // PLL0 not locked
        CHECK(EpiMdpClockKhz(0x80000001, 0x4F, 0x2AAA, 0x507) == 0);        // unknown source
        const ULONG need = EpiMdpClockNeededKhz(2400, 7602); CHECK(need > 357000 && need < 359000);
        CHECK(EpiMdpFrameUs(2400, 380000) == 7162); CHECK(EpiMdpFrameUs(2400, 0) == 0); CHECK(EpiMdpClockNeededKhz(2400, 0) == MAXULONG);
        std::printf("MDP clock needed %u kHz\n", need);
    }
    // Success
    {
        EPI_DSI d = Start("success"); ULONG per = 0, act = 0;
        CHECK(EpiDsiWatchFrames(&d, &g_Io, 4, 100, &per, &act) == 4); CHECK(per > 16600 && per < 16740); CHECK(act > 15000 && act < 15260);
        CHECK(M.Writes == 0);
        const uint64_t t0 = M.Now;
        EpiDsiBoostLocked(&d, &g_Io);
        CHECK(d.BoostStatus == EPI_BOOST_DONE && d.BoostStep == EPI_BOOST_S_END); CHECK(M.Now - t0 < 400000);
        CHECK(SameTiming(g_EpiPhyTiming687) && Pll(DSI_PLL_OUTDIV) == 0 && Phy(DSI_PHY_CLK_CFG1) == 0x31 && Phy(DSI_PHY_RBUF_CTRL) == 1);
        CHECK(Intf(INTF_TE_CONFIG) == 0x00180085 && Intf(INTF_AUTOREFRESH) == 0x80000001); CHECK((Dsi(DSI_CLK_STATUS) & DSI_CLK_PLL_UNLOCKED) == 0);
        EpiDsiReadLink(&d, R_phy, P_pll); CHECK(d.LinkKhz == 687000 || d.LinkKhz == 687001 || d.LinkKhz == 686999);
        CHECK(d.TransferUs >= 7595 && d.TransferUs <= 7610 && d.LinkMask == EPI_REFRESH_ALL);
        CHECK(EpiDsiWatchFrames(&d, &g_Io, 4, 100, &per, &act) == 4); CHECK(act > 7400 && act < 7660);
        const ULONG w = M.Writes; EpiDsiBoostLocked(&d, &g_Io);             // driver started again: nothing to do
        CHECK(d.BoostStatus == EPI_BOOST_ALREADY && M.Writes == w);
    }
    // Panel sleep, wake and driver stop at 687 Mbit/s: only DCS commands, the link and autorefresh stay as they are
    {
        EPI_DSI d = Start("wake and stop"); EpiDsiBoostLocked(&d, &g_Io); EpiDsiReadLink(&d, R_phy, P_pll);
        d.ActiveRefreshHz = d.PanelRefreshHz = 60; d.RefreshMode = 1; d.RefreshMask = d.LinkMask; d.Tear = &Intf(INTF_TE_CONFIG);
        g_Dcs.clear(); CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_SUCCESS); CHECK(g_Dcs == "FE40 BD07 FE00 " && Intf(INTF_TE_CONFIG) == 0x00180042);
        g_Dcs.clear(); EpiDsiWakeRefreshLocked(&d); CHECK(g_Dcs == "FE40 BD07 FE00 ");
        g_Dcs.clear(); EpiDsiStopRefreshLocked(&d); CHECK(g_Dcs == "FE40 BD00 FE00 " && Intf(INTF_TE_CONFIG) == 0x00180085);
        CHECK(Pll(DSI_PLL_OUTDIV) == 0 && SameTiming(g_EpiPhyTiming687) && FramesIn(100) >= 5);
        EpiDsiBoostLocked(&d, &g_Io); CHECK(d.BoostStatus == EPI_BOOST_ALREADY);
    }
    // Refusals: no write at all
    {
        struct { const char* Name; ULONG* Reg; ULONG Value; ULONG Status; } bad[] = {
            { "outdiv 0", &Pll(DSI_PLL_OUTDIV), 0, EPI_BOOST_R_PHY }, { "outdiv 2", &Pll(DSI_PLL_OUTDIV), 2, EPI_BOOST_R_PHY },
            { "vco", &Pll(DSI_PLL_DEC), 0x16, EPI_BOOST_R_PHY }, { "unlocked", &Pll(DSI_PLL_STATUS), 0x50, EPI_BOOST_R_PHY },
            { "timing", &Phy(DSI_PHY_TIMING0 + 16), 0x12, EPI_BOOST_R_PHY }, { "clk cfg", &Phy(DSI_PHY_CLK_CFG0), 0x11, EPI_BOOST_R_PHY },
            { "dsi ctrl", &Dsi(DSI_CTRL), 0x1F7, EPI_BOOST_R_DSI }, { "clkout", &Dsi(DSI_CLKOUT_TIMING), 0x1804, EPI_BOOST_R_DSI },
            { "continuous clock", &Dsi(DSI_LANE_CTRL), 0x10000000, EPI_BOOST_R_DSI }, { "fifo", &Dsi(DSI_FIFO_STATUS), 0x99991290, EPI_BOOST_R_DSI },
            { "stream", &Dsi(DSI_STREAM0_TOTAL), 0x09600168, EPI_BOOST_R_DSI }, { "autorefresh off", &Intf(INTF_AUTOREFRESH), 0, EPI_BOOST_R_INTF },
            { "tear", &Intf(INTF_TE_CONFIG), 0x00180042, EPI_BOOST_R_INTF } };
        for (const auto& b : bad)
        {
            EPI_DSI d = Start(b.Name); *b.Reg = b.Value; EpiDsiReadLink(&d, R_phy, P_pll);
            EpiDsiBoostLocked(&d, &g_Io); CHECK(d.BoostStatus == b.Status && d.BoostDetail != 0 && M.Writes == 0 && d.BoostStep == EPI_BOOST_S_CHECK);
        }
        for (const ULONG khz : { 0u, 200000u, 300000u, 350000u })
        {
            EPI_DSI d = Start("mdp clock"); d.MdpKhz = khz; EpiDsiBoostLocked(&d, &g_Io);
            CHECK(d.BoostStatus == EPI_BOOST_R_MDP_CLOCK && d.BoostDetail > 357000 && M.Writes == 0);
        }
        EPI_DSI d = Start("no frames"); M.NoFramesAtAll = true; EpiDsiBoostLocked(&d, &g_Io);
        CHECK(d.BoostStatus == EPI_BOOST_R_NO_FRAMES && M.Writes == 0);
    }
    // Link never idle: frames are switched on again, clocks untouched
    {
        EPI_DSI d = Start("not idle"); M.HangOnStop = true; EpiDsiBoostLocked(&d, &g_Io);
        CHECK(d.BoostStatus == EPI_BOOST_A_NOT_IDLE && d.BoostDetail >= 2 && d.BoostStep == EPI_BOOST_S_QUIESCE);
        CHECK(!M.Touched && UefiState() && FramesIn(100) >= 5);
    }
    // Rollbacks: UEFI state and frames again
    {
        struct { const char* Name; void (*Set)(); ULONG Status; } bad[] = {
            { "no lock", [] { M.NoLockFast = true; }, EPI_BOOST_B_NO_LOCK },
            { "stall", [] { M.StallFast = true; }, EPI_BOOST_B_NO_FRAMES },
            { "stall until reset", [] { M.StallFast = M.StallSlowOnce = true; }, EPI_BOOST_B_NO_FRAMES },
            { "underflow", [] { M.UnderflowFast = true; }, EPI_BOOST_B_FIFO },
            { "readback", [] { M.BadWrite = true; }, EPI_BOOST_B_READBACK } };
        for (const auto& b : bad)
        {
            EPI_DSI d = Start(b.Name); b.Set(); const uint64_t t0 = M.Now;
            EpiDsiBoostLocked(&d, &g_Io);
            CHECK(d.BoostStatus == b.Status && d.BoostStep == EPI_BOOST_S_ROLLBACK); CHECK(UefiState()); CHECK(FramesIn(100) >= 5);
            CHECK(M.Now - t0 < 1500000); EpiDsiReadLink(&d, R_phy, P_pll); CHECK(d.LinkMask == EPI_REFRESH_60);
        }
    }
    // Rollback cannot bring the frames back: reported, registers still as UEFI had them
    {
        EPI_DSI d = Start("dead"); M.StallFast = M.StallForever = true; EpiDsiBoostLocked(&d, &g_Io);
        CHECK(d.BoostStatus == (EPI_BOOST_FAILED | (EPI_BOOST_B_NO_FRAMES & 0xF))); CHECK(UefiState());
        d = Start("dead pll"); M.NoLockFast = M.NoLockSlow = true; EpiDsiBoostLocked(&d, &g_Io);
        CHECK(d.BoostStatus == (EPI_BOOST_FAILED | (EPI_BOOST_B_NO_LOCK & 0xF))); CHECK(Pll(DSI_PLL_OUTDIV) == 1 && SameTiming(g_EpiPhyTimingUefi));
    }
    // Requests: on disk before the hardware is touched
    {
        auto reg = [](ULONG boost, ULONG state) { g_Reg.clear(); g_Reg[L"EpiDsiBoost"] = boost; g_Reg[L"EpiDsiBoostState"] = state; g_Disk = g_Reg; g_SetFails = g_FlushFails = false; };
        ULONG st = 99;
        EPI_DSI d = Start("one shot"); reg(1, 0);
        CHECK(EpiDsiBoostTakeRequest(nullptr, &st) && st == 0); CHECK(g_Disk[L"EpiDsiBoost"] == 0 && g_Disk[L"EpiDsiBoostState"] == EPI_BOOST_STATE_STARTED);
        CHECK(g_Order == "SSF"); EpiDsiBoostLocked(&d, &g_Io); CHECK(g_Order == "SSFH"); EpiDsiBoostEnd(nullptr, d.BoostStatus);
        CHECK(g_Order == "SSFHSSF" && g_Disk[L"EpiDsiBoost"] == 0 && g_Disk[L"EpiDsiBoostState"] == EPI_BOOST_STATE_ENDED && g_Disk[L"EpiDsiBoostLast"] == EPI_BOOST_DONE);
        CHECK(!EpiDsiBoostTakeRequest(nullptr, &st) && st == EPI_BOOST_NOT_REQUESTED);           // next boot: 60 Hz again
        g_Case = "default"; g_Reg.clear(); g_Order.clear(); CHECK(!EpiDsiBoostTakeRequest(nullptr, &st) && st == 0 && g_Order.empty());
        g_Case = "bad value"; reg(3, 0); CHECK(!EpiDsiBoostTakeRequest(nullptr, &st) && st == 0);
        g_Case = "flush fails"; reg(1, 0); g_FlushFails = true; CHECK(!EpiDsiBoostTakeRequest(nullptr, &st) && st == EPI_BOOST_R_REGISTRY);
        g_Case = "set fails"; reg(1, 0); g_SetFails = true; CHECK(!EpiDsiBoostTakeRequest(nullptr, &st) && st == EPI_BOOST_R_REGISTRY);
        g_Case = "persistent"; reg(2, EPI_BOOST_STATE_ENDED); CHECK(EpiDsiBoostTakeRequest(nullptr, &st)); CHECK(g_Disk[L"EpiDsiBoost"] == 2);
        EpiDsiBoostEnd(nullptr, EPI_BOOST_DONE); CHECK(g_Disk[L"EpiDsiBoost"] == 2);
        EpiDsiBoostEnd(nullptr, EPI_BOOST_R_MDP_CLOCK); CHECK(g_Disk[L"EpiDsiBoost"] == 2);     // refused: nothing happened
        EpiDsiBoostEnd(nullptr, EPI_BOOST_B_NO_FRAMES); CHECK(g_Disk[L"EpiDsiBoost"] == 0);     // rolled back: off
        g_Case = "persistent after a hang"; reg(2, EPI_BOOST_STATE_STARTED);
        CHECK(!EpiDsiBoostTakeRequest(nullptr, &st) && st == EPI_BOOST_R_UNFINISHED && g_Disk[L"EpiDsiBoost"] == 0);
        CHECK(!EpiDsiBoostTakeRequest(nullptr, &st) && st == EPI_BOOST_NOT_REQUESTED);
    }
    std::printf("dsi_boost_test: %s (%d failures)\n", g_Fail == 0 ? "PASS" : "FAIL", g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
