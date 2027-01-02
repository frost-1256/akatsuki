// SPDX-License-Identifier: MIT
// Host unit tests for W-4b hardware MDP VIG0 zero-copy flip protocol (epi_w4b.hxx / epi_w4b.inc).

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>

typedef uint8_t  BOOLEAN;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int64_t  LONGLONG;
typedef int32_t  LONG;
typedef void     VOID;
#define TRUE  1
#define FALSE 0
#ifndef _In_
#define _In_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#ifndef _In_opt_
#define _In_opt_
#endif
#ifndef __forceinline
#define __forceinline inline
#endif

union LARGE_INTEGER { LONGLONG QuadPart; };
enum { KernelMode = 0 };

static ULONG g_Vig0[0x100 / 4];
static ULONG g_Ctl0[0x100 / 4];
static ULONG g_Intf1[0x300 / 4];
static ULONG g_AutoClearAfterMs = 2;
static ULONG g_FrameEveryMs = 2;
static ULONG g_MsElapsed = 0;
static ULONGLONG g_Now = 0;                // interrupt time, 100 ns
static VOID (*g_OnAccess)(VOID) = nullptr; // a VSync report between two steps of a thread

static VOID Interleave(VOID)
{
    VOID (*const hook)(VOID) = g_OnAccess;
    g_OnAccess = nullptr;                  // not from inside the report itself
    if (hook != nullptr) { hook(); }
    g_OnAccess = hook;
}
static ULONG READ_REGISTER_ULONG(volatile ULONG* Reg) { Interleave(); return *Reg; }
static VOID WRITE_REGISTER_ULONG(volatile ULONG* Reg, ULONG Val) { *Reg = Val; Interleave(); }
static VOID KeMemoryBarrier(VOID) {}
static ULONG g_Yields = 0, g_ReleaseAtYield = 0;   // the VSync report ends its claim after so many spins; 0: never
static volatile LONG* g_Claim = nullptr;
static VOID YieldProcessor(VOID);
static ULONGLONG KeQueryInterruptTimePrecise(ULONGLONG* Qpc) { *Qpc = g_Now; return g_Now; }
static LONG InterlockedExchange(volatile LONG* P, LONG V) { const LONG old = *P; *P = V; return old; }
static LONG InterlockedCompareExchange(volatile LONG* P, LONG V, LONG C) { const LONG old = *P; if (old == C) { *P = V; } return old; }
static LONGLONG InterlockedExchange64(volatile LONGLONG* P, LONGLONG V) { const LONGLONG old = *P; *P = V; return old; }
static LONGLONG InterlockedCompareExchange64(volatile LONGLONG* P, LONGLONG V, LONGLONG C) { const LONGLONG old = *P; if (old == C) { *P = V; } return old; }
static VOID KeDelayExecutionThread(int, BOOLEAN, LARGE_INTEGER*)
{
    ++g_MsElapsed;
    if (g_AutoClearAfterMs != 0 && g_MsElapsed >= g_AutoClearAfterMs)
    {
        g_Ctl0[0x18 / 4] &= ~1UL;
    }
    if (g_FrameEveryMs != 0 && (g_MsElapsed % g_FrameEveryMs) == 0)
    {
        g_Intf1[0xAC / 4] += 1;
    }
}

#define EPI_W4B_HOST_TEST 1
#include "../../src/epinephrine/epi_w4b.hxx"
#include "../../src/epinephrine/epi_w4b.inc"

static int g_Fail = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++g_Fail; } } while (0)

static VOID ResetHw(VOID)
{
    std::memset(g_Vig0, 0, sizeof(g_Vig0));
    std::memset(g_Ctl0, 0, sizeof(g_Ctl0));
    std::memset(g_Intf1, 0, sizeof(g_Intf1));
    g_Vig0[EPI_W4B_VIG0_SRC_SIZE / 4] = EPI_W4B_WANT_SIZE;
    g_Vig0[EPI_W4B_VIG0_YSTRIDE0 / 4] = EPI_W4B_WANT_PITCH;
    g_Vig0[EPI_W4B_VIG0_SRC0_ADDR / 4] = EPI_W4B_BOOT_FB_PA;
    g_Ctl0[EPI_W4B_CTL0_FETCH_ACT / 4] = EPI_W4B_FETCH_VIG0_BIT;
    g_Intf1[EPI_W4B_INTF1_AUTOREF / 4] = 0x80000001UL;
    g_Intf1[EPI_W4B_INTF1_FRAME / 4] = 100;
    g_AutoClearAfterMs = 2;
    g_FrameEveryMs = 2;
    g_MsElapsed = 0;
    g_OnAccess = nullptr;
    g_Yields = g_ReleaseAtYield = 0; g_Claim = nullptr;
}
static VOID YieldProcessor(VOID)
{
    g_Now += 10;   // 1 us
    if (++g_Yields == g_ReleaseAtYield) { *g_Claim = EPI_W4B_PENDING; }
    if (g_Yields > 1000000UL) { std::printf("FAIL: endless spin\n"); std::exit(1); }
}

static EPI_W4B_STATE g_S;
static volatile LONGLONG g_Crtc = 0;
static ULONG g_Reports = 0, g_EarlyReports = 0;

static VOID ResetFlip(VOID)
{
    ResetHw();
    g_S = {};
    g_S.Vig0 = g_Vig0; g_S.Ctl0 = g_Ctl0; g_S.Intf1 = g_Intf1;
    g_S.BootFbPa = EPI_W4B_BOOT_FB_PA; g_S.CurrentPa = EPI_W4B_BOOT_FB_PA;
    g_Crtc = 0x1000;
    g_Reports = 0; g_EarlyReports = 0;
}
// The frame starts (counter, interrupt); 1.45 ms later the hardware takes the address and clears the flush bit.
static VOID HwFrame(VOID) { g_Intf1[EPI_W4B_INTF1_FRAME / 4] += 1; }
static VOID HwLatch(VOID) { g_Ctl0[EPI_W4B_CTL0_FLUSH / 4] &= ~EPI_W4B_CTL_FLUSH_VIG0; }
static VOID VsyncReport(VOID)
{
    ++g_Reports;
    EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE);
    if (g_Crtc != 0x1000) { ++g_EarlyReports; }
}

// Flips that the VSync report completes: the worker programs them and goes on.
static VOID AsyncFlipTests(VOID)
{
    const ULONG pa1 = 0x90000000UL, pa2 = 0x90800000UL;

    // The worker does not wait, and a report before the frame start does not show the new address.
    ResetFlip();
    g_Now = 1000000;
    EpiW4bBeginFlip(&g_S, pa1, 0x2000);
    CHECK(g_MsElapsed == 0, "programming a flip does not wait");
    CHECK(g_S.Pending == EPI_W4B_PENDING && g_S.CurrentPa == pa1, "flip pending");
    CHECK(g_Vig0[EPI_W4B_VIG0_SRC0_ADDR / 4] == pa1, "async flip: address written");
    CHECK((g_Ctl0[EPI_W4B_CTL0_FLUSH / 4] & 1UL) == 1, "async flip: flush written");
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE) == FALSE, "report before the frame start");
    CHECK(g_Crtc == 0x1000 && g_S.Pending == EPI_W4B_PENDING, "old address still reported");
    CHECK(g_S.Trace.IsrSameFrame == 1, "early report counted");

    // The report of the next frame shows the new address, once, although the hardware latches it only 1.45 ms later:
    // waiting for the flush bit halves the frame rate.
    HwFrame();
    CHECK((g_Ctl0[EPI_W4B_CTL0_FLUSH / 4] & 1UL) == 1, "not latched yet at the frame interrupt");
    g_Now += 80000;   // 8 ms
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE) == TRUE, "report after the frame start");
    CHECK(g_Crtc == 0x2000 && g_S.Pending == EPI_W4B_IDLE, "new address reported");
    CHECK(g_S.Trace.Good == 1 && g_S.Trace.IsrGood == 1, "flip counted once");
    CHECK(g_S.Trace.MaxUs == 8000 && g_S.Trace.SumUs == 8000, "flip latency");
    HwLatch();
    HwFrame();
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE) == TRUE && g_S.Trace.Good == 1, "idle report does nothing");

    // Flushed after the interrupt but before the latch: shown by the current frame, whose report is over.
    ResetFlip();
    EpiW4bBeginFlip(&g_S, pa1, 0x2000);
    HwLatch();
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE) == FALSE && g_Crtc == 0x1000, "same frame");

    // A frame that starts while the flip is programmed may have latched before the flush: only the next one counts.
    ResetFlip();
    g_OnAccess = HwFrame;
    EpiW4bBeginFlip(&g_S, pa1, 0x2000);
    g_OnAccess = nullptr;
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE) == FALSE && g_Crtc == 0x1000, "frame during programming");
    HwFrame();
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE) == TRUE && g_Crtc == 0x2000, "frame after programming");

    // A report at any point while the flip is programmed does not see it (the flush bit may not be written yet).
    ResetFlip();
    g_OnAccess = VsyncReport;
    EpiW4bBeginFlip(&g_S, pa1, 0x2000);
    g_OnAccess = nullptr;
    CHECK(g_Reports >= 3 && g_EarlyReports == 0, "report during programming");
    CHECK(g_S.Pending == EPI_W4B_PENDING, "still pending after reports during programming");

    // A report while the worker checks the flip leaves it alone, and does not spin.
    HwFrame();
    g_Reports = 0;
    g_OnAccess = VsyncReport;
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, FALSE, FALSE) == TRUE, "worker completes a latched flip");
    g_OnAccess = nullptr;
    CHECK(g_Reports >= 1 && g_EarlyReports == 0, "report while the worker holds the flip");
    CHECK(g_Crtc == 0x2000 && g_S.Trace.Good == 1 && g_S.Trace.IsrGood == 0, "completed once, by the worker");

    // The next flip waits for the previous one.
    ResetFlip();
    EpiW4bBeginFlip(&g_S, pa1, 0x2000);
    CHECK(EpiW4bFinishFlip(&g_S, &g_Crtc, 60) == TRUE && g_MsElapsed != 0, "finish waits for the frame start");
    CHECK(g_Crtc == 0x2000 && g_S.Pending == EPI_W4B_IDLE, "previous flip completed first");
    EpiW4bBeginFlip(&g_S, pa2, 0x3000);
    CHECK(g_Crtc == 0x2000 && g_S.CurrentPa == pa2, "second flip pending");

    // Frames start but the hardware never latches the flip.
    ResetFlip();
    CHECK(!EpiW4bStuck(&g_S), "boot framebuffer: nothing to latch");
    EpiW4bBeginFlip(&g_S, pa1, 0x2000);
    for (ULONG i = 1; i < EPI_W4B_STUCK_FRAMES; ++i) { HwFrame(); CHECK(!EpiW4bStuck(&g_S), "not stuck yet"); }
    HwFrame();
    CHECK(EpiW4bStuck(&g_S), "stuck flush found");
    HwLatch();
    CHECK(!EpiW4bStuck(&g_S), "latched flip is not stuck, however old");

    // No frame starts: bounded wait, still pending; the restore then completes it without the hardware, so dxgkrnl
    // does not wait for it forever.
    ResetFlip();
    g_FrameEveryMs = 0;
    EpiW4bBeginFlip(&g_S, pa1, 0x2000);
    CHECK(EpiW4bFinishFlip(&g_S, &g_Crtc, 60) == FALSE && g_MsElapsed == 60, "finish is bounded");
    CHECK(g_S.Pending == EPI_W4B_PENDING && g_Crtc == 0x1000, "not reported as shown");
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, FALSE, TRUE) == TRUE, "forced completion");
    CHECK(g_Crtc == 0x2000 && g_S.Pending == EPI_W4B_IDLE && g_S.Trace.Good == 0, "forced flip is not counted as good");
}

// The VSync report holds the claim (it is stuck in a register read): a thread gives up in time, with or without Force.
static VOID ClaimDeadlineTests(VOID)
{
    for (int force = 0; force < 2; ++force)
    {
        ResetFlip();
        EpiW4bBeginFlip(&g_S, 0x90000000UL, 0x2000);
        HwFrame();
        g_S.Pending = EPI_W4B_CLAIMED;
        const ULONGLONG t0 = g_Now;
        CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, FALSE, force != 0) == FALSE, "busy claim is not completed");
        CHECK(g_Yields != 0 && g_Now - t0 >= EPI_W4B_CLAIM_100NS && g_Now - t0 < 2 * EPI_W4B_CLAIM_100NS, "spin ends at the deadline");
        CHECK(g_S.Pending == EPI_W4B_CLAIMED && g_Crtc == 0x1000 && g_S.Trace.Good == 0, "the claim stays with its owner");
        g_MsElapsed = 0;
        CHECK(EpiW4bFinishFlip(&g_S, &g_Crtc, EPI_W4B_BUSY_MS, force != 0) == FALSE && g_MsElapsed == EPI_W4B_BUSY_MS, "retries are bounded");
        g_S.Pending = EPI_W4B_PENDING;   // the report returns after all
        CHECK(EpiW4bFinishFlip(&g_S, &g_Crtc, EPI_W4B_BUSY_MS, force != 0) == TRUE && g_Crtc == 0x2000, "completed afterwards");
    }
    // The usual case: the report ends within a few microseconds.
    ResetFlip();
    EpiW4bBeginFlip(&g_S, 0x90000000UL, 0x2000);
    HwFrame();
    g_S.Pending = EPI_W4B_CLAIMED;
    g_Claim = &g_S.Pending; g_ReleaseAtYield = 3;
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, FALSE, FALSE) == TRUE && g_Yields == 3 && g_Crtc == 0x2000, "short claim is waited for");
    // The report itself never waits.
    ResetFlip();
    EpiW4bBeginFlip(&g_S, 0x90000000UL, 0x2000);
    g_S.Pending = EPI_W4B_CLAIMED;
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE) == FALSE && g_Yields == 0, "no spin at DIRQL");
}

// One flip per frame at 60, 90 and 120 Hz and across live rate changes: every VSync report completes the flip before it,
// and a pause of the worker (CommitVidPn holds ScanLock while the panel switches) is not taken for a stuck flip.
static VOID RefreshRateTests(VOID)
{
    ResetFlip();
    const ULONG periods[] = { 166667, 111111, 83333, 166667, 83333 };   // 100 ns
    ULONG n = 0;
    for (const ULONG period : periods)
    {
        for (ULONG i = 0; i < 6; ++i) { HwFrame(); VsyncReport(); HwLatch(); g_Now += period; }   // the switch, about 100 ms
        CHECK(!EpiW4bStuck(&g_S), "pause is not a stuck flip");
        for (ULONG i = 0; i < 300; ++i, ++n)
        {
            const LONGLONG address = 0x2000 + n;
            CHECK(g_S.Pending == EPI_W4B_IDLE, "previous flip complete");
            CHECK(!EpiW4bStuck(&g_S), "no stuck flip");
            g_Now += 20000;                                             // the worker starts the flip 2 ms into the frame
            EpiW4bBeginFlip(&g_S, 0x90000000UL + (n % 3) * 0x9E3400UL, address);
            g_Now += period - 20000;
            HwFrame(); VsyncReport();
            CHECK(g_Crtc == address, "flip reported with the next frame");
            HwLatch();
        }
    }
    CHECK(g_S.Trace.IsrGood == n && g_S.Trace.Good == n && g_S.Trace.IsrSameFrame == 0, "one flip per frame");
    CHECK(g_S.Trace.MaxUs <= 16667, "flip latency within one 60 Hz frame");
}

// PresentId propagation for WDDM 2.3+ MPO3 / CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2.
static VOID PresentIdTests(VOID)
{
    volatile LONGLONG pid = 0;
    const ULONG pa1 = 0x90000000UL, pa2 = 0x90800000UL;

    // Latched in BeginFlip, held until next frame, published on VSync completion.
    ResetFlip();
    EpiW4bBeginFlip(&g_S, pa1, 0x2000, 10);
    CHECK(g_S.PendingPresentId == 10 && pid == 0, "present id not published before frame start");
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE, &pid) == FALSE && pid == 0, "same frame keeps old present id");
    HwFrame();
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE, &pid) == TRUE, "vsync completes present id");
    CHECK(g_Crtc == 0x2000 && pid == 10, "present id updated on vsync completion");

    // PresentId == 0 leaves CrtcPresentId unchanged.
    EpiW4bBeginFlip(&g_S, pa2, 0x3000, 0);
    HwFrame();
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE, &pid) == TRUE && g_Crtc == 0x3000 && pid == 10, "zero present id keeps previous");

    // Worker completion via EpiW4bFinishFlip forwards CrtcPresentId.
    EpiW4bBeginFlip(&g_S, pa1, 0x4000, 12);
    CHECK(EpiW4bFinishFlip(&g_S, &g_Crtc, 60, FALSE, &pid) == TRUE, "finish completes flip with present id");
    CHECK(g_Crtc == 0x4000 && pid == 12, "present id updated by finish");

    // Forced completion also advances CrtcPresentId.
    g_FrameEveryMs = 0;
    EpiW4bBeginFlip(&g_S, pa2, 0x5000, 15);
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, FALSE, TRUE, &pid) == TRUE && g_Crtc == 0x5000 && pid == 15, "forced completion advances present id");

    // Monotonic guard: stale pending flip (100) must not regress already-published plane-disable PresentId (101).
    pid = 100;
    EpiW4bBeginFlip(&g_S, pa1, 0x6000, 100);
    EpiW4bPublishPresentId(&pid, 101);
    CHECK(pid == 101, "disable present id published");
    HwFrame();
    CHECK(EpiW4bTryComplete(&g_S, &g_Crtc, TRUE, FALSE, &pid) == TRUE, "stale pending flip completes");
    CHECK(g_Crtc == 0x6000 && pid == 101, "stale present id does not regress CrtcPresentId");

    // Zero publish is a no-op; NULL pointer is safe.
    EpiW4bPublishPresentId(&pid, 0);
    EpiW4bPublishPresentId(nullptr, 200);
    CHECK(pid == 101, "zero/null publish does not change present id");
}

int main()
{
    // 1. Preconditions clean vs each individual failure bit
    ResetHw();
    CHECK(EpiW4bCheckHwPrecond(g_Vig0, g_Ctl0, g_Intf1, EPI_W4B_BOOT_FB_PA) == 0, "clean precond");

    g_Vig0[EPI_W4B_VIG0_SRC_SIZE / 4] = 0x04000300;
    CHECK(EpiW4bCheckHwPrecond(g_Vig0, g_Ctl0, g_Intf1, EPI_W4B_BOOT_FB_PA) == EPI_W4B_PRE_SRC_SIZE, "bad src_size");
    ResetHw();
    g_Vig0[EPI_W4B_VIG0_YSTRIDE0 / 4] = 4096;
    CHECK(EpiW4bCheckHwPrecond(g_Vig0, g_Ctl0, g_Intf1, EPI_W4B_BOOT_FB_PA) == EPI_W4B_PRE_YSTRIDE, "bad ystride");
    ResetHw();
    g_Vig0[EPI_W4B_VIG0_SRC0_ADDR / 4] = 0xE2000000;
    CHECK(EpiW4bCheckHwPrecond(g_Vig0, g_Ctl0, g_Intf1, EPI_W4B_BOOT_FB_PA) == EPI_W4B_PRE_BOOT_ADDR, "bad boot_addr");
    ResetHw();
    g_Ctl0[EPI_W4B_CTL0_FETCH_ACT / 4] = 0;
    CHECK(EpiW4bCheckHwPrecond(g_Vig0, g_Ctl0, g_Intf1, EPI_W4B_BOOT_FB_PA) == EPI_W4B_PRE_PIPE_OFF, "pipe inactive");
    ResetHw();
    g_Intf1[EPI_W4B_INTF1_AUTOREF / 4] = 0;
    CHECK(EpiW4bCheckHwPrecond(g_Vig0, g_Ctl0, g_Intf1, EPI_W4B_BOOT_FB_PA) == EPI_W4B_PRE_NO_AUTOREF, "no autorefresh");

    // 2. Normal flip latches flush bit and advances frame count
    ResetHw();
    EPI_W4B_STATE s = {};
    s.Vig0 = g_Vig0; s.Ctl0 = g_Ctl0; s.Intf1 = g_Intf1;
    s.BootFbPa = EPI_W4B_BOOT_FB_PA; s.CurrentPa = EPI_W4B_BOOT_FB_PA;
    ULONG delta = 0;
    const ULONG targetPa = 0x90000000UL;
    CHECK(EpiW4bProgramAndWait(&s, targetPa, 1, 50, &delta) == TRUE, "normal flip ok");
    CHECK(s.CurrentPa == targetPa, "current pa updated");
    CHECK(g_Vig0[EPI_W4B_VIG0_SRC0_ADDR / 4] == targetPa, "vig0 addr written");
    CHECK((g_Ctl0[EPI_W4B_CTL0_FLUSH / 4] & 1UL) == 0, "ctl flush cleared");
    CHECK(delta >= 1, "frame advanced");

    // 3. Restore waits for >= 2 VSync frames
    g_MsElapsed = 0;
    CHECK(EpiW4bProgramAndWait(&s, EPI_W4B_BOOT_FB_PA, 2, 50, &delta) == TRUE, "restore >=2 frames ok");
    CHECK(delta >= 2, "restore waited >=2 frames");
    CHECK(s.CurrentPa == EPI_W4B_BOOT_FB_PA, "restored to boot fb");

    // 4. Timeout if flush never clears -> returns FALSE and does not claim CurrentPa changed
    ResetHw();
    g_AutoClearAfterMs = 0; // never clears
    s.CurrentPa = EPI_W4B_BOOT_FB_PA;
    CHECK(EpiW4bProgramAndWait(&s, targetPa, 1, 10, &delta) == FALSE, "timeout when flush stuck");
    CHECK(s.CurrentPa == EPI_W4B_BOOT_FB_PA, "current pa unchanged on timeout");

    // 5. Timeout if frame counter stalls -> returns FALSE
    ResetHw();
    g_FrameEveryMs = 0; // frame count frozen
    s.CurrentPa = EPI_W4B_BOOT_FB_PA;
    CHECK(EpiW4bProgramAndWait(&s, targetPa, 1, 10, &delta) == FALSE, "timeout when frame stalled");

    // 6. Asynchronous flips
    AsyncFlipTests();
    RefreshRateTests();
    ClaimDeadlineTests();
    PresentIdTests();

    if (g_Fail == 0) { std::printf("w4b_test: PASS (all checks)\n"); }
    return g_Fail ? 1 : 0;
}
