// SPDX-License-Identifier: MIT
// Host test of the W-3 mailbox, in-flight ring and worker side (src/epinephrine/epi_w3_worker.inc,
// G0_GPU_SURVEY 9.21.96 / 9.21.97 W-3b-2). The real code is included; the GPU owner, the ISR and the DPC are driven
// directly by the test (single-threaded), and from the worker's wait for room.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cassert>
using LONG = std::int32_t;
using ULONG = std::uint32_t;
using UINT = std::uint32_t;
using LONGLONG = std::int64_t;
using ULONGLONG = std::uint64_t;
using NTSTATUS = std::int32_t;
using BOOLEAN = bool;
using VOID = void;
using PUCHAR = unsigned char*;
using KSPIN_LOCK = std::uintptr_t;
using KIRQL = unsigned char;
using UCHAR = unsigned char;
using PVOID = void*;
#define TRUE true
#define FALSE false
#ifndef NULL
#define NULL nullptr
#endif
#ifndef _In_
#define _In_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#ifndef _Out_
#define _Out_
#endif
#ifndef _In_opt_
#define _In_opt_
#endif
#ifndef _Out_opt_
#define _Out_opt_
#endif
#define __forceinline inline
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS       ((NTSTATUS)0x00000000L)
#define STATUS_TIMEOUT       ((NTSTATUS)0x00000102L)
#define STATUS_PENDING       ((NTSTATUS)0x00000103L)
#define STATUS_IO_TIMEOUT    ((NTSTATUS)0xC00000B5L)
#define STATUS_CANCELLED     ((NTSTATUS)0xC0000120L)
#define STATUS_DATA_ERROR    ((NTSTATUS)0xC000003EL)
#define STATUS_DEVICE_BUSY   ((NTSTATUS)0x80000011L)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185L)
struct LARGE_INTEGER { LONGLONG QuadPart; };
struct KEVENT { bool Signaled; };
enum { NotificationEvent = 0, SynchronizationEvent = 1 };
enum { Executive = 0 };
enum { KernelMode = 0 };

static int lockDepth = 0;
inline void KeAcquireSpinLock(KSPIN_LOCK*, KIRQL* irql) { assert(lockDepth == 0); ++lockDepth; *irql = 2; }
inline void KeReleaseSpinLock(KSPIN_LOCK*, KIRQL) { assert(lockDepth == 1); --lockDepth; }
inline void KeInitializeEvent(KEVENT* e, int, BOOLEAN s) { e->Signaled = s; }
inline LONG KeSetEvent(KEVENT* e, int, BOOLEAN) { const LONG o = e->Signaled; e->Signaled = true; return o; }
static ULONGLONG testTime = 1000000;
using ULONG64 = std::uint64_t;
inline ULONGLONG KeQueryInterruptTimePrecise(ULONG64* qpc) { *qpc = testTime; return testTime; }
inline LONG InterlockedExchange(volatile LONG* p, LONG v) { const LONG o = *p; *p = v; return o; }
inline LONG InterlockedCompareExchange(volatile LONG* p, LONG v, LONG c) { const LONG o = *p; if (o == c) { *p = v; } return o; }
inline LONG InterlockedIncrement(volatile LONG* p) { return ++*p; }
inline LONG InterlockedExchangeAdd(volatile LONG* p, LONG v) { const LONG o = *p; *p = o + v; return o; }

#include "../../src/epinephrine/epi_w3.hxx"
#include "../../src/epinephrine/epi_w3b.hxx"

// Minimal worker-side objects used by the included code.
#define EPI_DMA_RENDER  1
#define EPI_DMA_PAGING  2
#define EPI_DMA_PRESENT 3
struct EPI_DMA_SUB { PUCHAR Buffer; ULONG Size, Start, End; UINT Fence; ULONG Kind; BOOLEAN Paging;
                     UINT RootSeg; ULONGLONG RootOffset, RootGeneration; };
struct EPI_TEST_TRACE { ULONG W3Jobs, W3Good, W3Fallback, W3Disabled, W3SumUs, W3MaxUs, W3GpuSumUs, W3GpuMaxUs, W3Reserved;
                        EPI_W3_JOB W3Last, W3LastBad;
                        ULONG W3bIrqFences, W3bIsrDup, W3bIsrUnknown, W3bLastIrqFence, W3bInFlightMax, W3bDrainFences,
                              W3bSubmitToIrqSumUs, W3bSubmitToIrqMaxUs; };
#define EPI_WDDM_NODES 2u
enum DXGK_INTERRUPT_TYPE { DXGK_INTERRUPT_DMA_COMPLETED = 1, DXGK_INTERRUPT_DMA_PREEMPTED = 2 };
struct EPI_TEST_NOTIFY { DXGK_INTERRUPT_TYPE InterruptType; struct { UINT SubmissionFenceId, NodeOrdinal; } DmaCompleted;
                         struct { UINT PreemptionFenceId, LastCompletedFenceId, NodeOrdinal; } DmaPreempted; };
struct EPI_WDDM { EPI_TEST_TRACE T; volatile LONG LastDoneFence[EPI_WDDM_NODES]; EPI_TEST_NOTIFY Notify; };
#define RtlZeroMemory(p, n) std::memset((p), 0, (n))
#include "../../src/epinephrine/wddm/fence_report.inc"
#define EPI_T(W, f) (*(volatile LONG*)&(W)->T.f)
#define EPI_COUNT(W, f) (++(W)->T.f)

// Hooks. Retire reports must only happen serialized with the ISR: inIsr or inSync.
static bool inIsr = false, inSync = false;
static ULONG notifies = 0, syncCalls = 0, workerWakes = 0, wakes = 0, waits = 0;
static UINT lastNotifyFence = 0; static void* lastNotifyW = nullptr;
static void (*midRetire)(void) = nullptr;   // the worker on another CPU: g_W3Head has moved, LastDoneFence has not
static void Notify(EPI_WDDM* W, UINT F)      // like EpiW3bNotifyIsr
{
    assert(inIsr || inSync);
    if (midRetire) { void (*const f)(void) = midRetire; midRetire = nullptr; f(); }
    InterlockedExchange(&W->LastDoneFence[0], (LONG)F);
    ++notifies; lastNotifyFence = F; lastNotifyW = W;
}
#define EPI_W3_NOTIFY(W, F) Notify((W), (F))
template <class Fn> static NTSTATUS Sync(void*, Fn fn, void* ctx)
{
    assert(!inIsr && !inSync && lockDepth == 0); ++syncCalls; inSync = true; fn(ctx); inSync = false; return STATUS_SUCCESS;
}
#define EPI_W3_SYNC(W, Fn, Ctx) Sync((W), (Fn), (Ctx))
#define EPI_W3_WAKE_WORKER(W) (++workerWakes, (void)(W))
VOID EpiGpuSessionWake() { ++wakes; assert(lockDepth == 0); }

// The worker's wait for room: run the test's hook (ISR, owner, or time passing).
static void (*waitHook)(void) = nullptr;
inline NTSTATUS KeWaitForSingleObject(KEVENT* e, int, int, BOOLEAN, LARGE_INTEGER* t)
{
    assert(lockDepth == 0 && t != nullptr && t->QuadPart == -10000000LL);
    ++waits;
    if (waitHook) { waitHook(); }
    const bool s = e->Signaled; e->Signaled = false;   // SynchronizationEvent
    return s ? STATUS_SUCCESS : STATUS_TIMEOUT;
}

#include "../../src/epinephrine/epi_w3_worker.inc"

static EPI_WDDM w; static EPI_WDDM* const W = &w;
static void Reset()
{
    std::memset(W, 0, sizeof(*W));
    g_W3Open = g_W3EverOpened = g_W3Failed = g_W3NeedDrain = FALSE; g_W3FailJob = {};
    std::memset(g_W3Ring, 0, sizeof(g_W3Ring));
    g_W3Head = g_W3Tail = 1; g_W3TakeSeq = 1; g_W3W = nullptr; g_W3EventReady = 0;
    std::memset((void*)&g_W3b, 0, sizeof(g_W3b));
    notifies = syncCalls = workerWakes = wakes = waits = 0; lastNotifyFence = 0; lastNotifyW = nullptr; waitHook = nullptr; midRetire = nullptr;
}
static EPI_DMA_SUB Sub(UINT fence, bool paging = true, ULONG kind = EPI_DMA_RENDER, UINT seg = 0, ULONGLONG root = 0x17A99D000ULL)
{
    EPI_DMA_SUB s = {}; s.Fence = fence; s.Paging = paging; s.Kind = kind; s.RootSeg = seg; s.RootOffset = root;
    s.RootGeneration = 3; return s;
}
static bool Submit(UINT fence, bool paging = true, ULONG kind = EPI_DMA_RENDER, UINT seg = 0)
{ EPI_DMA_SUB s = Sub(fence, paging, kind, seg); return EpiW3Submit(W, &s); }
static bool Isr(ULONG seq)
{
    EPI_GPU_ISR_RESULT r = {}; r.FenceSeq = seq; r.Int0 = 0x00100000;
    inIsr = true; const bool ok = EpiW3bIsr(&r, testTime); inIsr = false; return ok;
}
static EPI_W3_JOB Take() { EPI_W3_JOB j = {}; const bool ok = EpiW3Take(&j); assert(ok); (void)ok; return j; }
static void Complete(ULONG seq, NTSTATUS st, ULONG seen, ULONG gpuUs = 0)
{ EPI_W3_JOB j = {}; j.Seq = seq; j.Status = st; j.FenceSeen = seen; j.GpuUs = gpuUs; EpiW3Complete(&j); }

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static void HookIsr3() { if (waits == 1) { Isr(3); EpiW3bDpc(); } }
static void HookTimePasses() { testTime += 10000001; }
// The worker's report callback (EpiWddmNotifySync) can only run after the ISR has returned.
static UINT sampled = 0;
static void HookPreempt()
{
    const ULONG s = syncCalls; EpiW3Drain(W); CHECK(syncCalls == s);   // the window already looks empty
    sampled = (UINT)W->LastDoneFence[0];
    EpiFencePrepare(W, DXGK_INTERRUPT_DMA_PREEMPTED, 7);
}
static void HookCpuFence() { EpiW3Drain(W); EpiFencePrepare(W, DXGK_INTERRUPT_DMA_COMPLETED, 162); }
static BOOLEAN Finalize(PVOID) { EpiFenceFinalize(W); return TRUE; }

int main()
{
    // 1. No opt-in: nothing published or counted.
    Reset();
    CHECK(!Submit(1));
    CHECK(W->T.W3Jobs == 0 && W->T.W3Fallback == 0 && wakes == 0 && g_W3W == nullptr);

    // 2. Pipelining: three jobs go in flight without waiting; the owner takes them in Seq order.
    Reset(); EpiW3Open();
    CHECK(Submit(10) && Submit(11, false, EPI_DMA_PRESENT) && Submit(12, false, EPI_DMA_RENDER, 1));
    CHECK(W->T.W3Jobs == 3 && g_W3b.InFlightMax == 3 && notifies == 0 && wakes == 3 && waits == 0);
    {
        EPI_W3_JOB a = Take(), b = Take(), c = Take(), d = {};
        CHECK(a.Seq == 1 && a.SubmissionFenceId == 10 && a.Kind == EPI_W3_KIND_PAGING && a.RootPa == 0x17A99D000ULL);
        CHECK(a.Generation == 3 && a.Status == STATUS_PENDING && a.Flags == 0 && a.Reserved == 0);
        CHECK(b.Seq == 2 && b.Kind == EPI_W3_KIND_PRESENT && c.Seq == 3 && c.Kind == EPI_W3_KIND_RENDER && c.RootPa == 0);
        CHECK(!EpiW3Take(&d));
    }
    // 3. ISR retires in order up to the fence page value and reports only the newest fence.
    testTime += 2495;   // 249.5 us after submission
    CHECK(Isr(2));
    CHECK(notifies == 1 && lastNotifyFence == 11 && lastNotifyW == W && g_W3b.IrqFences == 2 && W->T.W3Good == 2);
    CHECK(W->T.W3Last.Seq == 2 && W->T.W3Last.FenceSeen == 2 && W->T.W3Last.Status == STATUS_SUCCESS);
    CHECK(g_W3b.SumUs == 500 && g_W3b.MaxUs == 250 && W->T.W3SumUs == 500);
    CHECK(!Isr(2) && g_W3b.Dup == 1 && notifies == 1);       // same value again
    CHECK(!Isr(9) && g_W3b.Unknown == 1 && notifies == 1);   // never published: nothing retired
    CHECK(Isr(3) && notifies == 2 && lastNotifyFence == 12 && g_W3Head == 4 && W->T.W3Good == 3);
    CHECK(W->T.W3Fallback == 0 && W->T.W3Disabled == 0 && syncCalls == 0);   // ISR path needs no sync
    EpiW3bCopy(&W->T);
    CHECK(W->T.W3bIrqFences == 3 && W->T.W3bIsrDup == 1 && W->T.W3bIsrUnknown == 1 && W->T.W3bLastIrqFence == 12);
    CHECK(W->T.W3bInFlightMax == 3 && W->T.W3bDrainFences == 0);

    // 4. Polling owner (W-3a style): Complete with FenceSeen == Seq retires up to it under sync.
    Reset(); EpiW3Open();
    CHECK(Submit(20) && Submit(21)); Take(); Take();
    Complete(2, STATUS_SUCCESS, 2, 120);
    CHECK(syncCalls == 1 && notifies == 1 && lastNotifyFence == 21 && W->T.W3Good == 2 && W->T.W3GpuSumUs == 120);
    CHECK(g_W3b.IrqFences == 0);
    Complete(1, STATUS_SUCCESS, 1); CHECK(notifies == 1);   // already retired: nothing
    CHECK(!Isr(2) && g_W3b.Dup == 1);

    // 5. Wrong fence value: the next queue run drains through the CPU engine and disables W-3.
    Reset(); EpiW3Open();
    CHECK(Submit(30) && Submit(31)); Take();
    Complete(1, STATUS_SUCCESS, 0);
    CHECK(workerWakes == 1 && notifies == 0 && g_W3Failed);
    CHECK(!Submit(32));
    CHECK(notifies == 1 && lastNotifyFence == 31 && W->T.W3Last.FenceSeen == 0 && g_W3b.Drained == 2);
    CHECK(W->T.W3Disabled == 1 && W->T.W3LastBad.Seq == 1 && W->T.W3LastBad.Status == STATUS_DATA_ERROR);
    CHECK(W->T.W3Fallback == 3 && W->T.W3Good == 0 && g_W3Head == g_W3Tail);
    CHECK(!Submit(33) && W->T.W3Fallback == 4 && W->T.W3Jobs == 2 && wakes == 2);   // stays on the CPU engine

    // 6. Owner error status (watchdog): same, the status is kept.
    Reset(); EpiW3Open();
    CHECK(Submit(40)); Take();
    Complete(1, STATUS_IO_TIMEOUT, 0);
    EpiW3Service(W);
    CHECK(notifies == 1 && W->T.W3Disabled == 1 && W->T.W3LastBad.Status == STATUS_IO_TIMEOUT && W->T.W3Fallback == 1);

    // 7. Complete for a job that was never taken (or never published) is ignored.
    Reset(); EpiW3Open();
    CHECK(Submit(50));
    Complete(1, STATUS_IO_TIMEOUT, 0); Complete(7, STATUS_SUCCESS, 7); EpiW3Complete(nullptr);
    CHECK(!g_W3Failed && notifies == 0 && syncCalls == 0);

    // 8. Close with jobs in flight: drained and reported, not disabled; later fences go to the CPU engine.
    Reset(); EpiW3Open();
    CHECK(Submit(60) && Submit(61)); Take();
    EpiW3Close();
    CHECK(workerWakes == 1 && !g_W3Open);
    { EPI_W3_JOB j = {}; CHECK(!EpiW3Take(&j)); }
    EpiW3Service(W);   // the worker's next queue run
    CHECK(notifies == 1 && lastNotifyFence == 61 && W->T.W3Fallback == 2 && W->T.W3Disabled == 0);
    CHECK(!Submit(62) && W->T.W3Fallback == 3 && W->T.W3Jobs == 2);
    EpiW3Close(); CHECK(workerWakes == 1);   // second Close: nothing

    // 9. No progress for 1 s: drain and disable with the oldest job as LastBad.
    Reset(); EpiW3Open();
    CHECK(Submit(70) && Submit(71)); Take();
    testTime += 9999999; EpiW3Service(W); CHECK(notifies == 0 && W->T.W3Disabled == 0);   // just under 1 s
    testTime += 1; EpiW3Service(W);
    CHECK(notifies == 1 && lastNotifyFence == 71 && W->T.W3Disabled == 1 && W->T.W3LastBad.Seq == 1);
    CHECK(W->T.W3LastBad.Status == STATUS_IO_TIMEOUT && W->T.W3LastBad.SubmissionFenceId == 70);
    // The timeout drain only applies to the job found too old (it retired meanwhile: nothing).
    CHECK(EpiW3RetireSerialized(0, EPI_W3_BY_DRAIN, 0, 1) == 0);

    // 10. Ring full: the ninth job waits until an ISR retires.
    Reset(); EpiW3Open();
    for (UINT f = 80; f < 88; ++f) { CHECK(Submit(f)); Take(); }
    CHECK(g_W3b.InFlightMax == 8);
    waitHook = HookIsr3;
    CHECK(Submit(88));
    CHECK(waits == 1 && notifies == 1 && lastNotifyFence == 82 && W->T.W3Jobs == 9 && g_W3Tail == 10 && g_W3Head == 4);
    { EPI_W3_JOB j = Take(); CHECK(j.Seq == 9 && j.SubmissionFenceId == 88); }

    // 11. Ring full and nothing happens: the 1 s rule drains and disables; the job goes to the CPU engine.
    Reset(); EpiW3Open();
    for (UINT f = 90; f < 98; ++f) { CHECK(Submit(f)); Take(); }
    waitHook = HookTimePasses;
    CHECK(!Submit(98));
    CHECK(waits == 1 && notifies == 1 && lastNotifyFence == 97 && W->T.W3Disabled == 1 && W->T.W3Fallback == 9);
    CHECK(W->T.W3LastBad.Seq == 1 && W->T.W3LastBad.Status == STATUS_IO_TIMEOUT);

    // 12. Preemption drain with untaken jobs: reported at once; the owner may still take them; their IRQ is a Dup.
    Reset(); EpiW3Open();
    CHECK(Submit(100) && Submit(101) && Submit(102));
    EpiW3Drain(W);
    CHECK(notifies == 1 && lastNotifyFence == 102 && g_W3b.Drained == 3 && W->T.W3Disabled == 0);
    { EPI_W3_JOB a = Take(), b = Take(), c = Take(); CHECK(a.Seq == 1 && b.Seq == 2 && c.Seq == 3); }
    CHECK(!Isr(3) && g_W3b.Dup == 1 && notifies == 1);
    CHECK(Submit(103) && Isr(4) && notifies == 2 && lastNotifyFence == 103);
    EpiW3Drain(W); CHECK(notifies == 2 && syncCalls == 1);   // nothing in flight: no sync at all

    // 13. Owner never takes and the ring is full of drained jobs: the owner is stuck; disable.
    Reset(); EpiW3Open();
    for (UINT f = 110; f < 118; ++f) { CHECK(Submit(f)); }
    EpiW3Drain(W);
    CHECK(!Submit(118));
    CHECK(W->T.W3Disabled == 1 && W->T.W3LastBad.Status == STATUS_DEVICE_BUSY && W->T.W3LastBad.Seq == 1 && waits == 0);

    // 14. Reset: in-flight jobs are abandoned without a report; their late IRQ is not reported either.
    Reset(); EpiW3Open();
    CHECK(Submit(120) && Submit(121)); Take(); Take();
    EpiW3bCancel();
    CHECK(notifies == 0 && g_W3Head == g_W3Tail && W->T.W3Good == 0 && W->T.W3Fallback == 0);
    CHECK(!Isr(2) && notifies == 0 && g_W3b.Dup == 1);

    // 15. No adapter (DOD, before the first job): ISR, DPC, cancel and drain never touch W.
    Reset();
    CHECK(!Isr(5) && !Isr(0) && g_W3b.Unknown == 2 && notifies == 0);
    EpiW3bDpc(); EpiW3bCancel(); EpiW3Drain(W); EpiW3Service(W);
    CHECK(syncCalls == 0 && lockDepth == 0 && g_W3Head == 1 && g_W3Tail == 1);

    // 16. Stop: abandon what is in flight, restart Seq at 1, forget the opt-in once the owner has closed.
    Reset(); EpiW3Open();
    CHECK(Submit(130) && Submit(131));
    EpiW3ForgetAfterStop();
    CHECK(g_W3EverOpened && g_W3W == nullptr && g_W3Head == 1 && g_W3Tail == 1 && g_W3TakeSeq == 1 && notifies == 0);
    CHECK(Submit(132)); { EPI_W3_JOB j = Take(); CHECK(j.Seq == 1 && j.SubmissionFenceId == 132); }
    EpiW3Close(); EpiW3ForgetAfterStop();
    CHECK(!g_W3EverOpened && g_W3W == nullptr);
    CHECK(!Submit(133) && W->T.W3Fallback == 0);   // next adapter without opt-in: not counted

    // 17. Seq across 0x7FFFFFFF / 0x80000000 (signed boundary of the window arithmetic).
    Reset(); EpiW3Open();
    g_W3Head = g_W3Tail = (LONG)0x7FFFFFFE; g_W3TakeSeq = (LONG)0x7FFFFFFE;
    CHECK(Submit(140) && Submit(141) && Submit(142));
    { EPI_W3_JOB a = Take(); Take(); EPI_W3_JOB c = Take(); CHECK(a.Seq == 0x7FFFFFFEULL && c.Seq == 0x80000000ULL); }
    CHECK(!Isr(0x7FFFFFFD) && notifies == 0);   // older than the window
    CHECK(Isr(0x7FFFFFFF) && notifies == 1 && lastNotifyFence == 141);
    CHECK(Isr(0x80000000) && notifies == 2 && lastNotifyFence == 142 && W->T.W3Good == 3);

    // 18. 0x119 (1, N, N + 1): preemption while the ISR retires fence N + 1. The report must name N + 1.
    Reset(); EpiW3Open();
    CHECK(Submit(160) && Submit(161) && Isr(1) && W->LastDoneFence[0] == 160);
    midRetire = HookPreempt;
    CHECK(Isr(2) && notifies == 2 && lastNotifyFence == 161);
    CHECK(sampled == 160 && Sync(W, Finalize, nullptr) == STATUS_SUCCESS);   // sampled: what v173 reported
    CHECK(W->Notify.InterruptType == DXGK_INTERRUPT_DMA_PREEMPTED && W->Notify.DmaPreempted.PreemptionFenceId == 7);
    CHECK(W->Notify.DmaPreempted.NodeOrdinal == 0 && W->Notify.DmaPreempted.LastCompletedFenceId == 161 && W->LastDoneFence[0] == 161);

    // 19. The same window with a CPU-engine fence behind it: LastDoneFence must not go back to the ISR's fence.
    Reset(); EpiW3Open();
    CHECK(Submit(161)); midRetire = HookCpuFence;
    CHECK(Isr(1) && lastNotifyFence == 161 && Sync(W, Finalize, nullptr) == STATUS_SUCCESS);
    CHECK(W->Notify.DmaCompleted.SubmissionFenceId == 162 && W->LastDoneFence[0] == 162);
    EpiFencePrepare(W, DXGK_INTERRUPT_DMA_PREEMPTED, 8); Sync(W, Finalize, nullptr);
    CHECK(W->Notify.DmaPreempted.LastCompletedFenceId == 162);

    // 20. Secondary node (Node 1) fences are independent from Node 0.
    EpiFencePrepare(W, DXGK_INTERRUPT_DMA_COMPLETED, 42, 1); Sync(W, Finalize, nullptr);
    CHECK(W->Notify.DmaCompleted.NodeOrdinal == 1 && W->LastDoneFence[1] == 42 && W->LastDoneFence[0] == 162);
    EpiFencePrepare(W, DXGK_INTERRUPT_DMA_PREEMPTED, 9, 1); Sync(W, Finalize, nullptr);
    CHECK(W->Notify.DmaPreempted.NodeOrdinal == 1 && W->Notify.DmaPreempted.LastCompletedFenceId == 42 && W->LastDoneFence[0] == 162);

    CHECK(lockDepth == 0 && !inIsr && !inSync);
    std::printf(fails ? "w3_test: %d FAILED\n" : "w3_test: all passed\n", fails);
    return fails ? 1 : 0;
}
