// SPDX-License-Identifier: MIT
// Host unit tests for W-5a user-mode PM4 IB1 worker & owner paths (epi_w5_worker.inc + epi_w5_owner.inc).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t  UCHAR;
typedef UCHAR*   PUCHAR;
typedef uint32_t ULONG;
typedef int32_t  LONG;
typedef uint64_t ULONGLONG;
typedef int64_t  LONGLONG;
typedef uint8_t  BOOLEAN;
typedef uint32_t UINT;
typedef size_t   SIZE_T;
typedef void*    PVOID;
typedef void*    HANDLE;
typedef int32_t  NTSTATUS;
typedef ULONG    KIRQL;
typedef ULONG    KSPIN_LOCK;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { LONGLONG QuadPart; } PHYSICAL_ADDRESS;
typedef struct { BOOLEAN Signaled; } KEVENT;

#define VOID void
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096UL
#define REG_BINARY 3
#ifndef _In_
#define _In_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#ifndef _Out_
#define _Out_
#endif
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_PENDING ((NTSTATUS)0x00000103L)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#define STATUS_ACCESS_VIOLATION ((NTSTATUS)0xC0000005L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184L)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185L)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011L)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5L)
#define STATUS_CANCELLED ((NTSTATUS)0xC0000120L)
#define STATUS_NOT_FOUND ((NTSTATUS)0xC0000225L)
#define NotificationEvent 0
#define Executive 0
#define KernelMode 0
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define EPI_SMMU_FSR_FAULT_MASK 0x7FFFFFFFUL
#define EPI_GPU_IRQ_BIT 0x00000001UL
#define EPI_DMA_RENDER 1UL

static inline LONG InterlockedIncrement(volatile LONG* p) { return ++(*p); }
static inline LONG InterlockedExchange(volatile LONG* p, LONG v) { LONG old = *p; *p = v; return old; }
static ULONGLONG KeQueryInterruptTimePrecise(ULONGLONG* Qpc);
static inline VOID KeAcquireSpinLock(KSPIN_LOCK*, KIRQL* irql) { *irql = 0; }
static inline VOID KeReleaseSpinLock(KSPIN_LOCK*, KIRQL) {}
static inline VOID KeInitializeEvent(KEVENT* e, int, BOOLEAN s) { e->Signaled = s; }
static inline VOID KeSetEvent(KEVENT* e, int, BOOLEAN) { e->Signaled = TRUE; }
static inline VOID KeMemoryBarrier(VOID) {}
static ULONG g_W5IrqArms = 0, g_W5IrqDisarms = 0, g_W5IrqWaits = 0;
static inline VOID KeStallExecutionProcessor(ULONG) {}
static inline VOID EpiGpuIrqW5Arm() { ++g_W5IrqArms; }
static inline VOID EpiGpuIrqW5Disarm() { ++g_W5IrqDisarms; }
static inline VOID EpiGpuIrqW5Wait(ULONG) { ++g_W5IrqWaits; }

#include "../../src/epinephrine/epi_w5.hxx"

// ---- Worker mock state ----
struct EPI_DMA_SUB {
    ULONGLONG DmaVa;
    ULONG     End;
    UINT      Fence;
    ULONG     Kind;
    BOOLEAN   Paging;
    UINT      RootSeg;
    ULONGLONG RootOffset;
};

struct EPI_WDDM {
    EPI_W5_WORKER_TRACE W5;
};

static ULONG g_Walks, g_Flushes, g_PtLive;
static BOOLEAN g_MapShouldFail = FALSE;
static ULONGLONG g_MapFailVa = 0;
static BOOLEAN EpiVaResolve(EPI_WDDM*, const EPI_DMA_SUB*, ULONGLONG Va, ULONGLONG* Pa)
{
    ++g_Walks; ++g_PtLive;
    *Pa = Va + PAGE_SIZE;
    return !(g_MapShouldFail && (g_MapFailVa == 0 || (Va & ~0xFFFULL) == g_MapFailVa));
}
static VOID EpiPtCacheFlush(EPI_WDDM*) { ++g_Flushes; g_PtLive=0; }

static VOID (*g_OnWake)(VOID) = NULL;
static VOID EpiGpuSessionWake(VOID)
{
    if (g_OnWake != NULL) { g_OnWake(); }
}

static NTSTATUS KeWaitForSingleObject(KEVENT* e, int, int, BOOLEAN, LARGE_INTEGER*)
{
    return e->Signaled ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

#include "../../src/epinephrine/epi_w5_worker.inc"
#include "../../src/epinephrine/epi_w2b.hxx"
#include "../../src/epinephrine/epi_w2b_worker.inc"

// ---- Owner mock state (tests PM4 construction + GmuW5Run + GmuW5Detached) ----
static const ULONG GmuW3FenceIova = 0x70300000UL;
struct GMU_REGION { ULONG Iova, Size, Flags; PVOID Va; PHYSICAL_ADDRESS Pa; BOOLEAN Mapped, External; };
struct GMU_G2_TRACE { ULONG Rptr, WptrAfter, ShadowAfter, WptrWrites, Reason; };
struct GMU_P1_TRACE { GMU_G2_TRACE Cp; };
struct GMU_H1_WORK { ULONG W2Extra; };
struct GMU_PIPE { struct { ULONG InFlight, RingUsed; } T; BOOLEAN Initialized; };
struct GMU_IRQ { BOOLEAN TrialDone; };
struct GMU_W3C_WORK { ULONG Words[64]; ULONG Count; };
struct GMU_TEST {
    PVOID Smmu;
    GMU_PIPE Pipe;
    GMU_IRQ Irq;
    BOOLEAN W3b0;
    GMU_W3C_WORK W3c;
    GMU_W5_WORK W5;
};
struct GMU_P2_CTX {
    GMU_TEST* S;
    volatile ULONG* Cc;
    const VOID* T;
    GMU_P1_TRACE* G;
    volatile ULONG *Cp, *Gpu, *Shadow, *Words;
    GMU_H1_WORK* W;
};

static ULONG g_FencePage[1024];
static ULONG g_RingWords[4096];
static ULONG g_CpRegs[0x200];
static ULONG g_GpuRegs[0x300];
static GMU_REGION g_FenceRegion = { GmuW3FenceIova, PAGE_SIZE, 3, g_FencePage, { 0x80000000LL }, TRUE, FALSE };
static ULONGLONG g_MockNow = 1000000ULL;
static ULONGLONG g_MockBootRoot = 0x10000000ULL | (1ULL << 48);
static ULONG g_MockFsr = 0;
static ULONG g_MockCpProtectOnWptr = 0;
static BOOLEAN g_MockHangWptr = FALSE;
static BOOLEAN g_MockVerifyBootFail = FALSE;
static ULONG g_DiagWrites = 0;
static GMU_W5_TRACE g_LastDiag = {};

static ULONG g_CapturedPktCount = 0;
static ULONG g_CapturedPkts[4][64];
static ULONG g_CapturedLens[4];

static ULONG GmuW3cOdd(ULONG Value)
{
    Value ^= Value >> 16; Value ^= Value >> 8; Value ^= Value >> 4; Value ^= Value >> 2; Value ^= Value >> 1;
    return (~Value) & 1;
}
static VOID GmuW3cPut(GMU_W3C_WORK* W, ULONG Value)
{
    if (W->Count < RTL_NUMBER_OF(W->Words)) { W->Words[W->Count] = Value; }
    ++W->Count;
}
static VOID GmuW3cPkt(GMU_W3C_WORK* W, ULONG Op, ULONG Count)
{
    GmuW3cPut(W, 0x70000000UL | (Op << 16) | (GmuW3cOdd(Op) << 23) | Count | (GmuW3cOdd(Count) << 15));
}
static VOID GmuW3cIdle(GMU_W3C_WORK* W) { GmuW3cPkt(W, 0x26, 0); }
static VOID GmuW3cEvent(GMU_W3C_WORK* W, ULONG Event) { GmuW3cPkt(W, 0x46, 1); GmuW3cPut(W, Event); }
static VOID GmuW3cStamp(GMU_W3C_WORK* W, ULONG Event, ULONG Offset, ULONG Value)
{
    GmuW3cPkt(W, 0x46, 4);
    GmuW3cPut(W, Event);
    GmuW3cPut(W, GmuW3FenceIova + Offset);
    GmuW3cPut(W, 0xFFFFFFFFUL);
    GmuW3cPut(W, Value);
}
static VOID GmuW3cRoot(GMU_W3C_WORK* W, ULONGLONG Root)
{
    GmuW3cPkt(W, 0x53, 4);
    GmuW3cPut(W, static_cast<ULONG>(Root));
    GmuW3cPut(W, static_cast<ULONG>(Root >> 32));
    GmuW3cPut(W, 0);
    GmuW3cPut(W, 0);
    GmuW3cEvent(W, 0x31);
    GmuW3cIdle(W);
}
static VOID GmuW3cFlush(GMU_W3C_WORK* W)
{
    GmuW3cStamp(W, 0x1D, 12, 0);
    GmuW3cIdle(W);
    GmuW3cEvent(W, 0x19);
    GmuW3cIdle(W);
}

static ULONGLONG GmuW3Now(VOID) { g_MockNow += 100ULL; return g_MockNow; }
static ULONGLONG KeQueryInterruptTime(VOID) { return g_MockNow; }
static ULONGLONG KeQueryInterruptTimePrecise(ULONGLONG* Qpc) { *Qpc = g_MockNow; return g_MockNow; }
static ULONG GmuA1Us(ULONGLONG ticks) { return static_cast<ULONG>(ticks / 10ULL); }
static ULONG GmuW3PipeTail(GMU_P2_CTX* X) { return X->W->W2Extra % 4096; }
static ULONG READ_REGISTER_ULONG(volatile ULONG* p) { return *p; }

static GMU_P2_CTX* g_ActiveCtx = NULL;
static VOID WRITE_REGISTER_ULONG(volatile ULONG* p, ULONG v)
{
    *p = v;
    if (g_ActiveCtx != NULL && p == g_ActiveCtx->Cp + 7)
    {
        // Capture submitted RB0 words from previous Rptr to v.
        const ULONG start = g_ActiveCtx->G->Cp.Rptr;
        const ULONG len = (v + 4096 - start) % 4096;
        if (g_CapturedPktCount < 4 && len <= 64)
        {
            g_CapturedLens[g_CapturedPktCount] = len;
            for (ULONG i = 0; i < len; ++i) { g_CapturedPkts[g_CapturedPktCount][i] = g_RingWords[(start + i) % 4096]; }
            ++g_CapturedPktCount;
        }
        if (g_MockCpProtectOnWptr != 0)
        {
            g_CpRegs[0x24] = g_MockCpProtectOnWptr;
        }
        else if (!g_MockHangWptr)
        {
            g_ActiveCtx->G->Cp.Rptr = v;
            g_ActiveCtx->G->Cp.WptrAfter = v;
            g_ActiveCtx->G->Cp.ShadowAfter = v;
            // Packet 1 stamps DWORD2=1, Packet 2 stamps DWORD2=2.
            g_FencePage[2] = (g_CapturedPktCount == 1) ? 1UL : 2UL;
        }
        else
        {
            g_MockNow += 2500000ULL + 1000ULL;
        }
    }
}

static NTSTATUS GmuP1Live(GMU_TEST*, volatile ULONG*, const VOID*, GMU_P1_TRACE*, volatile ULONG*, volatile ULONG*, volatile ULONG*)
{
    return STATUS_SUCCESS;
}
static NTSTATUS GmuP1Ahb(GMU_TEST*, volatile ULONG*, const VOID*, GMU_P1_TRACE*, volatile ULONG*, volatile ULONG*, volatile ULONG*, ULONG, ULONGLONG)
{
    return STATUS_SUCCESS;
}
static NTSTATUS GmuW2CheckBases(GMU_P2_CTX*) { return STATUS_SUCCESS; }
static NTSTATUS EpiSmmuQueryWddm(PVOID, ULONGLONG* Boot) { *Boot = g_MockBootRoot; return STATUS_SUCCESS; }
static NTSTATUS EpiSmmuVerifyWddmBoot(PVOID) { return g_MockVerifyBootFail ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS; }
static NTSTATUS EpiSmmuQueryBankFault(PVOID, ULONG, ULONG* Fsr, ULONGLONG* Addr, ULONG* Syn)
{
    *Fsr = g_MockFsr;
    *Addr = g_MockFsr ? 0x12345000ULL : 0ULL;
    *Syn = 0;
    return STATUS_SUCCESS;
}
static ULONG EpiGpuIrqExpectedMask(VOID) { return EPI_GPU_IRQ_BIT; }
static GMU_REGION* GmuFind(GMU_TEST*, ULONG Iova, ULONG Size)
{
    return (Iova == GmuW3FenceIova && Size == PAGE_SIZE) ? &g_FenceRegion : NULL;
}
static VOID EpiSetValue(HANDLE, const wchar_t*, ULONG, const VOID* Data, ULONG Bytes)
{
    ++g_DiagWrites;
    if (Data != NULL && Bytes == sizeof(GMU_W5_TRACE)) { memcpy(&g_LastDiag, Data, sizeof(g_LastDiag)); }
}

#include "../../src/epinephrine/epi_w5_owner.inc"

static int g_Fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s (line %d)\n", (msg), __LINE__); ++g_Fails; } } while (0)

static void ResetOwnerMock(GMU_TEST* S, GMU_P1_TRACE* G, GMU_H1_WORK* H, GMU_P2_CTX* X)
{
    memset(S, 0, sizeof(*S));
    memset(G, 0, sizeof(*G));
    memset(H, 0, sizeof(*H));
    memset(g_FencePage, 0, sizeof(g_FencePage));
    memset(g_RingWords, 0, sizeof(g_RingWords));
    memset(g_CpRegs, 0, sizeof(g_CpRegs));
    memset(g_GpuRegs, 0, sizeof(g_GpuRegs));
    g_MockFsr = 0;
    g_MockCpProtectOnWptr = 0;
    g_MockHangWptr = FALSE;
    g_MockVerifyBootFail = FALSE;
    g_CapturedPktCount = 0;
    g_DiagWrites = 0;
    S->W5.Enabled = TRUE;
    S->W3b0 = TRUE;
    S->Irq.TrialDone = TRUE;
    X->S = S; X->G = G; X->W = H;
    X->Cp = g_CpRegs; X->Gpu = g_GpuRegs; X->Words = g_RingWords;
    g_ActiveCtx = X;
}

static GMU_P2_CTX* g_WakeCtx = NULL;
static ULONG g_OwnerDelayUs = 0;
static VOID OwnerWakeExecute(VOID)
{
    EPI_W5_JOB job = {};
    CHECK(EpiW5Waiting(), "published job is visible to the owner before Take");
    g_MockNow += g_OwnerDelayUs * 10ULL;
    if (EpiW5Take(&job))
    {
        CHECK(!EpiW5Waiting(), "taken job no longer waits");
        g_WakeCtx->S->W5.Pending = TRUE;
        NTSTATUS st = GmuW5Run(g_WakeCtx, &job);
        job.Status = st;
        GmuW5Record(g_WakeCtx->S, st);
        EpiW5Complete(&job);
        g_WakeCtx->S->W5.Pending = FALSE;
    }
}

// The owner thread after a W-2b wake: it finds the request, runs it and completes it.
static ULONG g_W2bWakes = 0, g_W2bTaken = 0;
static VOID OwnerWakeW2b(VOID)
{
    ++g_W2bWakes;
    EPI_W2B_JOB job = {};
    if (!EpiW2bWaiting() || !EpiW2bTake(&job)) { return; }
    ++g_W2bTaken;
    CHECK(!EpiW2bWaiting() && !EpiW2bTake(&job), "a request is taken once");
    job.Status = STATUS_SUCCESS;
    EpiW2bComplete(&job);
}

static VOID W2bPublishTests(VOID)
{
    // Publishing wakes the owner when the request is already visible. Without the wake an idle owner found it only
    // after its idle wait (100 ms), and all fences behind the paging job waited with it.
    g_OnWake = OwnerWakeW2b;
    CHECK(EpiW2bReady() == STATUS_NOT_FOUND, "no GPU attached: nothing to flush");
    EpiW2bOpen();
    CHECK(EpiW2bReady() == STATUS_SUCCESS, "open");
    EPI_W2_REQUEST request = {};
    request.Job.RootPa = 0x22334000ULL;
    request.Job.Status = STATUS_PENDING;
    CHECK(EpiW2bPublish(&request) == TRUE, "W-2b request queued");
    CHECK(g_W2bWakes == 1 && g_W2bTaken == 1, "the owner is woken and finds the request");
    CHECK(request.Done.Signaled && request.Job.Status == STATUS_SUCCESS, "the worker's wait ends");

    // One request at a time; a rejected one does not wake the owner.
    g_OnWake = NULL;
    EPI_W2_REQUEST first = {}, second = {};
    CHECK(EpiW2bPublish(&first) == TRUE, "owner busy: request stays queued");
    g_OnWake = OwnerWakeW2b;
    CHECK(EpiW2bPublish(&second) == FALSE && g_W2bWakes == 1, "mailbox in use: rejected without a wake");
    CHECK(EpiW2bWaiting(), "the first request is still there");
    CHECK(EpiW2bReady() == STATUS_DEVICE_NOT_READY, "busy");
    EpiW2bStopAccepting();
    CHECK(EpiW2bReady() == STATUS_DEVICE_NOT_READY && !first.Done.Signaled, "stopping: a flush fails, the request stays");
    EpiW2bClose();
    CHECK(first.Done.Signaled && first.Job.Status == STATUS_DEVICE_NOT_READY, "close ends the wait");
    CHECK(EpiW2bReady() == STATUS_NOT_FOUND, "detached: nothing to flush");
    CHECK(!second.Done.Signaled, "the rejected request was never touched");
    CHECK(EpiW2bPublish(&second) == FALSE && g_W2bWakes == 1, "closed: rejected without a wake");
    g_OnWake = NULL;
}

int main(void)
{
    W2bPublishTests();
    // 0. Before the first open: not executed, counted apart from Skipped.
    {
        EPI_WDDM W = {};
        EPI_DMA_SUB sub = {};
        sub.DmaVa = 0x1000ULL; sub.End = 16; sub.Kind = EPI_DMA_RENDER;
        CHECK(!EpiW5Waiting() && EpiW5Execute(&W, &sub) == STATUS_DEVICE_NOT_READY, "closed mailbox is not ready");
        CHECK(W.W5.NotOpen == 1 && W.W5.Skipped == 0 && W.W5.Jobs == 0, "submit before the first open is counted");
        EPI_RENDER_STATE state = {};
        EpiRenderDropped(&W, &state, STATUS_DEVICE_NOT_READY);
        EpiRenderDropped(&W, &state, STATUS_ACCESS_VIOLATION);
        CHECK(state.Dropped == 2 && state.LastStatus == STATUS_ACCESS_VIOLATION &&
              W.W5.LastDrop == static_cast<ULONG>(STATUS_ACCESS_VIOLATION), "context keeps the drop count and last status");
        EpiRenderDropped(&W, NULL, STATUS_IO_TIMEOUT);
        CHECK(state.Dropped == 2 && W.W5.LastDrop == static_cast<ULONG>(STATUS_IO_TIMEOUT), "drop without a context");
    }

    // 1. Happy path: worker -> mailbox -> owner PM4 emission -> boot root restore -> worker success.
    {
        GMU_TEST S; GMU_P1_TRACE G; GMU_H1_WORK H; GMU_P2_CTX X = {};
        ResetOwnerMock(&S, &G, &H, &X);
        g_WakeCtx = &X;
        g_OnWake = OwnerWakeExecute;
        EpiW5Open();

        EPI_WDDM W = {};
        W.W5.Version = 2; W.W5.Bytes = sizeof(W.W5);
        EPI_DMA_SUB sub = {};
        sub.DmaVa = 0x0000000100000F00ULL; // spans 2 pages (0xF00..0x1100)
        sub.End = 512;                     // 128 dwords
        sub.Fence = 42;
        sub.Kind = EPI_DMA_RENDER;
        sub.Paging = FALSE;
        sub.RootSeg = 0;
        sub.RootOffset = 0x22334000ULL;

        g_MapShouldFail = FALSE;
        g_Walks=g_Flushes=0;
        CHECK(EpiW5Execute(&W, &sub) == STATUS_SUCCESS, "happy path execute succeeds");
        CHECK(g_Walks==2 && g_Flushes==1 && !g_PtLive, "2-page IB resolved without CPU mapping");
        CHECK(W.W5.Jobs == 1 && W.W5.Good == 1 && W.W5.Failed == 0 && W.W5.Disabled == 0, "worker trace counts");
        CHECK(S.W5.Trace.Jobs == 1 && S.W5.Trace.Good == 1 && S.W5.Trace.Stage == 3 && S.W5.Trace.TotalDwords == 128, "owner trace counts");
        CHECK(g_CapturedPktCount == 2, "2 RB0 packets emitted (IB + boot restore)");

        // Verify exact protected-mode IB1 sequence inside Packet 1:
        // CP_SET_PROTECTED_MODE(1) = 0x70DF0001, 1
        // CP_INDIRECT_BUFFER       = 0x70BF8003, lo, hi, 128
        // CP_SET_PROTECTED_MODE(0) = 0x70DF0001, 0
        BOOLEAN foundIbSeq = FALSE;
        for (ULONG i = 0; i + 7 < g_CapturedLens[0]; ++i)
        {
            if (g_CapturedPkts[0][i] == 0x70DF0001UL && g_CapturedPkts[0][i + 1] == 1UL &&
                g_CapturedPkts[0][i + 2] == 0x70BF8003UL &&
                g_CapturedPkts[0][i + 3] == 0x00000F00UL &&
                g_CapturedPkts[0][i + 4] == 0x00000001UL &&
                g_CapturedPkts[0][i + 5] == 128UL &&
                g_CapturedPkts[0][i + 6] == 0x70DF0001UL && g_CapturedPkts[0][i + 7] == 0UL)
            {
                foundIbSeq = TRUE;
                break;
            }
        }
        CHECK(foundIbSeq, "exact CP_SET_PROTECTED_MODE(1) -> CP_INDIRECT_BUFFER -> CP_SET_PROTECTED_MODE(0) emitted");

        // Verify Packet 2 starts with CP_SMMU_TABLE_UPDATE (0x53, count=4, odd parity bit 23=1 -> 0x70D30004) back to boot root.
        CHECK(g_CapturedLens[1] >= 5 &&
              g_CapturedPkts[1][0] == 0x70D30004UL &&
              g_CapturedPkts[1][1] == static_cast<ULONG>(g_MockBootRoot) &&
              g_CapturedPkts[1][2] == static_cast<ULONG>(g_MockBootRoot >> 32),
              "packet 2 restores boot TTBR0");

        // Latency histogram: one fast job above, then one that the owner takes after 60 ms and one after 1 s.
        CHECK(W.W5.Latency[0] == 1 && W.W5.LatencyOver50Ms == 0, "fast job in the first bucket");
        g_CapturedPktCount = 0; g_OwnerDelayUs = 60000;
        CHECK(EpiW5Execute(&W, &sub) == STATUS_SUCCESS, "slow job succeeds");
        g_CapturedPktCount = 0; g_OwnerDelayUs = 1000000;
        CHECK(EpiW5Execute(&W, &sub) == STATUS_SUCCESS, "very slow job succeeds");
        g_OwnerDelayUs = 0;
        ULONG total = 0, at60 = 0;
        while (EpiW5LatencyEdgeUs[at60] <= 60000) { ++at60; }
        for (ULONG i = 0; i < EPI_W5_LATENCY_BUCKETS; ++i) { total += W.W5.Latency[i]; }
        CHECK(total == 3 && W.W5.Latency[at60] == 1 && W.W5.Latency[EPI_W5_LATENCY_BUCKETS - 1] == 1, "latency buckets");
        CHECK(W.W5.LatencyOver50Ms == 2 && W.W5.LatencyMaxUs >= 1000000, "latency maximum and slow count");
        for (ULONG i = 1; i < EPI_W5_LATENCY_BUCKETS - 1; ++i)
        {
            CHECK(EpiW5LatencyEdgeUs[i] > EpiW5LatencyEdgeUs[i - 1], "latency edges ascend");
        }
        EpiW5Close();
    }

    // 2. Worker validation & map failure cases.
    {
        GMU_TEST S; GMU_P1_TRACE G; GMU_H1_WORK H; GMU_P2_CTX X = {};
        ResetOwnerMock(&S, &G, &H, &X);
        g_OnWake = NULL;
        EpiW5Open();
        EPI_WDDM W = {};
        EPI_DMA_SUB sub = {};
        sub.Kind = EPI_DMA_RENDER;
        sub.RootOffset = 0x22334000ULL;

        // Unaligned VA -> Skipped
        sub.DmaVa = 0x1002ULL; sub.End = 16;
        CHECK(EpiW5Execute(&W, &sub) == STATUS_INVALID_PARAMETER && W.W5.Skipped == 1, "unaligned VA skipped");

        // Oversized IB -> Skipped
        sub.DmaVa = 0x1000ULL; sub.End = EPI_W5_MAX_IB_BYTES + 4;
        CHECK(EpiW5Execute(&W, &sub) == STATUS_INVALID_PARAMETER && W.W5.Skipped == 2, "oversized IB skipped");

        // Unmapped IB page -> MapFail
        sub.DmaVa = 0x2000ULL; sub.End = 64;
        g_Flushes=0; g_MapShouldFail = TRUE; g_MapFailVa = 0x2000ULL;
        CHECK(EpiW5Execute(&W, &sub) == STATUS_ACCESS_VIOLATION && W.W5.MapFail == 1 && W.W5.Disabled == 0, "unmapped IB counted as MapFail without disabling");
        CHECK(g_Flushes==1 && !g_PtLive, "failed IB walk flushed");
        CHECK(!EpiW5PrepareIb(&W,&sub,0x1FF0,32) && g_Flushes==2 && !g_PtLive, "second leaf failure flushed");
        g_MapShouldFail = FALSE;
        g_OnWake=[]() {
            EPI_W5_JOB job={};
            if (EpiW5Take(&job)) { EpiW5Close(); }
        };
        CHECK(EpiW5Execute(&W,&sub)==STATUS_CANCELLED && !g_W5Request && !g_W5Taken, "quarantine wakes taken IB");
        EpiW5Close();
    }

    // 3. Protected mode violation (CP_PROTECT_STATUS != 0) fails closed.
    {
        GMU_TEST S; GMU_P1_TRACE G; GMU_H1_WORK H; GMU_P2_CTX X = {};
        ResetOwnerMock(&S, &G, &H, &X);
        g_MockCpProtectOnWptr = 0x00000800UL;
        g_WakeCtx = &X;
        g_OnWake = OwnerWakeExecute;
        EpiW5Open();

        EPI_WDDM W = {};
        EPI_DMA_SUB sub = {};
        sub.DmaVa = 0x4000ULL; sub.End = 16; sub.Kind = EPI_DMA_RENDER; sub.RootOffset = 0x22334000ULL;

        CHECK(EpiW5Execute(&W, &sub) == STATUS_ACCESS_VIOLATION, "protected mode violation returns its status");
        CHECK(S.W5.Trace.LastStatus == STATUS_ACCESS_VIOLATION && S.W5.Trace.LastCpProtect == 0x800UL, "access violation & CpProtect recorded");
        CHECK(W.W5.Failed == 1 && W.W5.Disabled == 1, "worker disabled after protection violation");
        // Subsequent valid submit is skipped while disabled.
        g_MockCpProtectOnWptr = 0;
        CHECK(EpiW5Execute(&W, &sub) == STATUS_DEVICE_NOT_READY && W.W5.Skipped == 1, "subsequent submit skipped after disable");
        EpiW5Close();
    }

    // 4. Timeout + GmuW5Detached releases pinned job cleanly, and exercises W5 GPU IRQ arm/wait/disarm.
    {
        GMU_TEST S; GMU_P1_TRACE G; GMU_H1_WORK H; GMU_P2_CTX X = {};
        ResetOwnerMock(&S, &G, &H, &X);
        S.W3b0 = TRUE;
        S.Irq.TrialDone = 1;
        g_MockHangWptr = TRUE;
        const ULONG arms0 = g_W5IrqArms, disarms0 = g_W5IrqDisarms, waits0 = g_W5IrqWaits;
        EpiW5Open();

        EPI_W5_JOB job = {};
        job.RootPa = 0x22334000ULL; job.IbVa = 0x8000ULL; job.IbDwords = 4; job.Status = STATUS_PENDING;
        S.W5.Pending = TRUE;
        S.W5.Job = job;
        NTSTATUS st = GmuW5Run(&X, &S.W5.Job);
        CHECK(st == STATUS_IO_TIMEOUT && X.G->Cp.Reason == 16, "hung IB returns STATUS_IO_TIMEOUT");
        CHECK(g_W5IrqArms == arms0 + 1 && g_W5IrqDisarms == disarms0 + 1 && g_W5IrqWaits > waits0,
              "W5 GPU IRQ armed once, waited after spin, and disarmed on timeout");
        GmuW5Record(&S, st);
        GmuW5Detached(&S, NULL);
        CHECK(S.W5.Pending == FALSE && S.W5.Trace.State == 2 && g_DiagWrites == 1, "detached clears pending & writes diag");
    }

    if (g_Fails == 0) { printf("w5_test: ALL PASS\n"); return 0; }
    printf("w5_test: %d FAILURES\n", g_Fails);
    return 1;
}
