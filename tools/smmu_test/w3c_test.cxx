// SPDX-License-Identifier: MIT
// Host test of the W-3c mailbox and paging worker side (src/epinephrine/epi_w3c_worker.inc, G0_GPU_SURVEY 9.21.98).
// The real code is included. GPU VAs map to a host array of pages; the GPU owner is driven from the worker's wait
// (single-threaded), so a wait that nobody would end fails the test.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <cassert>
using LONG = std::int32_t;
using ULONG = std::uint32_t;
using UINT = std::uint32_t;
using LONGLONG = std::int64_t;
using ULONGLONG = std::uint64_t;
using ULONG64 = std::uint64_t;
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
#define __forceinline inline
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS       ((NTSTATUS)0x00000000L)
#define STATUS_PENDING       ((NTSTATUS)0x00000103L)
#define STATUS_UNSUCCESSFUL  ((NTSTATUS)0xC0000001L)
#define STATUS_IO_TIMEOUT    ((NTSTATUS)0xC00000B5L)
#define STATUS_CANCELLED     ((NTSTATUS)0xC0000120L)
#define STATUS_DATA_ERROR    ((NTSTATUS)0xC000003EL)
#define PAGE_SIZE 4096UL
#define EPI_LPAE_AP_RO (1ULL << 7)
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
inline ULONGLONG KeQueryInterruptTimePrecise(ULONG64* qpc) { *qpc = testTime; return testTime; }
inline LONG InterlockedExchange(volatile LONG* p, LONG v) { const LONG o = *p; *p = v; return o; }
inline LONG InterlockedExchangeAdd(volatile LONG* p, LONG v) { const LONG o = *p; *p = o + v; return o; }

#include "../../src/epinephrine/epi_w3.hxx"
#include "../../src/epinephrine/epi_w3c.hxx"

struct DXGK_BUILDPAGINGBUFFER_FILLVIRTUAL { ULONGLONG DestinationVirtualAddress, FillSizeInBytes; UINT FillPattern; };
struct DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL { ULONGLONG SourceVirtualAddress, DestinationVirtualAddress, TransferSizeInBytes; };
struct EPI_DMA_SUB { UINT RootSeg; ULONGLONG RootOffset, RootGeneration; };
struct EPI_TEST_TRACE { ULONG VaFills, VaFillKb, VaXfers, VaXferKb;
                        ULONG W3cJobs, W3cGood, W3cCpu, W3cRedo, W3cDisabled, W3cVerifyFail, W3cKb, W3cSumUs, W3cMaxUs,
                              W3cCacheUs;
                        EPI_W3C_JOB W3cLast, W3cLastBad; };
struct EPI_WDDM { EPI_TEST_TRACE T; };
#define EPI_T(W, f) (*(volatile LONG*)&(W)->T.f)
#define EPI_COUNT(W, f) (++(W)->T.f)

// ---- GPU VA space: VA_BASE + i * PAGE_SIZE -> mem[i] ----
static const ULONGLONG VA_BASE = 0x40000000ULL;
static const ULONG NPAGES = 32;
static UCHAR mem[NPAGES][PAGE_SIZE];
static bool hole[NPAGES], roPage[NPAGES];
static int mapped[3];                   // live mappings per slot
static ULONG mapCalls = 0;
// Cache maintenance seen: bytes cleaned / invalidated per page, and the phase in which it happened.
static ULONG cleanBytes[NPAGES], invBytes[NPAGES];
enum Phase { BEFORE, WAITING, AFTER };
static Phase phase = BEFORE;
static bool cleanAfterPublish = false, invBeforeComplete = false;

static PUCHAR EpiVaMap(EPI_WDDM*, const EPI_DMA_SUB*, ULONGLONG Va, ULONG Slot, BOOLEAN* pMapped, ULONGLONG* Leaf = nullptr)
{
    assert(Slot < 2 && lockDepth == 0 && phase != WAITING);   // the worker leaves the range alone while waiting
    *pMapped = FALSE; ++mapCalls;
    if (Va < VA_BASE || Va >= VA_BASE + NPAGES * PAGE_SIZE) { return nullptr; }
    const ULONG i = (ULONG)((Va - VA_BASE) / PAGE_SIZE);
    if (hole[i]) { return nullptr; }
    if (Leaf) { *Leaf = roPage[i] ? EPI_LPAE_AP_RO : 0; }
    *pMapped = TRUE; ++mapped[Slot];
    return mem[i] + (Va & (PAGE_SIZE - 1));
}
static VOID EpiUnmapPage(EPI_WDDM*, ULONG Slot, PUCHAR Va, BOOLEAN Mapped)
{
    assert(Mapped && ((Va - &mem[0][0]) % PAGE_SIZE) == 0);
    --mapped[Slot]; assert(mapped[Slot] >= 0);
}
static VOID EpiW2Cache(PVOID Va, ULONG Bytes, BOOLEAN Read)
{
    const std::ptrdiff_t off = static_cast<PUCHAR>(Va) - &mem[0][0];
    assert(Bytes != 0 && off >= 0 && (ULONG)(off % PAGE_SIZE) + Bytes <= PAGE_SIZE);   // within one page
    const ULONG i = (ULONG)(off / PAGE_SIZE);
    if (Read) { invBytes[i] += Bytes; if (phase != AFTER) { invBeforeComplete = true; } }
    else { cleanBytes[i] += Bytes; if (phase != BEFORE) { cleanAfterPublish = true; } }
}
static PUCHAR Host(ULONGLONG Va) { return mem[(Va - VA_BASE) / PAGE_SIZE] + (Va & (PAGE_SIZE - 1)); }
static void Fill(ULONGLONG Va, ULONGLONG Size, ULONG P)
{ for (ULONGLONG o = 0; o < Size; o += 4) { std::memcpy(Host(Va + o), &P, 4); } }
static void Copy(ULONGLONG Dst, ULONGLONG Src, ULONGLONG Size)
{ for (ULONGLONG o = 0; o < Size; ++o) { *Host(Dst + o) = *Host(Src + o); } }

static ULONG cpuFills = 0, cpuXfers = 0;
static VOID EpiRunFillVirtual(EPI_WDDM* W, const EPI_DMA_SUB*, const DXGK_BUILDPAGINGBUFFER_FILLVIRTUAL* F)
{ assert(F != nullptr); ++cpuFills; Fill(F->DestinationVirtualAddress, F->FillSizeInBytes, F->FillPattern); ++W->T.VaFills; }
static VOID EpiRunTransferVirtual(EPI_WDDM* W, const EPI_DMA_SUB*, const DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL* T)
{ assert(T != nullptr); ++cpuXfers; Copy(T->DestinationVirtualAddress, T->SourceVirtualAddress, T->TransferSizeInBytes); ++W->T.VaXfers; }

static ULONG wakes = 0;
VOID EpiGpuSessionWake() { assert(lockDepth == 0 && phase == BEFORE); ++wakes; phase = WAITING; }

inline NTSTATUS KeWaitForSingleObject(KEVENT* e, int, int, BOOLEAN, LARGE_INTEGER* t);   // the owner, below
static BOOLEAN EpiGpuQuarantined() { return FALSE; }
#include "../../src/epinephrine/epi_w3c_worker.inc"

// ---- the GPU owner, run from the worker's wait ----
enum OwnerMode { DO_IT, BAD_FIRST, BAD_MIDDLE, BAD_LAST, STOP_TAKEN, FAIL, SKIP_LAST, CLOSE_UNTAKEN, CLOSE_TAKEN, PENDING_STATUS, TAMPER };
static OwnerMode mode = DO_IT;
static EPI_W3C_JOB taken;
static ULONG takes = 0;
inline NTSTATUS KeWaitForSingleObject(KEVENT* e, int, int, BOOLEAN, LARGE_INTEGER* t)
{
    assert(lockDepth == 0 && t == nullptr && phase == WAITING);   // no timeout (W-2b rule)
    EPI_W3C_JOB j = {};
    if (mode == CLOSE_UNTAKEN) { EpiW3cClose(); }
    else
    {
        const bool ok = EpiW3cTake(&j); assert(ok); (void)ok; ++takes; taken = j;
        assert(!EpiW3cTake(&j));   // one job at a time
        testTime += 1234;          // 123.4 us
        if (mode==STOP_TAKEN) {
            EpiW3cStopAccepting();
            assert(!e->Signaled && g_W3cRequest && g_W3cTaken);
        }
        if (mode <= STOP_TAKEN || mode == TAMPER)
        {
            if (j.Op == EPI_W3C_OP_FILL) { Fill(j.DstVa, j.Size, j.Pattern); } else { Copy(j.DstVa, j.SrcVa, j.Size); }
            if (mode == BAD_FIRST) { *Host(j.DstVa) ^= 1; }
            if (mode == BAD_MIDDLE) { *Host(j.DstVa + PAGE_SIZE) ^= 1; }
            if (mode == BAD_LAST) { *Host(j.DstVa + j.Size - 4) ^= 1; }
            j.Status = STATUS_SUCCESS; j.GpuUs = 100;
            if (mode == TAMPER) { j.DstVa += 4; j.Size = 4; j.Pattern ^= 1; }   // ignored: worker keeps its copy
            EpiW3cComplete(&j);
        }
        else if (mode == SKIP_LAST)
        {
            Fill(j.DstVa, j.Size - 4, j.Pattern); j.Status = STATUS_SUCCESS; EpiW3cComplete(&j);
        }
        else if (mode == FAIL) { j.Status = STATUS_IO_TIMEOUT; EpiW3cComplete(&j); }
        else if (mode == PENDING_STATUS) { j.Status = STATUS_PENDING; EpiW3cComplete(&j); }
        else if (mode == CLOSE_TAKEN) { EpiW3cClose(); j.Status = STATUS_SUCCESS; EpiW3cComplete(&j); }   // late
    }
    assert(e->Signaled);   // otherwise the worker would wait forever
    phase = AFTER;
    return STATUS_SUCCESS;
}

static EPI_WDDM w; static EPI_WDDM* const W = &w;
static EPI_DMA_SUB S = { 0, 0x17A99D000ULL, 7 };
static void Reset(ULONG ops, bool open = true)
{
    std::memset(W, 0, sizeof(*W));
    std::memset(mem, 0, sizeof(mem)); std::memset(hole, 0, sizeof(hole)); std::memset(roPage, 0, sizeof(roPage));
    std::memset(cleanBytes, 0, sizeof(cleanBytes)); std::memset(invBytes, 0, sizeof(invBytes));
    std::memset(mapped, 0, sizeof(mapped));
    g_W3cOps = 0; g_W3cEverOpened = FALSE; g_W3cTaken = FALSE; g_W3cRequest = nullptr;
    if (open) { EpiW3cOpen(ops); }
    S = { 0, 0x17A99D000ULL, 7 };
    mode = DO_IT; takes = wakes = cpuFills = cpuXfers = mapCalls = 0; taken = {};
    phase = BEFORE; cleanAfterPublish = invBeforeComplete = false;
}
static void Settle()
{
    assert(mapped[0] == 0 && mapped[1] == 0 && lockDepth == 0);
    assert(!cleanAfterPublish && !invBeforeComplete);
    assert(g_W3cRequest == nullptr);
    phase = BEFORE;
}
static bool RunFill(ULONGLONG va, ULONGLONG size, ULONG pat)
{
    DXGK_BUILDPAGINGBUFFER_FILLVIRTUAL f = { va, size, pat };
    const bool r = EpiW3cFill(W, &S, &f); Settle(); return r;
}
static bool RunCopy(ULONGLONG dst, ULONGLONG src, ULONGLONG size)
{
    DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL t = { src, dst, size };
    const bool r = EpiW3cTransfer(W, &S, &t); Settle(); return r;
}
static bool Filled(ULONGLONG va, ULONGLONG size, ULONG pat)
{ for (ULONGLONG o = 0; o < size; o += 4) { ULONG v; std::memcpy(&v, Host(va + o), 4); if (v != pat) { return false; } } return true; }
static bool Same(ULONGLONG a, ULONGLONG b, ULONGLONG size)
{ for (ULONGLONG o = 0; o < size; ++o) { if (*Host(a + o) != *Host(b + o)) { return false; } } return true; }
// Bytes of [va, va+size) that fall in page i.
static ULONG InPage(ULONGLONG va, ULONGLONG size, ULONG i)
{
    const ULONGLONG p0 = VA_BASE + (ULONGLONG)i * PAGE_SIZE, p1 = p0 + PAGE_SIZE;
    const ULONGLONG a = va > p0 ? va : p0, b = (va + size) < p1 ? (va + size) : p1;
    return b > a ? (ULONG)(b - a) : 0;
}
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void TestClosedNeverOpened()
{
    Reset(0, false);
    CHECK(!RunFill(VA_BASE, 8192, 1));
    CHECK(W->T.W3cCpu == 0 && W->T.W3cJobs == 0 && wakes == 0 && mapCalls == 0);   // no counters before the first Open
}
static void TestFillGood()
{
    Reset(EPI_W3C_OP_FILL);
    const ULONGLONG va = VA_BASE + PAGE_SIZE + 0x40, size = 3 * PAGE_SIZE - 0x40 + 0x100;   // 4 pages touched
    CHECK(RunFill(va, size, 0xA5A55A5A));
    CHECK(Filled(va, size, 0xA5A55A5A) && cpuFills == 0 && takes == 1 && wakes == 1);
    CHECK(taken.Op == EPI_W3C_OP_FILL && taken.Flags == 0 && taken.RootPa == S.RootOffset && taken.Generation == 7 &&
          taken.DstVa == va && taken.SrcVa == 0 && taken.Size == size && taken.Pattern == 0xA5A55A5A &&
          taken.Status == STATUS_PENDING && taken.Reserved == 0);
    for (ULONG i = 0; i < NPAGES; ++i) { CHECK(cleanBytes[i] == InPage(va, size, i) && invBytes[i] == InPage(va, size, i)); }
    CHECK(W->T.W3cJobs == 1 && W->T.W3cGood == 1 && W->T.W3cRedo == 0 && W->T.W3cDisabled == 0 && W->T.W3cCpu == 0);
    CHECK(W->T.W3cKb == (ULONG)(size / 1024) && W->T.VaFills == 1 && W->T.VaFillKb == (ULONG)(size / 1024));
    CHECK(W->T.W3cSumUs == 123 && W->T.W3cMaxUs == 123);
    CHECK(W->T.W3cLast.Status == STATUS_SUCCESS && W->T.W3cLast.GpuUs == 100 && W->T.W3cLast.DstVa == va);
    // A second fill reuses the mailbox.
    CHECK(RunFill(VA_BASE, PAGE_SIZE, 3) && W->T.W3cGood == 2 && takes == 2 && W->T.W3cSumUs == 246);
}
static void TestCopyGood()
{
    Reset(EPI_W3C_OP_FILL | EPI_W3C_OP_COPY);
    for (ULONG i = 0; i < 4 * PAGE_SIZE; ++i) { mem[i / PAGE_SIZE][i % PAGE_SIZE] = (UCHAR)(i * 7 + 1); }
    const ULONGLONG src = VA_BASE + 0x10, dst = VA_BASE + 8 * PAGE_SIZE + 0x800, size = 3 * PAGE_SIZE + 0x20;
    CHECK(RunCopy(dst, src, size));
    CHECK(Same(dst, src, size) && cpuXfers == 0 && taken.Op == EPI_W3C_OP_COPY && taken.SrcVa == src && taken.DstVa == dst);
    for (ULONG i = 0; i < NPAGES; ++i)
    { CHECK(cleanBytes[i] == InPage(src, size, i) + InPage(dst, size, i) && invBytes[i] == InPage(dst, size, i)); }
    CHECK(W->T.W3cGood == 1 && W->T.VaXfers == 1 && W->T.VaXferKb == (ULONG)(size / 1024));
}
static void TestOpNotAccepted()
{
    Reset(EPI_W3C_OP_FILL);
    CHECK(!RunCopy(VA_BASE + 8 * PAGE_SIZE, VA_BASE, PAGE_SIZE));
    CHECK(W->T.W3cCpu == 1 && takes == 0 && wakes == 0);
    Reset(EPI_W3C_OP_COPY);
    CHECK(!RunFill(VA_BASE, PAGE_SIZE, 1) && W->T.W3cCpu == 1);
    CHECK(RunCopy(VA_BASE + 8 * PAGE_SIZE, VA_BASE, PAGE_SIZE) && W->T.W3cGood == 1);
}
static void TestIneligible()
{
    struct Case { const char* name; ULONGLONG dst, src, size; UINT seg; ULONGLONG root; int hole, ro; bool copy; };
    const ULONGLONG B = VA_BASE;
    const Case cases[] = {
        { "small", B, 0, PAGE_SIZE - 4, 0, 0x17A99D000ULL, -1, -1, false },
        { "va unaligned", B + 2, 0, PAGE_SIZE, 0, 0x17A99D000ULL, -1, -1, false },
        { "size unaligned", B, 0, PAGE_SIZE + 2, 0, 0x17A99D000ULL, -1, -1, false },
        { "root segment", B, 0, PAGE_SIZE, 2, 0x1000ULL, -1, -1, false },
        { "root unaligned", B, 0, PAGE_SIZE, 0, 0x17A99D100ULL, -1, -1, false },
        { "root zero", B, 0, PAGE_SIZE, 0, 0, -1, -1, false },
        { "root high", B, 0, PAGE_SIZE, 0, 1ULL << 36, -1, -1, false },
        { "va high", (1ULL << 36) - PAGE_SIZE / 2, 0, PAGE_SIZE, 0, 0x17A99D000ULL, -1, -1, false },
        { "va zero", 0, 0, PAGE_SIZE, 0, 0x17A99D000ULL, -1, -1, false },
        { "hole", B, 0, 4 * PAGE_SIZE, 0, 0x17A99D000ULL, 2, -1, false },
        { "read-only", B, 0, 4 * PAGE_SIZE, 0, 0x17A99D000ULL, -1, 3, false },
        { "overlap", B + PAGE_SIZE, B, 2 * PAGE_SIZE, 0, 0x17A99D000ULL, -1, -1, true },
        { "overlap back", B, B + PAGE_SIZE, 2 * PAGE_SIZE, 0, 0x17A99D000ULL, -1, -1, true },
        { "src unaligned", B + 8 * PAGE_SIZE, B + 1, PAGE_SIZE, 0, 0x17A99D000ULL, -1, -1, true },
        { "src hole", B + 8 * PAGE_SIZE, B, 2 * PAGE_SIZE, 0, 0x17A99D000ULL, 1, -1, true },
        { "src zero", B + 8 * PAGE_SIZE, 0, PAGE_SIZE, 0, 0x17A99D000ULL, -1, -1, true },
    };
    for (const Case& c : cases)
    {
        Reset(EPI_W3C_OP_FILL | EPI_W3C_OP_COPY);
        S.RootSeg = c.seg; S.RootOffset = c.root;
        if (c.hole >= 0) { hole[c.hole] = true; }
        if (c.ro >= 0) { roPage[c.ro] = true; }
        const bool r = c.copy ? RunCopy(c.dst, c.src, c.size) : RunFill(c.dst, c.size, 9);
        if (r || W->T.W3cCpu != 1 || takes != 0 || wakes != 0 || W->T.W3cJobs != 0)
        { std::printf("FAIL ineligible case '%s'\n", c.name); ++failures; }
    }
    // Adjacent, non-overlapping ranges are eligible.
    Reset(EPI_W3C_OP_COPY);
    CHECK(RunCopy(VA_BASE + 2 * PAGE_SIZE, VA_BASE, 2 * PAGE_SIZE) && W->T.W3cGood == 1);
}
static void TestFailureRedo()
{
    Reset(EPI_W3C_OP_FILL | EPI_W3C_OP_COPY);
    mode = FAIL;
    CHECK(RunFill(VA_BASE, 2 * PAGE_SIZE, 0x11223344));
    CHECK(Filled(VA_BASE, 2 * PAGE_SIZE, 0x11223344) && cpuFills == 1);
    CHECK(W->T.W3cRedo == 1 && W->T.W3cDisabled == 1 && W->T.W3cVerifyFail == 0 && W->T.W3cGood == 0);
    CHECK(W->T.W3cLastBad.Status == STATUS_IO_TIMEOUT && W->T.W3cLastBad.Size == 2 * PAGE_SIZE);
    CHECK(invBytes[0] == PAGE_SIZE && invBytes[1] == PAGE_SIZE);   // invalidated before the CPU redo
    // Disabled: the next ops stay on the CPU and the first bad job is retained.
    mode = DO_IT;
    CHECK(!RunFill(VA_BASE, PAGE_SIZE, 5) && !RunCopy(VA_BASE + 8 * PAGE_SIZE, VA_BASE, PAGE_SIZE));
    CHECK(W->T.W3cCpu == 2 && takes == 1 && W->T.W3cLastBad.Status == STATUS_IO_TIMEOUT);
}
static void TestVerifyMismatch()
{
    Reset(EPI_W3C_OP_FILL);
    mode = SKIP_LAST;
    CHECK(RunFill(VA_BASE + 0x100, 2 * PAGE_SIZE, 0xCAFEF00D));
    CHECK(Filled(VA_BASE + 0x100, 2 * PAGE_SIZE, 0xCAFEF00D) && cpuFills == 1);
    CHECK(W->T.W3cVerifyFail == 1 && W->T.W3cRedo == 1 && W->T.W3cDisabled == 1 && W->T.W3cGood == 0);
    CHECK(W->T.W3cLastBad.Status == STATUS_DATA_ERROR && W->T.W3cLast.Status == STATUS_DATA_ERROR);
    // Copy mismatch (owner did nothing but claimed success).
    Reset(EPI_W3C_OP_COPY);
    for (ULONG i = 0; i < PAGE_SIZE; ++i) { mem[0][i] = (UCHAR)(i + 1); }
    mode = PENDING_STATUS;   // also checks PENDING -> UNSUCCESSFUL
    CHECK(RunCopy(VA_BASE + 8 * PAGE_SIZE, VA_BASE, PAGE_SIZE));
    CHECK(Same(VA_BASE + 8 * PAGE_SIZE, VA_BASE, PAGE_SIZE) && cpuXfers == 1);
    CHECK(W->T.W3cLastBad.Status == STATUS_UNSUCCESSFUL && W->T.W3cVerifyFail == 0 && W->T.W3cRedo == 1);
}
static void TestTamperIgnored()
{
    Reset(EPI_W3C_OP_FILL);
    mode = TAMPER;
    CHECK(RunFill(VA_BASE, 2 * PAGE_SIZE, 0x5555AAAA));
    CHECK(W->T.W3cGood == 1 && W->T.W3cLast.DstVa == VA_BASE && W->T.W3cLast.Size == 2 * PAGE_SIZE &&
          W->T.W3cLast.Pattern == 0x5555AAAA);
}
static void TestClose()
{
    Reset(EPI_W3C_OP_FILL);
    mode = CLOSE_UNTAKEN;
    CHECK(RunFill(VA_BASE, PAGE_SIZE, 0x77));
    CHECK(Filled(VA_BASE, PAGE_SIZE, 0x77) && cpuFills == 1 && takes == 0);
    CHECK(W->T.W3cLastBad.Status == STATUS_CANCELLED && W->T.W3cRedo == 1);
    // After Close nothing is handed over (counted as CPU), even once W-3c would be re-enabled.
    W->T.W3cDisabled = 0;
    CHECK(!RunFill(VA_BASE, PAGE_SIZE, 1) && W->T.W3cCpu == 1);
    EPI_W3C_JOB j = {};
    CHECK(!EpiW3cTake(&j));
    Reset(EPI_W3C_OP_FILL);
    mode = CLOSE_TAKEN;   // Close after Take; the late Complete is ignored
    CHECK(RunFill(VA_BASE, PAGE_SIZE, 0x99) && W->T.W3cLastBad.Status == STATUS_CANCELLED && cpuFills == 1);
}
static void TestCompleteWithoutTake()
{
    Reset(EPI_W3C_OP_FILL);
    EPI_W3C_JOB j = {}; j.Status = STATUS_SUCCESS;
    EpiW3cComplete(&j);   // nothing pending: ignored
    CHECK(g_W3cRequest == nullptr && !EpiW3cTake(&j));
    CHECK(RunFill(VA_BASE, PAGE_SIZE, 2) && W->T.W3cGood == 1);
}

static void TestEndpoints()
{
    for (bool copy : {false,true}) for (bool light : {false,true})
    for (OwnerMode fault : {DO_IT,BAD_FIRST,BAD_MIDDLE,BAD_LAST})
    {
        Reset(3 | (light ? EPI_W3C_ENDPOINTS : 0));
        mode=fault;
        const ULONGLONG dst=VA_BASE+8*PAGE_SIZE, src=VA_BASE+4, size=3*PAGE_SIZE;
        Fill(src,size,0x12345678);
        CHECK(copy ? RunCopy(dst,src,size) : RunFill(dst,size,0x12345678));
        const bool miss=light && fault==BAD_MIDDLE;
        CHECK(W->T.W3cVerifyFail==(ULONG)(fault!=DO_IT && !miss));
        CHECK(W->T.W3cRedo==W->T.W3cVerifyFail);
        CHECK(Same(dst,src,size)!=miss);
        for (ULONG i=8;i<11;++i) { CHECK(invBytes[i]==PAGE_SIZE); }
    }
}

int main()
{
    Reset(EPI_W3C_OP_FILL);
    mode=STOP_TAKEN;
    CHECK(RunFill(VA_BASE,PAGE_SIZE,11) && W->T.W3cGood==1);
    CHECK(!RunFill(VA_BASE,PAGE_SIZE,22) && W->T.W3cCpu==1 && takes==1);
    EpiW3cClose();
    TestEndpoints();
    TestClosedNeverOpened();
    TestFillGood();
    TestCopyGood();
    TestOpNotAccepted();
    TestIneligible();
    TestFailureRedo();
    TestVerifyMismatch();
    TestTamperIgnored();
    TestClose();
    TestCompleteWithoutTake();
    if (failures != 0) { std::printf("w3c_test: %d failure(s)\n", failures); return 1; }
    std::printf("w3c_test: all cases passed (including 16 endpoint variants)\n");
    return 0;
}
