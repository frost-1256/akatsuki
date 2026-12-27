// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - DSI0 link speed-up 343.5 -> 687 Mbit/s per lane: values and arithmetic. Pure code,
// also used by the host tests.
//
// UEFI runs the DSI PLL at a 687.0 MHz VCO and divides it by 2. With the divider at 1 the VCO stays the same and every
// link clock doubles: byte clock (bit clock / 8) 42.9 -> 85.9 MHz, pixel clock (bit clock / 2 / 3) 57.3 -> 114.5 MHz.
// The DISP_CC dividers of both are 1, so nothing changes there. The D-PHY timings are counted in byte clocks and have to
// change with the rate.
#pragma once

// TIMING_CTRL_0..13. Both sets come out of the same formula (dsi_boost_test.cxx): 343.5 Mbit/s gives exactly what UEFI
// has programmed.
static const unsigned char g_EpiPhyTimingUefi[14] =
    { 0x00, 0x0E, 0x03, 0x03, 0x1E, 0x1D, 0x04, 0x04, 0x02, 0x02, 0x04, 0x00, 0x0E, 0x14 };
static const unsigned char g_EpiPhyTiming687[14] =
    { 0x00, 0x18, 0x06, 0x06, 0x21, 0x20, 0x06, 0x06, 0x04, 0x02, 0x04, 0x00, 0x16, 0x16 };

#define EPI_BOOST_LINK_KHZ      343500u     // before
#define EPI_BOOST_LINK_TOL_KHZ  500u
#define EPI_PANEL_WIDTH         1080u

// DsiBoostStatus (EpiDiag, and Device Parameters\EpiDsiBoostLast after an attempt)
#define EPI_BOOST_NOT_REQUESTED 0x00u       // read-only audit
#define EPI_BOOST_DONE          0x01u       // link at 687 Mbit/s, frames verified
#define EPI_BOOST_ALREADY       0x02u       // link was at 687 Mbit/s (driver started again without a reboot)
// Refused, no register written:
#define EPI_BOOST_R_REGISTRY    0x10u       // the request could not be cleared on disk first
#define EPI_BOOST_R_MAP         0x11u
#define EPI_BOOST_R_DSI         0x12u       // DSI0 not in the UEFI state (DsiBoostDetail: offset)
#define EPI_BOOST_R_PHY         0x13u       // PHY / PLL not in the UEFI state (offset; PLL + 0x500)
#define EPI_BOOST_R_INTF        0x14u       // tear check / autorefresh not in the UEFI state (offset)
#define EPI_BOOST_R_MDP_CLOCK   0x15u       // MDP clock unknown or too slow (needed kHz)
#define EPI_BOOST_R_NO_FRAMES   0x16u       // no frames before the change (frames seen)
#define EPI_BOOST_R_UNFINISHED  0x17u       // persistent mode: the last attempt never finished; switched off
// Frames stopped and started again, clocks not touched:
#define EPI_BOOST_A_NOT_IDLE    0x20u
// Rolled back to 343.5 Mbit/s, frames verified:
#define EPI_BOOST_B_READBACK    0x30u
#define EPI_BOOST_B_NO_LOCK     0x31u
#define EPI_BOOST_B_NO_FRAMES   0x32u       // (frames seen)
#define EPI_BOOST_B_FIFO        0x33u       // overflow / underflow (DSI_FIFO_STATUS)
#define EPI_BOOST_B_FIRST       0x30u
// Rolled back, but no frames: the picture is frozen until the next boot. 0x40 | (reason & 0xF)
#define EPI_BOOST_FAILED        0x40u

// DsiBoostStep: how far the attempt came
#define EPI_BOOST_S_CHECK       1u
#define EPI_BOOST_S_QUIESCE     2u
#define EPI_BOOST_S_PLL         3u
#define EPI_BOOST_S_RESUME      4u
#define EPI_BOOST_S_VERIFY      5u
#define EPI_BOOST_S_ROLLBACK    6u
#define EPI_BOOST_S_END         7u

// Device Parameters\EpiDsiBoostState
#define EPI_BOOST_STATE_STARTED 1u
#define EPI_BOOST_STATE_ENDED   2u

// MDP core clock in kHz: DISP_CC RCG source 1 = PLL0 (19.2 MHz * (L + alpha / 2^16)), 4 = GPLL0 600 MHz, 0 = XO.
// 0: PLL0 not locked, or another source.
inline unsigned int EpiMdpClockKhz(unsigned int PllMode, unsigned int PllL, unsigned int PllAlpha, unsigned int MdpCfg)
{
    const unsigned int src = (MdpCfg >> 8) & 7, div = MdpCfg & 0x1F;   // divide by (div + 1) / 2, 0 = bypass
    unsigned long long khz = 0;
    if (src == 0) { khz = 19200; }
    else if (src == 4) { khz = 600000; }
    else if (src == 1 && (PllMode & 0x80000000u) != 0)
    {
        khz = 19200ull * (PllL & 0xFFFF) + ((19200ull * (PllAlpha & 0xFFFF)) >> 16);
    }
    return (unsigned int)(div == 0 ? khz : khz * 2 / (div + 1));
}

// The MDP makes one pixel per clock, 5 % for blanking. It has to keep up with the link inside a line, or the DSI FIFO
// runs empty: 1080 pixels in the 3.17 us of a line at 687 Mbit/s = 358 MHz.
inline unsigned int EpiMdpClockNeededKhz(unsigned int Lines, unsigned int TransferUs)
{
    return TransferUs == 0 ? 0xFFFFFFFFu : (unsigned int)(1050ull * EPI_PANEL_WIDTH * Lines / TransferUs);
}

// Time the MDP needs for a frame. 0: clock unknown.
inline unsigned int EpiMdpFrameUs(unsigned int Lines, unsigned int MdpKhz)
{
    return MdpKhz == 0 ? 0 : (unsigned int)(1050ull * EPI_PANEL_WIDTH * Lines / MdpKhz);
}
