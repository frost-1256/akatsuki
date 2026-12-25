// SPDX-License-Identifier: MIT
// Host unit tests for W-4b hardware MDP VIG0 zero-copy flip protocol (epi_w4b.hxx / epi_w4b.inc).

#include <cstdio>
#include <cstdint>
#include <cstring>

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

static ULONG READ_REGISTER_ULONG(volatile ULONG* Reg) { return *Reg; }
static VOID WRITE_REGISTER_ULONG(volatile ULONG* Reg, ULONG Val) { *Reg = Val; }
static VOID KeMemoryBarrier(VOID) {}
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

    if (g_Fail == 0) { std::printf("w4b_test: PASS (all checks)\n"); }
    return g_Fail ? 1 : 0;
}
