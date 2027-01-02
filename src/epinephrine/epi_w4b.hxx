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
    ULONG     Version;         // 2
    ULONG     Bytes;           // 72 (version 1: 64, without the fields after SumUs)
    ULONG     State;           // 0=off, 1=open, 2=closed, 3=precond_fail
    ULONG     PrecondMask;     // EPI_W4B_PRE_*
    ULONG     BootFbPa;        // 0xE1000000
    ULONG     VidMemPaLow;
    ULONG     VidMemPaHigh;
    ULONG     Flips;           // flip attempts to VidMem
    ULONG     Good;            // completed VidMem flips (a frame started after the flush)
    ULONG     Timeouts;        // failed/timed-out flips
    ULONG     Restores;        // flips back to BootFbPa (fallback or close)
    ULONG     RestoreOk;       // 1 if last restore confirmed >=2 frames away from VidMem
    ULONG     LastPa;          // last programmed SRC0_ADDR
    ULONG     MaxUs;           // peak latency of the IsrGood flips, programmed to completed (us)
    ULONGLONG SumUs;           // total latency of the IsrGood flips (us)
    ULONG     IsrGood;         // flips of Good that the VSync report completed (the others: the worker)
    ULONG     IsrSameFrame;    // VSync reports that found the frame counter unchanged
};
static_assert(sizeof(EPI_W4B_TRACE) == 72, "W-4b MDP flip trace ABI");

// The panel is a command mode panel with autorefresh (INTF_1 +0x2B4), and its frames start late: the tearing signal
// advances the frame counter and raises the frame interrupt, and about 1.45 ms later (measured; START_POS = 2400) the
// MDP starts to fetch and takes the flushed registers, which clears the flush bit. So a flip that was flushed before
// the frame counter advanced is shown by that frame, and the frame before has been fetched completely: the interrupt
// can report it although the flush bit is normally still set. To wait for the bit would report it one frame late.
//
// A programmed flip is pending until the frame counter has advanced. The VSync report completes it at DIRQL; a thread
// that holds ScanLock does so when it needs the registers before that. Whoever changes PENDING to CLAIMED may use the
// Pending* fields and the registers, so nothing touches them any more once the state is IDLE and no flip is started.
#define EPI_W4B_IDLE           0L
#define EPI_W4B_PENDING        1L
#define EPI_W4B_CLAIMED        2L
#define EPI_W4B_TIMEOUT_MS     60UL
#define EPI_W4B_CLAIM_100NS    1000ULL // 100 us: a thread spins this long for a claim of the VSync report, then it is busy
#define EPI_W4B_BUSY_MS        10UL    // and tries again for this long where a busy flip would be taken for a failure
#define EPI_W4B_STUCK_FRAMES   4UL     // flush bit still set this many frames after the flip: it is not latched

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
    volatile LONG   Pending;         // EPI_W4B_IDLE / PENDING / CLAIMED
    ULONG           PendingFrame;    // frame counter just after the last flip was flushed
    LONGLONG        PendingAddress;  // primary address to report with DXGK_INTERRUPT_CRTC_VSYNC
    ULONGLONG       PendingPresentId; // PresentId to report with CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2
    ULONGLONG       PendingAt;       // interrupt time (100 ns)
    EPI_W4B_TRACE   Trace;
};
