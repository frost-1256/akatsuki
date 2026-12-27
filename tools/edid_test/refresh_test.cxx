// SPDX-License-Identifier: MIT
// Host test: refresh rate tables, mode matching, DSI link arithmetic (epi_refresh.hxx) and the DCS sequence with its
// failure paths (epi_dsi_refresh.inc) against a model of the panel. Register values: UEFI state read on the phone
// (MdssSnap run5_v13_pre_20261107, EpiHwSnapshot).
#include <cstdint>
#include <cstdio>
#include <sal.h>
#include <string>
#include <vector>

#include "dsi_shim.hxx"

static int g_Fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_Fail; } } while (0)

static ULONG Rd(volatile ULONG* b, ULONG off) { return b[off / 4]; }
static VOID Wr(volatile ULONG* b, ULONG off, ULONG v) { b[off / 4] = v; }
static ULONG WaitBits(volatile ULONG* b, ULONG off, ULONG mask, ULONG want, ULONG)
{ return (Rd(b, off) & mask) == want ? 0 : MAXULONG; }

// Panel model: register page and 0xBD on page 0x40.
static UCHAR g_Page, g_Rate; static ULONG g_DelayMs; static std::string g_Log;
static std::vector<NTSTATUS> g_Script; static size_t g_Send;   // status of the n-th send, success after the end
static VOID EpiDsiDelayMs(ULONG Ms) { g_DelayMs += Ms; }
static NTSTATUS EpiDsiCommitDmaLocked(EPI_DSI* d, ULONG Len)
{
    CHECK(g_Locked == 1); CHECK(Len == 4); CHECK(d->Buf[2] == 0x15); CHECK(d->Buf[3] == 0x80);
    const NTSTATUS st = g_Send < g_Script.size() ? g_Script[g_Send] : STATUS_SUCCESS; ++g_Send;
    if (st == STATUS_IO_TIMEOUT) { d->Ready = FALSE; d->DmaTimedOut = TRUE; }
    if (!NT_SUCCESS(st)) { return st; }
    char t[16]; std::snprintf(t, sizeof(t), "%02X%02X ", d->Buf[0], d->Buf[1]); g_Log += t;
    if (d->Buf[0] == 0xFE) { g_Page = d->Buf[1]; }
    else if (d->Buf[0] == 0xBD) { CHECK(g_Page == 0x40); g_Rate = d->Buf[1]; }
    else { CHECK(!"unexpected command"); }
    return st;
}
#include "../../src/epinephrine/epi_dsi_refresh.inc"

static ULONG g_Regs[0x100], g_Phy[0x80], g_Pll[0xA0], g_Tear; static UCHAR g_Buf[16];
static EPI_DSI Make(ULONG Mode, ULONG OutDiv)
{
    g_Page = 0; g_Rate = 0; g_DelayMs = 0; g_Log.clear(); g_Script.clear(); g_Send = 0; g_Tear = 0x00180085;
    g_Regs[DSI_CTRL / 4] = 0x1F5; g_Regs[DSI_STATUS0 / 4] = 0;
    g_Regs[DSI_STREAM0_CTRL / 4] = 0x04390039; g_Regs[DSI_STREAM0_TOTAL / 4] = 0x096000B4;
    g_Phy[DSI_PHY_CLK_CFG0 / 4] = 0x31;
    g_Pll[DSI_PLL_DEC / 4] = 0x11; g_Pll[DSI_PLL_FRAC_LOW / 4] = 0x07; g_Pll[DSI_PLL_FRAC_MID / 4] = 0x90;
    g_Pll[DSI_PLL_FRAC_HIGH / 4] = 0x03; g_Pll[DSI_PLL_OUTDIV / 4] = OutDiv; g_Pll[DSI_PLL_STATUS / 4] = 0x51;
    EPI_DSI d = {};
    d.Regs = g_Regs; d.Buf = g_Buf; d.Ready = TRUE; d.Tear = &g_Tear;
    d.ActiveRefreshHz = d.PanelRefreshHz = 60;
    EpiDsiReadLink(&d, g_Phy, g_Pll);
    d.RefreshMode = Mode;
    d.RefreshMask = Mode == 0 ? 0 : Mode == 2 ? EPI_REFRESH_ALL : d.LinkMask;   // as EpiDsiStartRefresh
    return d;
}
static VOID Wake(EPI_DSI* d) { ExAcquireFastMutex(&d->Lock); d->PanelOff = FALSE; EpiDsiWakeRefreshLocked(d); ExReleaseFastMutex(&d->Lock); }
static VOID Stop(EPI_DSI* d) { ExAcquireFastMutex(&d->Lock); EpiDsiStopRefreshLocked(d); ExReleaseFastMutex(&d->Lock); }

int main()
{
    // DTS qcom,mdss-dsi-timing-switch-command
    const struct { ULONG Hz; UCHAR Code; ULONG Wait; } dts[] = { { 60, 0x00, 0x22 }, { 90, 0x06, 0x17 }, { 120, 0x07, 0x11 } };
    for (const auto& r : dts)
    {
        const EPI_REFRESH_RATE* e = EpiRefreshFind(r.Hz);
        CHECK(e != nullptr && e->PanelCode == r.Code && e->SettleMs == r.Wait);
    }
    CHECK(g_EpiRefreshRates[0].Hz == 60); CHECK(EpiRefreshFind(0) == nullptr); CHECK(EpiRefreshFind(144) == nullptr);
    UCHAR p[4]; EpiRefreshEncodeDcs(p, 0xFE, 0x40);
    CHECK(p[0] == 0xFE && p[1] == 0x40 && p[2] == 0x15 && p[3] == 0x80);

    // Mode matching
    CHECK(EpiRefreshFromFrequency(60000, 1000) == 60); CHECK(EpiRefreshFromFrequency(90000, 1000) == 90);
    CHECK(EpiRefreshFromFrequency(120000, 1000) == 120); CHECK(EpiRefreshFromFrequency(120, 1) == 120);
    CHECK(EpiRefreshFromFrequency(60000, 1001) == 60); CHECK(EpiRefreshFromFrequency(120000, 1001) == 120);
    CHECK(EpiRefreshFromFrequency(173810000, 1181 * 2453) == 60);   // EDID: truncated pixel clock / total
    CHECK(EpiRefreshFromFrequency(260720000, 1181 * 2453) == 90); CHECK(EpiRefreshFromFrequency(347630000, 1181 * 2453) == 120);
    CHECK(EpiRefreshFromFrequency(75, 1) == 0); CHECK(EpiRefreshFromFrequency(0, 0) == 0); CHECK(EpiRefreshFromFrequency(60, 0) == 0);
    CHECK(EpiRefreshFromFrequency(0xFFFFFFFE, 0xFFFFFFFE) == 0);    // D3DKMDT_FREQUENCY_NOTSPECIFIED

    // Tear check: UEFI's own value for 60 Hz comes out again
    CHECK(EpiRefreshTeConfig(0x00180085, 2400, 60) == 0x00180085); CHECK(EpiRefreshTeConfig(0x00180085, 2400, 90) == 0x00180058);
    CHECK(EpiRefreshTeConfig(0x00180085, 2400, 120) == 0x00180042); CHECK(EpiRefreshTeConfig(0x00180042, 2400, 60) == 0x00180085);
    CHECK(EpiRefreshTeConfig(0x00180085, 0, 60) == 0x00180085);

    // Link: UEFI state = 343.5 Mbit/s per lane, 15.2 ms per frame (measured on the phone: about 15.2 ms): 60 Hz only
    {
        EPI_DSI d = Make(1, 1);
        CHECK(d.LinkKhz / 100 == 3435 || d.LinkKhz / 100 == 3434); CHECK(d.TransferUs >= 15190 && d.TransferUs <= 15220);
        CHECK(d.Lines == 2400); CHECK(d.LinkMask == EPI_REFRESH_60);
        std::printf("UEFI link: %u kHz, frame %u us, mask %X\n", d.LinkKhz, d.TransferUs, d.LinkMask);
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_NOT_SUPPORTED); CHECK(EpiDsiSetRefreshRate(&d, 90) == STATUS_NOT_SUPPORTED);
        CHECK(EpiDsiSetRefreshRate(&d, 60) == STATUS_SUCCESS); CHECK(g_Log.empty() && d.RefreshFails == 2 && d.ActiveRefreshHz == 60);
        g_Pll[DSI_PLL_STATUS / 4] = 0x50; EpiDsiReadLink(&d, g_Phy, g_Pll);   // PLL not locked
        CHECK(d.LinkKhz == 0 && d.TransferUs == 0 && d.LinkMask == EPI_REFRESH_60);
        EPI_DSI f = Make(1, 0);                                                // 687 Mbit/s per lane
        CHECK(f.TransferUs >= 7595 && f.TransferUs <= 7610); CHECK(f.LinkMask == EPI_REFRESH_ALL);
        CHECK(EpiRefreshLinkMask(EpiRefreshTransferUs(897000, 4, 0x04390039, 0x096000B4)) == EPI_REFRESH_ALL);   // DTS clock
        CHECK(EpiRefreshLinkMask(10000) == (EPI_REFRESH_60 | EPI_REFRESH_90)); CHECK(EpiRefreshLinkMask(0) == EPI_REFRESH_60);
        CHECK(EpiRefreshBitClockKhz(0, 0, 0, 0, 0, 1) == 0); CHECK(EpiRefreshBitClockKhz(17, 0, 0, 0, 0, 0) == 0);
        CHECK(EpiRefreshTransferUs(0, 4, 1, 1) == 0); CHECK(EpiRefreshTransferUs(1, 0, 1, 1) == 0);
    }
    // Every transition: exact commands, wait, tear check
    {
        EPI_DSI d = Make(1, 0);
        const struct { ULONG Hz; const char* Log; ULONG Wait, Te; } steps[] = {
            { 120, "FE40 BD07 FE00 ", 17, 0x00180042 }, { 90, "FE40 BD06 FE00 ", 23, 0x00180058 },
            { 60, "FE40 BD00 FE00 ", 34, 0x00180085 }, { 90, "FE40 BD06 FE00 ", 23, 0x00180058 },
            { 120, "FE40 BD07 FE00 ", 17, 0x00180042 }, { 60, "FE40 BD00 FE00 ", 34, 0x00180085 } };
        ULONG n = 0;
        for (const auto& s : steps)
        {
            g_Log.clear(); g_DelayMs = 0;
            CHECK(EpiDsiSetRefreshRate(&d, s.Hz) == STATUS_SUCCESS); CHECK(g_Log == s.Log); CHECK(g_DelayMs == s.Wait);
            CHECK(g_Tear == s.Te && d.TeConfig == s.Te); CHECK(d.ActiveRefreshHz == s.Hz && d.PanelRefreshHz == s.Hz);
            CHECK(d.RefreshSwitches == ++n && g_Page == 0);
            g_Log.clear(); CHECK(EpiDsiSetRefreshRate(&d, s.Hz) == STATUS_SUCCESS); CHECK(g_Log.empty());   // same rate: nothing sent
        }
        CHECK(d.RefreshFails == 0 && g_Locked == 0);
        CHECK(EpiDsiSetRefreshRate(&d, 75) == STATUS_NOT_SUPPORTED); CHECK(g_Locked == 0);
    }
    // Kill switch
    {
        EPI_DSI d = Make(0, 0);
        CHECK(EpiDsiSetRefreshRate(&d, 60) == STATUS_SUCCESS); CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_NOT_SUPPORTED);
        Wake(&d); Stop(&d); CHECK(g_Log.empty() && g_Tear == 0x00180085);
    }
    // Forced on the slow link: the panel is switched, the tear check is left alone
    {
        EPI_DSI d = Make(2, 1);
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_SUCCESS); CHECK(g_Rate == 7 && g_Tear == 0x00180085 && d.TeWrites == 0);
    }
    // Sleep: 120 Hz comes back on wake; a change while off is sent on wake, also down to 60 Hz; pure 60 Hz sends nothing
    {
        EPI_DSI d = Make(1, 0);
        Wake(&d); CHECK(g_Log.empty() && d.RefreshSwitches == 0);
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_SUCCESS);
        d.PanelOff = TRUE; g_Log.clear(); Wake(&d); CHECK(g_Log == "FE40 BD07 FE00 ");
        d.PanelOff = TRUE; g_Log.clear(); CHECK(EpiDsiSetRefreshRate(&d, 60) == STATUS_SUCCESS); CHECK(g_Log.empty());
        Wake(&d); CHECK(g_Log == "FE40 BD00 FE00 " && d.PanelRefreshHz == 60);
        g_Log.clear(); Wake(&d); CHECK(g_Log.empty());
    }
    // Driver stop puts 60 Hz back
    {
        EPI_DSI d = Make(1, 0);
        CHECK(EpiDsiSetRefreshRate(&d, 90) == STATUS_SUCCESS); Stop(&d);
        CHECK(g_Rate == 0 && g_Page == 0 && g_Tear == 0x00180085);
        g_Log.clear(); Stop(&d); CHECK(g_Log.empty());
    }
    // Failures. Busy before the first command: nothing changed, the next commit tries again
    {
        EPI_DSI d = Make(1, 0); g_Script = { STATUS_DEVICE_BUSY };
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_DEVICE_BUSY); CHECK(d.ActiveRefreshHz == 60 && d.PanelRefreshHz == 60 && !d.PageDirty);
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_SUCCESS); CHECK(d.RefreshFails == 1 && d.RefreshSwitches == 1);
    }
    // Busy at the rate: the page is restored. Busy at the page: retried
    {
        EPI_DSI d = Make(1, 0); g_Script = { 0, STATUS_DEVICE_BUSY };
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_DEVICE_BUSY); CHECK(g_Page == 0 && !d.PageDirty && g_Rate == 0 && d.PanelRefreshHz == 60);
        d = Make(1, 0); g_Script = { 0, 0, STATUS_DEVICE_BUSY, STATUS_DEVICE_BUSY };
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_SUCCESS); CHECK(g_Page == 0 && !d.PageDirty);
        d = Make(1, 0); g_Script = { 0, 0, STATUS_DEVICE_BUSY, STATUS_DEVICE_BUSY, STATUS_DEVICE_BUSY };
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_DEVICE_BUSY); CHECK(g_Page == 0x40 && d.PageDirty);
        ExAcquireFastMutex(&d.Lock); CHECK(EpiDsiUserPageLocked(&d) == STATUS_SUCCESS); ExReleaseFastMutex(&d.Lock);   // before the next command
        CHECK(g_Page == 0 && !d.PageDirty);
    }
    // DMA timeout: DSI0 is not used any more
    {
        EPI_DSI d = Make(1, 0); g_Script = { 0, STATUS_IO_TIMEOUT };
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_IO_TIMEOUT); CHECK(g_Send == 2 && d.PanelRefreshHz == 0 && d.PageDirty && d.DmaTimedOut);
        CHECK(EpiDsiSetRefreshRate(&d, 60) == STATUS_DEVICE_NOT_READY); CHECK(g_Send == 2 && g_Locked == 0);
        Stop(&d); CHECK(g_Send == 2);
    }
    // Tear check in an unexpected state, or the MDP never idle: not written
    {
        EPI_DSI d = Make(1, 0); g_Tear = 0x00080085;
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_SUCCESS); CHECK(g_Tear == 0x00080085 && d.TeWrites == 0);
        d = Make(1, 0); g_Regs[DSI_STATUS0 / 4] = DSI_STATUS0_MDP_BUSY;
        CHECK(EpiDsiSetRefreshRate(&d, 120) == STATUS_SUCCESS); CHECK(g_Tear == 0x00180085 && d.TeWrites == 0);
    }
    std::printf("refresh_test: %s (%d failures)\n", g_Fail == 0 ? "PASS" : "FAIL", g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
