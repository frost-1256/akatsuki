// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - 60 / 90 / 120 Hz refresh rate tables and link arithmetic (RM692E5 on DSI0).
// Pure code: no kernel or WDK headers, so the same file builds into the driver and into tools/edid_test.
#pragma once

// The panel is a command mode panel: it raises TE at its own refresh rate, and the MDP (INTF1 autorefresh) sends one
// frame per TE. The rate is a panel register (page 0x40, 0xBD); resolution, porches and DSC are the same for all rates.
// Values: spacewar.dts, qcom,mdss_dsi_rm692e5_visionox_amoled_120hz_cmd, qcom,mdss-dsi-timing-switch-command.
struct EPI_REFRESH_RATE
{
    unsigned int  Hz;
    unsigned int  Bit;         // EPI_REFRESH_*
    unsigned char PanelCode;   // value of panel register 0xBD
    unsigned char SettleMs;    // wait after the switch
};

#define EPI_REFRESH_60          0x1u
#define EPI_REFRESH_90          0x2u
#define EPI_REFRESH_120         0x4u
#define EPI_REFRESH_ALL         0x7u
#define EPI_REFRESH_COUNT       3u
#define EPI_REFRESH_DEFAULT_HZ  60u     // the rate UEFI leaves the panel in

#define EPI_PANEL_REG_PAGE      0xFE
#define EPI_PANEL_REG_RATE      0xBD
#define EPI_PANEL_PAGE_RATE     0x40
#define EPI_PANEL_PAGE_USER     0x00

static const EPI_REFRESH_RATE g_EpiRefreshRates[EPI_REFRESH_COUNT] =
{
    {  60, EPI_REFRESH_60,  0x00, 34 },   // first: the preferred mode
    { 120, EPI_REFRESH_120, 0x07, 17 },
    {  90, EPI_REFRESH_90,  0x06, 23 },
};

inline const EPI_REFRESH_RATE* EpiRefreshFind(unsigned int Hz)
{
    for (unsigned int i = 0; i < EPI_REFRESH_COUNT; ++i)
    {
        if (g_EpiRefreshRates[i].Hz == Hz) { return &g_EpiRefreshRates[i]; }
    }
    return nullptr;
}

// VSyncFreq of a target mode -> 60 / 90 / 120, within 1 Hz (59.94 and the truncated EDID clocks match).
// 0: unspecified or not one of the rates.
inline unsigned int EpiRefreshFromFrequency(unsigned int Numerator, unsigned int Denominator)
{
    if (Numerator == 0 || Denominator == 0) { return 0; }
    const unsigned long long mhz = (unsigned long long)Numerator * 1000 / Denominator;
    for (unsigned int i = 0; i < EPI_REFRESH_COUNT; ++i)
    {
        const unsigned long long want = (unsigned long long)g_EpiRefreshRates[i].Hz * 1000;
        const unsigned long long diff = mhz > want ? mhz - want : want - mhz;
        if (diff <= 1000) { return g_EpiRefreshRates[i].Hz; }
    }
    return 0;
}

// DCS short write with one parameter (data type 0x15, VC0) in the MSM command DMA memory format:
// parameter bytes, data type, flags (0x80 = last packet).
inline void EpiRefreshEncodeDcs(unsigned char Packet[4], unsigned char Reg, unsigned char Value)
{
    Packet[0] = Reg;
    Packet[1] = Value;
    Packet[2] = 0x15;
    Packet[3] = 0x80;
}

// ---- INTF1 tear check ----
// SYNC_CONFIG_VSYNC (INTF1 + 0x288): bits 18:0 = 19.2 MHz clocks per line of the read pointer that models the panel
// scan, bit 19 = counter enable, bit 20 = external TE resets the counter. UEFI leaves 0x00180085: 133 = 19.2 MHz /
// (2400 lines * 60 Hz).
#define EPI_TE_COUNT_MASK       0x0007FFFFu
#define EPI_TE_ENABLED          0x00180000u
#define EPI_TE_CLOCK_HZ         19200000u

inline unsigned int EpiRefreshTeConfig(unsigned int Old, unsigned int Lines, unsigned int Hz)
{
    if (Lines == 0 || Hz == 0) { return Old; }
    return (Old & ~EPI_TE_COUNT_MASK) | ((EPI_TE_CLOCK_HZ / (Lines * Hz)) & EPI_TE_COUNT_MASK);
}

// ---- DSI link ----
// Bit clock per lane in kHz from the 5 nm DSI PHY PLL: VCO = 2 * 19.2 MHz * (dec + frac / 2^18), then the PLL output
// divider (2^n) and the PHY bit clock divider. 0: not usable.
inline unsigned int EpiRefreshBitClockKhz(unsigned int Dec, unsigned int FracLow, unsigned int FracMid,
                                          unsigned int FracHigh, unsigned int OutDiv, unsigned int ClkCfg0)
{
    const unsigned int bitDiv = ClkCfg0 & 0xF;
    if ((Dec & 0xFF) == 0 || bitDiv == 0) { return 0; }
    const unsigned long long frac = (FracLow & 0xFF) | ((FracMid & 0xFF) << 8) | ((FracHigh & 0x3) << 16);
    const unsigned long long vcoKhz = 38400ull * (Dec & 0xFF) + ((38400ull * frac) >> 18);
    return (unsigned int)((vcoKhz >> (OutDiv & 3)) / bitDiv);
}

// Time to send one frame: one long packet per line (word count + 4 byte header + 2 byte CRC) over the lanes.
// Stream0Ctrl = DSI + 0x58 (word count in 31:16), Stream0Total = DSI + 0x5C (lines in 31:16). 0: not usable.
inline unsigned int EpiRefreshTransferUs(unsigned int BitClockKhz, unsigned int Lanes,
                                         unsigned int Stream0Ctrl, unsigned int Stream0Total)
{
    const unsigned int words = Stream0Ctrl >> 16, lines = Stream0Total >> 16;
    if (BitClockKhz == 0 || Lanes == 0 || words == 0 || lines == 0) { return 0; }
    const unsigned long long byteClocks = (words + 6ull + Lanes - 1) / Lanes;
    return (unsigned int)((byteClocks * lines * 8 * 1000 + BitClockKhz - 1) / BitClockKhz);
}

// Rates whose frame fits into the TE period. A frame that takes longer misses the next TE: the panel would then get a
// frame every second TE only (90 Hz: 45 frames/s) and scan out a half-written one. 60 Hz is what UEFI set up: always.
#define EPI_REFRESH_MAX_LOAD_PERCENT 95u

inline unsigned int EpiRefreshLinkMask(unsigned int TransferUs)
{
    unsigned int mask = EPI_REFRESH_60;
    if (TransferUs == 0) { return mask; }
    for (unsigned int i = 0; i < EPI_REFRESH_COUNT; ++i)
    {
        if ((unsigned long long)TransferUs * g_EpiRefreshRates[i].Hz <= 10000ull * EPI_REFRESH_MAX_LOAD_PERCENT)
        {
            mask |= g_EpiRefreshRates[i].Bit;
        }
    }
    return mask;
}
