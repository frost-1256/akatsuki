// SPDX-License-Identifier: MIT
// Host test of W-4a GPU 2D-blit scanout worker side (src/epinephrine/epi_w4a_worker.inc).
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using LONG = std::int32_t;
using ULONG = std::uint32_t;
using UINT = std::uint32_t;
using LONGLONG = std::int64_t;
using ULONGLONG = std::uint64_t;
using SIZE_T = std::size_t;
using NTSTATUS = std::int32_t;
using BOOLEAN = bool;
using VOID = void;
using UCHAR = unsigned char;
using PUCHAR = unsigned char*;
using PVOID = void*;
using KSPIN_LOCK = std::uintptr_t;
using KIRQL = unsigned char;

#define TRUE true
#define FALSE false
#ifndef _In_
#define _In_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS      ((NTSTATUS)0x00000000L)
#define STATUS_PENDING      ((NTSTATUS)0x00000103L)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#define STATUS_IO_TIMEOUT   ((NTSTATUS)0xC00000B5L)
#define STATUS_CANCELLED    ((NTSTATUS)0xC0000120L)

struct LARGE_INTEGER { LONGLONG QuadPart; };
struct KEVENT { bool Signaled; };
enum { NotificationEvent = 0, Executive = 0, KernelMode = 0 };

static int lockDepth = 0;
inline void KeAcquireSpinLock(KSPIN_LOCK*, KIRQL* irql) { assert(lockDepth == 0); ++lockDepth; *irql = 2; }
inline void KeReleaseSpinLock(KSPIN_LOCK*, KIRQL) { assert(lockDepth == 1); --lockDepth; }
inline void KeInitializeEvent(KEVENT* e, int, BOOLEAN s) { e->Signaled = s; }
inline LONG KeSetEvent(KEVENT* e, int, BOOLEAN) { const LONG o = e->Signaled; e->Signaled = true; return o; }
inline void KeMemoryBarrier() {}
inline LONG InterlockedIncrement(volatile LONG* p) { return ++(*p); }
inline LONG InterlockedExchange(volatile LONG* p, LONG v) { const LONG o = *p; *p = v; return o; }

#include "../../src/epinephrine/epi_w4a.hxx"

struct EPI_WDDM {
    PUCHAR VidMem;
    SIZE_T VidMemSize;
    EPI_W4A_WORKER_TRACE W4a;
};

static ULONG cleanCalls = 0;
static PUCHAR lastCleanBase = nullptr;
static ULONG lastCleanBytes = 0;
static VOID EpiW4aCleanVidMem(PUCHAR Base, ULONG Bytes)
{
    ++cleanCalls;
    lastCleanBase = Base;
    lastCleanBytes = Bytes;
}

static ULONG wakes = 0;
VOID EpiGpuSessionWake() { assert(lockDepth == 0); ++wakes; }

static std::vector<UCHAR> vidmem(16 * 1024 * 1024);
static std::vector<UCHAR> fb(1080 * 2400 * 4);
static NTSTATUS ownerActionStatus = STATUS_SUCCESS;
static bool ownerCopyPixels = true;
static bool ownerCorruptLast = false;
static bool ownerCloseInstead = false;
static bool ownerReturnPending = false;
static ULONG ownerTakes = 0;

inline NTSTATUS KeWaitForSingleObject(KEVENT* e, int, int, BOOLEAN, LARGE_INTEGER*)
{
    if (!e->Signaled)
    {
        if (ownerCloseInstead)
        {
            EpiW4aClose();
        }
        else
        {
            EPI_W4A_JOB j = {};
            const BOOLEAN taken = EpiW4aTake(&j);
            assert(taken);
            ++ownerTakes;
            if (ownerCopyPixels && NT_SUCCESS(ownerActionStatus))
            {
                std::memcpy(fb.data(), vidmem.data() + j.SrcOffset, j.Bytes);
                if (ownerCorruptLast)
                {
                    *reinterpret_cast<ULONG*>(fb.data() + j.Bytes - 4) ^= 0xFF00FF00u;
                }
            }
            j.Status = ownerReturnPending ? STATUS_PENDING : ownerActionStatus;
            j.GpuUs = 21000;
            EpiW4aComplete(&j);
        }
    }
    assert(e->Signaled);
    return STATUS_SUCCESS;
}

#include "../../src/epinephrine/epi_w4a_worker.inc"

static void ResetState(EPI_WDDM& w)
{
    EpiW4aClose();
    g_W4aEverOpened = FALSE;
    std::memset(&w.W4a, 0, sizeof(w.W4a));
    w.W4a.Version = 1;
    w.W4a.Bytes = sizeof(w.W4a);
    w.VidMem = vidmem.data();
    w.VidMemSize = vidmem.size();
    cleanCalls = 0; wakes = 0; ownerTakes = 0;
    ownerActionStatus = STATUS_SUCCESS;
    ownerCopyPixels = true; ownerCorruptLast = false;
    ownerCloseInstead = false; ownerReturnPending = false;
    std::memset(fb.data(), 0, fb.size());
    for (SIZE_T i = 0; i < vidmem.size() / 4; ++i)
    {
        reinterpret_cast<ULONG*>(vidmem.data())[i] = 0xFF000000u | static_cast<ULONG>(i & 0xFFFFFFu);
    }
}

int main()
{
    EPI_WDDM w = {};
    const ULONG fbBytes = 1080u * 2400u * 4u;

    // 1. Before Open: returns FALSE and counts nothing.
    ResetState(w);
    assert(!EpiW4aScanout(&w, 0, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(w.W4a.Jobs == 0 && w.W4a.CpuFallback == 0 && cleanCalls == 0);

    // 2. Open + valid full-screen scanout: cleans VidMem, blits via GPU, verifies 9 samples.
    ResetState(w);
    EpiW4aOpen(static_cast<ULONG>(vidmem.size()));
    assert(EpiW4aScanout(&w, 4096, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(cleanCalls == 1 && lastCleanBase == vidmem.data() + 4096 && lastCleanBytes == fbBytes);
    assert(wakes == 1 && ownerTakes == 1 && w.W4a.Jobs == 1 && w.W4a.Good == 1 && w.W4a.Redo == 0 && w.W4a.Disabled == 0);

    // 3. Unsupported dimensions/pitch/offset fall back cleanly to CPU without disabling W-4a.
    assert(!EpiW4aScanout(&w, 0, 800, 600, 3200, fb.data(), 1080, 2400, 4320));
    assert(!EpiW4aScanout(&w, 2, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(!EpiW4aScanout(&w, static_cast<ULONG>(vidmem.size() - 4096), 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(w.W4a.CpuFallback == 3 && w.W4a.Disabled == 0);

    // 4. Sample pixel mismatch disables W-4a and requests CPU redo.
    ResetState(w);
    EpiW4aOpen(static_cast<ULONG>(vidmem.size()));
    ownerCorruptLast = true;
    assert(!EpiW4aScanout(&w, 0, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(w.W4a.Jobs == 1 && w.W4a.Good == 0 && w.W4a.VerifyFail == 1 && w.W4a.Redo == 1 && w.W4a.Disabled == 1);
    // Subsequent scanouts stay on CPU fallback.
    assert(!EpiW4aScanout(&w, 0, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(w.W4a.Jobs == 1 && w.W4a.CpuFallback == 1);

    // 5. GPU failure (timeout / pending-as-error) disables W-4a and triggers CPU redo.
    ResetState(w);
    EpiW4aOpen(static_cast<ULONG>(vidmem.size()));
    ownerActionStatus = STATUS_IO_TIMEOUT;
    assert(!EpiW4aScanout(&w, 0, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(w.W4a.Redo == 1 && w.W4a.VerifyFail == 0 && w.W4a.Disabled == 1);

    ResetState(w);
    EpiW4aOpen(static_cast<ULONG>(vidmem.size()));
    ownerReturnPending = true;
    assert(!EpiW4aScanout(&w, 0, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(w.W4a.Redo == 1 && w.W4a.Disabled == 1);

    // 6. Close while waiting cancels cleanly.
    ResetState(w);
    EpiW4aOpen(static_cast<ULONG>(vidmem.size()));
    ownerCloseInstead = true;
    assert(!EpiW4aScanout(&w, 0, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(w.W4a.Redo == 1 && w.W4a.Disabled == 1);

    // 7. StopAccepting prevents new jobs.
    ResetState(w);
    EpiW4aOpen(static_cast<ULONG>(vidmem.size()));
    EpiW4aStopAccepting();
    assert(!EpiW4aScanout(&w, 0, 1080, 2400, 4320, fb.data(), 1080, 2400, 4320));
    assert(w.W4a.Jobs == 0 && w.W4a.CpuFallback == 1);

    std::puts("w4a_test: all cases passed (scanout, 9-point verify, mismatch/timeout/close fallback)");
    return 0;
}
