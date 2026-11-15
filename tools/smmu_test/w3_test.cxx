// SPDX-License-Identifier: MIT
// Host test of the W-3a mailbox and worker side and the W-3b-1 in-flight slot (src/epinephrine/epi_w3_worker.inc,
// G0_GPU_SURVEY 9.21.96 / 9.21.97). The real code is included; the GPU owner, the ISR and the DPC are simulated
// inside the worker's wait.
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
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185L)
struct LARGE_INTEGER { LONGLONG QuadPart; };
struct KEVENT { bool Signaled; };
enum { NotificationEvent = 0 };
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
struct EPI_WDDM { EPI_TEST_TRACE T; };
#define EPI_T(W, f) (*(volatile LONG*)&(W)->T.f)
#define EPI_COUNT(W, f) (++(W)->T.f)
// ISR-side DMA_COMPLETED reports (W-3b-1).
static ULONG notifies = 0; static UINT lastNotifyFence = 0; static void* lastNotifyW = nullptr;
#define EPI_W3B_NOTIFY(W, F) (++notifies, lastNotifyFence = (F), lastNotifyW = (W))

// Simulated owner, run from the worker's first (timed) wait.
enum class Owner { Good, WrongFence, Error, Nothing, TakeOnly, Close, CompleteThenTimeout, StaleSeq,
                   IsrDpc, IsrNoDpc, IsrThenComplete, StaleIsr, ResetThenIsr, IsrDpcOwnerError };
static Owner owner = Owner::Good;
static ULONG wakes = 0, wakesWithJob = 0, timedWaits = 0, untimedWaits = 0;
static ULONGLONG lastTakenSeq = 0;
static EPI_W3_JOB lastTaken = {};
static bool g_TakeSeen = false;

VOID EpiGpuSessionWake() { ++wakes; assert(lockDepth == 0); }
static void RunOwner(void);

inline NTSTATUS KeWaitForSingleObject(KEVENT* e, int, int, BOOLEAN, LARGE_INTEGER* t)
{
    assert(lockDepth == 0);
    if (t == nullptr) { ++untimedWaits; assert(e->Signaled); return STATUS_SUCCESS; }
    ++timedWaits;
    assert(t->QuadPart == -10000000LL);   // 1 s
    RunOwner();
    if (owner == Owner::CompleteThenTimeout) { return STATUS_TIMEOUT; }   // completion raced the timeout
    return e->Signaled ? STATUS_SUCCESS : STATUS_TIMEOUT;
}

#include "../../src/epinephrine/epi_w3_worker.inc"

static void RunOwner(void)
{
    // Wake must have happened after the job was published.
    if (g_W3Request != nullptr) { ++wakesWithJob; }
    EPI_W3_JOB j = {};
    switch (owner)
    {
    case Owner::Nothing: testTime += 10000000; return;
    case Owner::Close: EpiW3Close(); return;
    default: break;
    }
    g_TakeSeen = EpiW3Take(&j);
    if (!g_TakeSeen) { return; }
    assert(!EpiW3Take(&j));   // one job at a time
    lastTaken = j; lastTakenSeq = j.Seq;
    assert(j.Status == STATUS_PENDING && j.Flags == 0 && j.Reserved == 0);
    testTime += 2495;         // 249.5 us, rounded up to 250
    j.Rptr = j.Wptr = 77; j.GpuUs = 120;
    switch (owner)
    {
    case Owner::Good: case Owner::CompleteThenTimeout: j.Status = STATUS_SUCCESS; j.FenceSeen = (ULONG)j.Seq; break;
    case Owner::WrongFence: j.Status = STATUS_SUCCESS; j.FenceSeen = (ULONG)j.Seq - 1; break;
    case Owner::Error: j.Status = STATUS_IO_TIMEOUT; j.FenceSeen = 0; break;
    case Owner::StaleSeq: j.Seq += 1000; j.Status = STATUS_SUCCESS; j.FenceSeen = (ULONG)j.Seq; break;
    case Owner::TakeOnly: testTime += 10000000; return;
    default: break;
    }
    // W-3b-1: the CP wrote the fence and raised the interrupt.
    EPI_GPU_ISR_RESULT isr = {}; isr.FenceSeq = (ULONG)j.Seq; isr.Int0 = 0x00100000;
    switch (owner)
    {
    case Owner::IsrDpc: { const BOOLEAN ok = EpiW3bIsr(&isr, testTime); assert(ok); (void)ok; EpiW3bDpc(); return; }   // no Complete
    case Owner::IsrNoDpc: { const BOOLEAN ok = EpiW3bIsr(&isr, testTime); assert(ok); (void)ok; testTime += 10000000; return; }
    case Owner::IsrThenComplete:
    {
        const BOOLEAN ok = EpiW3bIsr(&isr, testTime); assert(ok); (void)ok;
        j.Status = STATUS_SUCCESS; j.FenceSeen = (ULONG)j.Seq; EpiW3Complete(&j); EpiW3bDpc(); return;
    }
    case Owner::StaleIsr:
    {
        isr.FenceSeq = (ULONG)j.Seq - 1; const BOOLEAN ok = EpiW3bIsr(&isr, testTime); assert(!ok); (void)ok;
        j.Status = STATUS_SUCCESS; j.FenceSeen = (ULONG)j.Seq; break;
    }
    case Owner::ResetThenIsr:
    {
        EpiW3bCancel(); const BOOLEAN ok = EpiW3bIsr(&isr, testTime); assert(!ok); (void)ok;
        j.Status = STATUS_SUCCESS; j.FenceSeen = (ULONG)j.Seq; break;
    }
    case Owner::IsrDpcOwnerError:
    {
        const BOOLEAN ok = EpiW3bIsr(&isr, testTime); assert(ok); (void)ok;
        j.Status = STATUS_IO_TIMEOUT; EpiW3Complete(&j); return;
    }
    default: break;
    }
    EpiW3Complete(&j);
}

static void Reset(EPI_WDDM* W)
{
    std::memset(W, 0, sizeof(*W));
    g_W3Open = g_W3Taken = g_W3EverOpened = FALSE; g_W3Request = nullptr; g_W3Seq = 0;
    wakes = wakesWithJob = timedWaits = untimedWaits = 0; owner = Owner::Good;
    g_W3bSlot = {}; std::memset((void*)&g_W3b, 0, sizeof(g_W3b)); notifies = 0; lastNotifyFence = 0; lastNotifyW = nullptr;
}
static EPI_DMA_SUB Sub(UINT fence, bool paging, ULONG kind = EPI_DMA_RENDER, UINT seg = 0, ULONGLONG root = 0x17A99D000ULL)
{
    EPI_DMA_SUB s = {}; s.Fence = fence; s.Paging = paging; s.Kind = kind; s.RootSeg = seg; s.RootOffset = root;
    s.RootGeneration = 3; return s;
}
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

int main()
{
    EPI_WDDM w; EPI_WDDM* W = &w;

    // 1. No opt-in: nothing published or counted.
    Reset(W);
    { EPI_DMA_SUB s = Sub(1, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Jobs == 0 && W->T.W3Fallback == 0 && wakes == 0 && timedWaits == 0);

    // 2. Good jobs: kinds, root, sequence, timing.
    Reset(W); EpiW3Open();
    { EPI_DMA_SUB s = Sub(10, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Jobs == 1 && W->T.W3Good == 1 && W->T.W3Fallback == 0 && W->T.W3Disabled == 0);
    CHECK(lastTaken.Seq == 1 && lastTaken.SubmissionFenceId == 10 && lastTaken.Kind == EPI_W3_KIND_PAGING);
    CHECK(lastTaken.RootPa == 0x17A99D000ULL && lastTaken.Generation == 3);
    CHECK(W->T.W3Last.Seq == 1 && W->T.W3Last.Status == STATUS_SUCCESS && W->T.W3Last.FenceSeen == 1);
    CHECK(W->T.W3SumUs == 250 && W->T.W3MaxUs == 250 && W->T.W3GpuSumUs == 120 && W->T.W3GpuMaxUs == 120);
    CHECK(wakes == 1 && wakesWithJob == 1 && untimedWaits == 0);
    { EPI_DMA_SUB s = Sub(11, false, EPI_DMA_PRESENT); EpiW3Fence(W, &s); }
    CHECK(lastTaken.Seq == 2 && lastTaken.Kind == EPI_W3_KIND_PRESENT);
    { EPI_DMA_SUB s = Sub(12, false, EPI_DMA_RENDER, 1, 0x5000); EpiW3Fence(W, &s); }
    CHECK(lastTaken.Seq == 3 && lastTaken.Kind == EPI_W3_KIND_RENDER && lastTaken.RootPa == 0);   // root not in segment 0
    CHECK(W->T.W3Jobs == 3 && W->T.W3Good == 3 && g_W3Request == nullptr && !g_W3Taken);

    // 3. Wrong fence value: disabled, first failure kept, later fences go to the CPU without publishing.
    Reset(W); EpiW3Open(); owner = Owner::WrongFence;
    { EPI_DMA_SUB s = Sub(20, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Jobs == 1 && W->T.W3Good == 0 && W->T.W3Fallback == 1 && W->T.W3Disabled == 1);
    CHECK(W->T.W3LastBad.Seq == 1 && W->T.W3LastBad.Status == STATUS_DATA_ERROR && W->T.W3LastBad.SubmissionFenceId == 20);
    owner = Owner::Good;
    { EPI_DMA_SUB s = Sub(21, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Jobs == 1 && W->T.W3Fallback == 2 && wakes == 1 && W->T.W3LastBad.Seq == 1);

    // 4. Owner error status.
    Reset(W); EpiW3Open(); owner = Owner::Error;
    { EPI_DMA_SUB s = Sub(30, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Disabled == 1 && W->T.W3LastBad.Status == STATUS_IO_TIMEOUT && W->T.W3Fallback == 1);
    CHECK(W->T.W3GpuSumUs == 0);   // GPU time only from good jobs

    // 5. Owner never takes: timeout withdraws the request; a later Take finds nothing.
    Reset(W); EpiW3Open(); owner = Owner::Nothing;
    { EPI_DMA_SUB s = Sub(40, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Disabled == 1 && W->T.W3LastBad.Status == STATUS_IO_TIMEOUT && W->T.W3MaxUs == 1000000);
    CHECK(g_W3Request == nullptr && !g_W3Taken);
    { EPI_W3_JOB j = {}; CHECK(!EpiW3Take(&j)); }

    // 6. Owner takes but never completes: withdrawn; the late Complete (old Seq) writes nothing.
    Reset(W); EpiW3Open(); owner = Owner::TakeOnly;
    { EPI_DMA_SUB s = Sub(50, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Disabled == 1 && W->T.W3LastBad.Status == STATUS_IO_TIMEOUT && g_W3Request == nullptr && !g_W3Taken);
    { EPI_W3_JOB late = lastTaken; late.Status = STATUS_SUCCESS; EpiW3Complete(&late); }
    CHECK(g_W3Request == nullptr && !g_W3Taken);

    // 7. Close while the job waits: cancelled, CPU engine.
    Reset(W); EpiW3Open(); owner = Owner::Close;
    { EPI_DMA_SUB s = Sub(60, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Disabled == 1 && W->T.W3LastBad.Status == STATUS_CANCELLED && W->T.W3Fallback == 1 && !g_W3Open);

    // 8. Mailbox opened earlier and now closed: CPU engine, no publish.
    Reset(W); EpiW3Open(); EpiW3Close();
    { EPI_DMA_SUB s = Sub(70, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Jobs == 0 && W->T.W3Fallback == 1 && W->T.W3Disabled == 0 && wakes == 0);

    // 9. Complete with another Seq is ignored (then times out).
    Reset(W); EpiW3Open(); owner = Owner::StaleSeq;
    { EPI_DMA_SUB s = Sub(80, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Good == 0 && W->T.W3Disabled == 1 && W->T.W3LastBad.Status == STATUS_IO_TIMEOUT);

    // 10. Completion that races the timeout: the final job is used (second, untimed wait).
    Reset(W); EpiW3Open(); owner = Owner::CompleteThenTimeout;
    { EPI_DMA_SUB s = Sub(90, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Good == 1 && W->T.W3Disabled == 0 && untimedWaits == 1);

    // 11. Stop: forget the opt-in only when the owner has closed; Seq restarts.
    Reset(W); EpiW3Open();
    { EPI_DMA_SUB s = Sub(100, true); EpiW3Fence(W, &s); }
    EpiW3ForgetAfterStop();
    CHECK(g_W3EverOpened && g_W3Seq == 0);
    EpiW3Close(); EpiW3ForgetAfterStop();
    CHECK(!g_W3EverOpened);
    { EPI_DMA_SUB s = Sub(101, true); EpiW3Fence(W, &s); }
    CHECK(W->T.W3Fallback == 0 && W->T.W3Jobs == 1);   // next adapter without opt-in: not counted

    // 12. Take without a request / Complete without a request are harmless.
    Reset(W); EpiW3Open();
    { EPI_W3_JOB j = {}; CHECK(!EpiW3Take(&j)); EpiW3Complete(&j); EpiW3Complete(nullptr); }
    CHECK(lockDepth == 0);

    // ---- W-3b-1 (section 9.21.97) ----
    // 13. No interrupt (W-3a owner): the slot ends WORKER_DONE, the worker reports; a late IRQ is a duplicate.
    Reset(W); EpiW3Open();
    { EPI_DMA_SUB s = Sub(110, true); CHECK(!EpiW3Fence(W, &s)); }
    CHECK(notifies == 0 && W->T.W3Good == 1 && (g_W3bSlot.State & 3) == EPI_W3B_WORKER_DONE && g_W3b.InFlightMax == 1);
    { EPI_GPU_ISR_RESULT late = {}; late.FenceSeq = 1; CHECK(!EpiW3bIsr(&late, testTime)); }
    CHECK(notifies == 0 && g_W3b.Dup == 1 && g_W3b.Unknown == 0);

    // 14. ISR reports, DPC wakes the worker without any Complete; the owner's late Complete is ignored.
    Reset(W); EpiW3Open(); owner = Owner::IsrDpc;
    { EPI_DMA_SUB s = Sub(120, true); CHECK(EpiW3Fence(W, &s)); }
    CHECK(notifies == 1 && lastNotifyFence == 120 && lastNotifyW == W && g_W3b.IrqFences == 1 && g_W3b.LastIrqFence == 120);
    CHECK(W->T.W3Good == 1 && W->T.W3Fallback == 0 && W->T.W3Disabled == 0 && untimedWaits == 0);
    CHECK(W->T.W3Last.Status == STATUS_SUCCESS && W->T.W3Last.FenceSeen == 1 && g_W3Request == nullptr && !g_W3Taken);
    CHECK(g_W3b.SumUs == 250 && g_W3b.MaxUs == 250);   // submit -> ISR (simulated 249.5 us)
    { EPI_W3_JOB late = lastTaken; late.Status = STATUS_SUCCESS; late.FenceSeen = 1; EpiW3Complete(&late); }
    CHECK(g_W3Request == nullptr && W->T.W3Good == 1);
    { EPI_GPU_ISR_RESULT dup = {}; dup.FenceSeq = 1; CHECK(!EpiW3bIsr(&dup, testTime)); }   // same fence again
    CHECK(notifies == 1 && g_W3b.Dup == 1);
    { EPI_DMA_SUB s = Sub(121, true); CHECK(EpiW3Fence(W, &s)); }                          // next job, Seq 2
    CHECK(notifies == 2 && lastNotifyFence == 121 && lastTaken.Seq == 2 && W->T.W3Good == 2);
    EpiW3bCopy(&W->T);
    CHECK(W->T.W3bIrqFences == 2 && W->T.W3bIsrDup == 1 && W->T.W3bLastIrqFence == 121 && W->T.W3bInFlightMax == 1);

    // 15. ISR reported but the DPC came after the 1 s wait: still reported once, by the ISR; not a fallback.
    Reset(W); EpiW3Open(); owner = Owner::IsrNoDpc;
    { EPI_DMA_SUB s = Sub(130, true); CHECK(EpiW3Fence(W, &s)); }
    CHECK(notifies == 1 && W->T.W3Good == 1 && W->T.W3Disabled == 0 && W->T.W3Last.Status == STATUS_SUCCESS);
    EpiW3bDpc();   // late DPC: no request any more
    CHECK(g_W3Request == nullptr && lockDepth == 0);

    // 16. ISR then owner Complete (before the DPC): one report (ISR), the worker does not report.
    Reset(W); EpiW3Open(); owner = Owner::IsrThenComplete;
    { EPI_DMA_SUB s = Sub(140, true); CHECK(EpiW3Fence(W, &s)); }
    CHECK(notifies == 1 && W->T.W3Good == 1 && W->T.W3GpuSumUs == 120);

    // 17. Interrupt with an older fence value: not reported; the worker reports after Complete.
    Reset(W); EpiW3Open(); owner = Owner::StaleIsr;
    { EPI_DMA_SUB s = Sub(150, true); CHECK(!EpiW3Fence(W, &s)); }
    CHECK(notifies == 0 && g_W3b.Unknown == 1 && W->T.W3Good == 1);

    // 18. Reset before the interrupt: the ISR must not report; the worker path decides.
    Reset(W); EpiW3Open(); owner = Owner::ResetThenIsr;
    { EPI_DMA_SUB s = Sub(160, true); CHECK(!EpiW3Fence(W, &s)); }
    CHECK(notifies == 0 && W->T.W3Good == 1);

    // 19. ISR reported, owner then returns an error: the fence was written, so it stays reported (no double report).
    Reset(W); EpiW3Open(); owner = Owner::IsrDpcOwnerError;
    { EPI_DMA_SUB s = Sub(170, true); CHECK(EpiW3Fence(W, &s)); }
    CHECK(notifies == 1 && W->T.W3Good == 1 && W->T.W3Disabled == 0);

    // 20. No job (DOD, before the first job, after stop): ISR results never touch W.
    Reset(W);
    { EPI_GPU_ISR_RESULT x = {}; x.FenceSeq = 5; CHECK(!EpiW3bIsr(&x, testTime)); x.FenceSeq = 0; CHECK(!EpiW3bIsr(&x, testTime)); }
    CHECK(notifies == 0 && g_W3b.Unknown == 2 && g_W3b.Dup == 0);
    EpiW3bDpc(); EpiW3bCancel();
    CHECK(g_W3bSlot.State == 0 && lockDepth == 0);

    // 21. 30-bit sequence wrap: Seq 0x40000000 matches FenceSeq 0x40000000; stop clears the slot.
    Reset(W); EpiW3Open(); owner = Owner::IsrDpc; g_W3Seq = 0x3FFFFFFF;
    { EPI_DMA_SUB s = Sub(180, true); CHECK(EpiW3Fence(W, &s)); }
    CHECK(notifies == 1 && lastTaken.Seq == 0x40000000ULL && W->T.W3Good == 1);
    EpiW3Close(); EpiW3ForgetAfterStop();
    CHECK(g_W3bSlot.State == EPI_W3B_FREE && g_W3Seq == 0);

    std::printf(fails ? "w3_test: %d FAILED\n" : "w3_test: all passed\n", fails);
    return fails ? 1 : 0;
}
