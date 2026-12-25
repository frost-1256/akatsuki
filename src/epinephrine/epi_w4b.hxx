// SPDX-License-Identifier: MIT
#pragma once
// W-4b: zero-copy hardware MDP VIG0 scanout flip (DPU 7.2 / SM7325).
// Verified by W-4b-0 (v147): apps SMMU (0x15000000) SMR[4]=0x84020900 -> CB4 SCTLR=0xE0 (M=0, bypass),
// VIG0 (MDSS+0x5000) scans out 1080x2400 ARGB8888 (stride 4320) from 0xE1000000 with INTF1 AUTOREFRESH ON.

#define EPI_W4B_VIG0_OFF       0x05000UL
#define EPI_W4B_VIG0_SIZE      0x00100UL
#define EPI_W4B_CTL0_OFF       0x16000UL
#define EPI_W4B_CTL0_SIZE      0x00100UL
#define EPI_W4B_INTF1_OFF      0x36000UL
#define EPI_W4B_INTF1_SIZE     0x00300UL

#define EPI_W4B_VIG0_SRC_SIZE  0x00UL
#define EPI_W4B_VIG0_SRC0_ADDR 0x14UL
#define EPI_W4B_VIG0_YSTRIDE0  0x24UL
#define EPI_W4B_CTL0_FLUSH     0x18UL
#define EPI_W4B_CTL0_FETCH_ACT 0xFCUL
#define EPI_W4B_INTF1_FRAME    0xACUL
#define EPI_W4B_INTF1_AUTOREF  0x2B4UL

#define EPI_W4B_WANT_SIZE      0x09600438UL // 2400<<16 | 1080
#define EPI_W4B_WANT_PITCH     4320UL       // 1080 * 4
#define EPI_W4B_WANT_WIDTH     1080UL
#define EPI_W4B_WANT_HEIGHT    2400UL
#define EPI_W4B_WANT_BYTES     (EPI_W4B_WANT_PITCH * EPI_W4B_WANT_HEIGHT)
#define EPI_W4B_BOOT_FB_PA     0xE1000000UL
#define EPI_W4B_CTL_FLUSH_VIG0 0x00000001UL // sspp_tbl[SSPP_VIG0] = BIT(0)
#define EPI_W4B_FETCH_VIG0_BIT 0x00010000UL // fetch_tbl[SSPP_VIG0] = BIT(16)

// PrecondMask bits when State == 3 (precond_fail)
#define EPI_W4B_PRE_NO_MDP     0x01UL
#define EPI_W4B_PRE_ABOVE_4G   0x02UL
#define EPI_W4B_PRE_MAP_FAIL   0x04UL
#define EPI_W4B_PRE_SRC_SIZE   0x08UL
#define EPI_W4B_PRE_YSTRIDE    0x10UL
#define EPI_W4B_PRE_BOOT_ADDR  0x20UL
#define EPI_W4B_PRE_PIPE_OFF   0x40UL
#define EPI_W4B_PRE_NO_AUTOREF 0x80UL

struct EPI_W4B_TRACE {
    ULONG     Version;         // 1
    ULONG     Bytes;           // 64
    ULONG     State;           // 0=off, 1=open, 2=closed, 3=precond_fail
    ULONG     PrecondMask;     // EPI_W4B_PRE_*
    ULONG     BootFbPa;        // 0xE1000000
    ULONG     VidMemPaLow;
    ULONG     VidMemPaHigh;
    ULONG     Flips;           // flip attempts to VidMem
    ULONG     Good;            // confirmed VidMem flips (flush cleared + frame advanced)
    ULONG     Timeouts;        // failed/timed-out flips
    ULONG     Restores;        // flips back to BootFbPa (fallback or close)
    ULONG     RestoreOk;       // 1 if last restore confirmed >=2 frames away from VidMem
    ULONG     LastPa;          // last programmed SRC0_ADDR
    ULONG     MaxUs;           // peak flip latency (us)
    ULONGLONG SumUs;           // total flip latency (us)
};
static_assert(sizeof(EPI_W4B_TRACE) == 64, "W-4b MDP flip trace ABI");

struct EPI_W4B_STATE {
    volatile ULONG* Vig0;
    volatile ULONG* Ctl0;
    volatile ULONG* Intf1;
    ULONG           BootFbPa;
    ULONG           CurrentPa;
    ULONG           CurrentOffset;
    BOOLEAN         Active;
    BOOLEAN         Disabled;
    BOOLEAN         SafeToFreeVidMem;
    EPI_W4B_TRACE   Trace;
};
