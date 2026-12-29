# SPDX-License-Identifier: MIT
"""Run with Python in an EWDK x64 build shell. Compile the production wake helper."""
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
source = (here / "../../src/epinephrine/wddm/control.inc").read_text()
start = source.index("static VOID EpiW4bRefreshAfterWake(")
helper = source[start:source.index("\n}", start) + 2]
test = r"""
#define main ExistingFlipTests
#include "w4b_test.cxx"
#undef main
#include <cassert>
struct Sync { LONGLONG CrtcAddress; };
struct EPI_WDDM { EPI_W4B_STATE W4b; bool ScanLock; Sync* Vsync; };
enum { Executive = 0 };
static void KeWaitForSingleObject(bool* lock, int, int, int, void*) {
    assert(!*lock); *lock = true;
}
static void KeSetEvent(bool* lock, int, int) { assert(*lock); *lock = false; }
static bool powered;
#define EpiW4bCheckHwPrecond(...) (powered ? EpiW4bCheckHwPrecond(__VA_ARGS__) : EPI_W4B_PRE_PIPE_OFF)
""" + helper + r"""
int main() {
    ResetHw();
    Sync sync = {};
    EPI_WDDM w = {};
    w.Vsync = &sync;
    auto& s = w.W4b;
    s.Active = TRUE;
    s.Vig0 = g_Vig0;
    s.Ctl0 = g_Ctl0;
    s.Intf1 = g_Intf1;
    s.BootFbPa = EPI_W4B_BOOT_FB_PA;
    ULONG pre;
    EpiW4bRefreshAfterWake(&w, &pre);
    assert(!w.ScanLock && pre == EPI_W4B_PRE_PIPE_OFF && s.Disabled);
    powered = true;
    s.Pending = EPI_W4B_PENDING;
    s.PendingAddress = 123;
    EpiW4bRefreshAfterWake(&w, &pre);
    assert(!w.ScanLock && !pre && !s.Disabled && s.CurrentPa == s.BootFbPa);
    assert(s.Pending == EPI_W4B_IDLE && sync.CrtcAddress == 123);
    g_Vig0[EPI_W4B_VIG0_YSTRIDE0 / 4] = 4096;
    EpiW4bRefreshAfterWake(&w, &pre);
    assert(!w.ScanLock && pre == EPI_W4B_PRE_YSTRIDE && s.Disabled);
    std::puts("W-4b wake PASS");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    Path(tmp, "wake.cpp").write_text(test)
    subprocess.run(["cl", "/nologo", "/W4", "/WX", "/EHsc", "/std:c++17",
                    "/I" + str(here), "wake.cpp"], cwd=tmp, check=True)
    subprocess.run([str(Path(tmp, "wake.exe"))], cwd=tmp, check=True)
