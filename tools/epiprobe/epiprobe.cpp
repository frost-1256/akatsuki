// epiprobe: phone-side user-mode probe for W-1c-1 (G0_GPU_SURVEY section 9.21.79). SPDX-License-Identifier: MIT
// Lists the D3DKMT and DXGI adapters, asks dxgkrnl which UMD it resolves for each, and opens the first
// non-Microsoft adapter with D3D11CreateDevice so that its UMD (epiumd.dll) is loaded and logs what the runtime asks.
// User mode only; touches no hardware.
#include <windows.h>
#include <stdio.h>
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3dkmthk.h>
#pragma warning(pop)
#include <dxgi1_6.h>
#include <d3d11.h>
#include <stdlib.h>
#include <wchar.h>

// Same layout as EPI_UMD_ADAPTER_INFO / EPI_ALLOC_DESC in epi_wddm.hxx.
struct EPI_PROBE_ADAPTER_INFO
{
    ULONG Magic;        // 'EPUM'
    ULONG Version;
    ULONG WddmVersion;
    ULONG VidMemBytes;
};

struct EPI_PROBE_ALLOC_DESC
{
    ULONG Magic;        // 'EPAC'
    ULONG Flags;        // 0x10 = EPI_ALLOC_CPUVIS
    ULONG Width, Height;
    ULONG Pitch;
    D3DDDIFORMAT Format;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    D3DDDI_RATIONAL RefreshRate;
    ULONG SizeBytes;
};
static_assert(sizeof(EPI_PROBE_ADAPTER_INFO) == 16, "EPI_UMD_ADAPTER_INFO is 16 bytes");
static_assert(sizeof(EPI_PROBE_ALLOC_DESC) == 40, "EPI_ALLOC_DESC is 40 bytes");

static const ULONG c_EpiUmdMagic = 0x4D555045u;    // 'EPUM'
static const ULONG c_EpiAllocMagic = 0x43415045u;  // 'EPAC'
static const ULONG c_EpiAllocCpuVis = 0x10u;

static NTSTATUS EpiWaitPagingFence(D3DKMT_HANDLE hDevice, D3DKMT_HANDLE hFence, UINT64 Value)
{
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
    w.hDevice = hDevice;
    w.ObjectCount = 1;
    w.ObjectHandleArray = &hFence;
    w.FenceValueArray = &Value;
    return D3DKMTWaitForSynchronizationObjectFromCpu(&w);
}

static NTSTATUS EpiMakeResidentSync(D3DKMT_HANDLE hDevice, D3DKMT_HANDLE hPagingQueue, D3DKMT_HANDLE hFence,
                                    D3DKMT_HANDLE hAlloc)
{
    D3DDDI_MAKERESIDENT mr = {};
    mr.hPagingQueue = hPagingQueue;
    mr.NumAllocations = 1;
    mr.AllocationList = &hAlloc;
    mr.Flags.MustSucceed = 1;
    NTSTATUS st = D3DKMTMakeResident(&mr);
    if (st == (NTSTATUS)0x00000103L) // STATUS_PENDING
    {
        st = EpiWaitPagingFence(hDevice, hFence, mr.PagingFenceValue);
    }
    return st;
}

static NTSTATUS EpiMapGpuVaSync(D3DKMT_HANDLE hDevice, D3DKMT_HANDLE hPagingQueue, D3DKMT_HANDLE hFence,
                                D3DKMT_HANDLE hAlloc, UINT SizeBytes, BOOL Writable, D3DGPU_VIRTUAL_ADDRESS* pVa)
{
    D3DDDI_MAPGPUVIRTUALADDRESS m = {};
    m.hPagingQueue = hPagingQueue;
    m.hAllocation = hAlloc;
    m.SizeInPages = (SizeBytes + 4095u) / 4096u;
    m.Protection.Write = Writable ? 1u : 0u;
    NTSTATUS st = D3DKMTMapGpuVirtualAddress(&m);
    if (st == (NTSTATUS)0x00000103L) // STATUS_PENDING
    {
        st = EpiWaitPagingFence(hDevice, hFence, m.PagingFenceValue);
    }
    if (st >= 0) { *pVa = m.VirtualAddress; }
    return st;
}

static ULONG EpiPm4Odd(ULONG v)
{
    v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1;
    return (~v) & 1u;
}
static void EpiPm4Put(volatile ULONG* buf, UINT* n, UINT cap, ULONG val)
{
    if (*n < cap) { buf[*n] = val; }
    ++(*n);
}
static void EpiPm4Reg(volatile ULONG* buf, UINT* n, UINT cap, ULONG reg, ULONG val)
{
    EpiPm4Put(buf, n, cap, 0x40000001u | (reg << 8) | (EpiPm4Odd(reg) << 27));
    EpiPm4Put(buf, n, cap, val);
}
static void EpiPm4Pkt7(volatile ULONG* buf, UINT* n, UINT cap, ULONG op, ULONG cnt)
{
    EpiPm4Put(buf, n, cap, 0x70000000u | (op << 16) | (EpiPm4Odd(op) << 23) | cnt | (EpiPm4Odd(cnt) << 15));
}

// Build A6xx 2D-blit linear R32_UINT FILL or COPY PM4 IB1 in user memory (for W-5a).
static UINT EpiBuildPm4Blit2D(volatile ULONG* ib, UINT cap, BOOL copy, ULONGLONG dstVa, ULONGLONG srcVa,
                              ULONG bytes, ULONG pattern)
{
    UINT n = 0;
    ULONGLONG dst = dstVa, src = srcVa, left = bytes;
    while (left != 0)
    {
        const ULONG dx = static_cast<ULONG>(dst & 63ULL) / 4u;
        const ULONG sx = copy ? (static_cast<ULONG>(src & 63ULL) / 4u) : 0u;
        ULONGLONG count = left / 4ULL;
        if (count > 0x4000ULL - dx) { count = 0x4000ULL - dx; }
        if (copy && count > 0x4000ULL - sx) { count = 0x4000ULL - sx; }
        const ULONG width = static_cast<ULONG>(count);
        EpiPm4Reg(ib, &n, cap, 0x8E07u, 0x10000000u); // RB_CCU_CNTL sysmem mode
        EpiPm4Reg(ib, &n, cap, 0x8C01u, 0u);          // RB_2D_ROP_CNTL
        const ULONG control = (7u << 24) | (15u << 20) | (0x4Bu << 8) | (copy ? 0u : 0x80u);
        EpiPm4Reg(ib, &n, cap, 0x8C00u, control);     // RB_2D_BLIT_CNTL
        EpiPm4Reg(ib, &n, cap, 0x8400u, control);     // GRAS_2D_BLIT_CNTL
        EpiPm4Reg(ib, &n, cap, 0xACC0u, 0xF000u | (0x4Bu << 3) | (2u << 1)); // SP_2D_DST_FORMAT
        if (copy)
        {
            EpiPm4Reg(ib, &n, cap, 0xB4C0u, 0x0050004Bu);
            EpiPm4Reg(ib, &n, cap, 0xB4C1u, (sx + width) | (1u << 15));
            EpiPm4Reg(ib, &n, cap, 0xB4C2u, static_cast<ULONG>(src & ~63ULL));
            EpiPm4Reg(ib, &n, cap, 0xB4C3u, static_cast<ULONG>(src >> 32));
            EpiPm4Reg(ib, &n, cap, 0xB4C4u, 0u);
            EpiPm4Reg(ib, &n, cap, 0x8401u, sx << 8);
            EpiPm4Reg(ib, &n, cap, 0x8402u, (sx + width - 1u) << 8);
            EpiPm4Reg(ib, &n, cap, 0x8403u, 0u);
            EpiPm4Reg(ib, &n, cap, 0x8404u, 0u);
        }
        else
        {
            EpiPm4Reg(ib, &n, cap, 0x8C2Cu, pattern);
            EpiPm4Reg(ib, &n, cap, 0x8C2Du, 0u);
            EpiPm4Reg(ib, &n, cap, 0x8C2Eu, 0u);
            EpiPm4Reg(ib, &n, cap, 0x8C2Fu, 0u);
        }
        EpiPm4Reg(ib, &n, cap, 0x8C17u, 0x4Bu);
        EpiPm4Reg(ib, &n, cap, 0x8C18u, static_cast<ULONG>(dst & ~63ULL));
        EpiPm4Reg(ib, &n, cap, 0x8C19u, static_cast<ULONG>(dst >> 32));
        EpiPm4Reg(ib, &n, cap, 0x8C1Au, 0u);
        EpiPm4Reg(ib, &n, cap, 0x8405u, dx);
        EpiPm4Reg(ib, &n, cap, 0x8406u, dx + width - 1u);
        EpiPm4Pkt7(ib, &n, cap, 0x26u, 0u); // CP_WAIT_FOR_IDLE
        EpiPm4Pkt7(ib, &n, cap, 0x2Cu, 1u); // CP_BLIT SCALE
        EpiPm4Put(ib, &n, cap, 3u);
        EpiPm4Pkt7(ib, &n, cap, 0x26u, 0u); // CP_WAIT_FOR_IDLE
        const ULONG chunkBytes = width * 4u;
        dst += chunkBytes;
        if (copy) { src += chunkBytes; }
        left -= chunkBytes;
    }
    return n;
}

// W-5a user-mode PM4 IB1 test: allocates cmdbuf + dst + src in process GPU VA space, emits A6xx 2D FILL
// and COPY PM4 directly from user mode, submits via D3DKMTSubmitCommand, waits on monitored fence,
// and verifies every DWORD written by Adreno 642L.
static int EpiRunPm4Test(UINT RoundsArg, UINT KibArg)
{
    const UINT rounds = (RoundsArg && RoundsArg <= 64u) ? RoundsArg : 4u;
    UINT kib = (KibArg && KibArg >= 4u && KibArg <= 4096u) ? KibArg : 256u;
    const UINT bufBytes = (kib * 1024u + 4095u) & ~4095u;
    const UINT cmdBytes = 65536u;

    D3DKMT_ADAPTERINFO info[16] = {};
    D3DKMT_ENUMADAPTERS2 e = {};
    e.NumAdapters = 16;
    e.pAdapters = info;
    NTSTATUS st = D3DKMTEnumAdapters2(&e);
    if (st < 0) { printf("pm4 FAIL EnumAdapters2 0x%08lX\n", (unsigned long)st); return 1; }

    D3DKMT_HANDLE hAdapter = 0;
    for (UINT i = 0; i < e.NumAdapters; ++i)
    {
        EPI_PROBE_ADAPTER_INFO tmp = {};
        D3DKMT_QUERYADAPTERINFO q = {};
        q.hAdapter = info[i].hAdapter;
        q.Type = KMTQAITYPE_UMDRIVERPRIVATE;
        q.pPrivateDriverData = &tmp;
        q.PrivateDriverDataSize = sizeof(tmp);
        if (D3DKMTQueryAdapterInfo(&q) >= 0 && tmp.Magic == c_EpiUmdMagic && hAdapter == 0)
        {
            hAdapter = info[i].hAdapter;
        }
        else
        {
            D3DKMT_CLOSEADAPTER c = { info[i].hAdapter };
            D3DKMTCloseAdapter(&c);
        }
    }
    if (hAdapter == 0) { printf("pm4 FAIL Epinephrine adapter not found\n"); return 2; }

    D3DKMT_CREATEDEVICE cd = {};
    cd.hAdapter = hAdapter;
    st = D3DKMTCreateDevice(&cd);
    if (st < 0) { printf("pm4 FAIL CreateDevice 0x%08lX\n", (unsigned long)st); return 3; }

    D3DKMT_CREATEPAGINGQUEUE cpq = {};
    cpq.hDevice = cd.hDevice;
    cpq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    st = D3DKMTCreatePagingQueue(&cpq);
    if (st < 0) { printf("pm4 FAIL CreatePagingQueue 0x%08lX\n", (unsigned long)st); return 4; }

    D3DKMT_CREATECONTEXTVIRTUAL ccv = {};
    ccv.hDevice = cd.hDevice;
    ccv.NodeOrdinal = 0;
    ccv.EngineAffinity = 1;
    st = D3DKMTCreateContextVirtual(&ccv);
    if (st < 0) { printf("pm4 FAIL CreateContextVirtual 0x%08lX\n", (unsigned long)st); return 5; }

    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 cso = {};
    cso.hDevice = cd.hDevice;
    cso.Info.Type = D3DDDI_MONITORED_FENCE;
    cso.Info.MonitoredFence.InitialFenceValue = 0;
    st = D3DKMTCreateSynchronizationObject2(&cso);
    if (st < 0) { printf("pm4 FAIL CreateSyncObject2 0x%08lX\n", (unsigned long)st); return 6; }

    struct Buf { D3DKMT_HANDLE hAlloc; D3DGPU_VIRTUAL_ADDRESS GpuVa; volatile ULONG* Cpu; UINT Bytes; };
    Buf bufs[3] = { { 0, 0, NULL, cmdBytes }, { 0, 0, NULL, bufBytes }, { 0, 0, NULL, bufBytes } };
    const BOOL writable[3] = { FALSE, TRUE, FALSE };
    int exitCode = 0;

    for (int i = 0; i < 3; ++i)
    {
        EPI_PROBE_ALLOC_DESC desc = {};
        desc.Magic = c_EpiAllocMagic;
        desc.Flags = c_EpiAllocCpuVis;
        desc.Width = 1024u;
        desc.Height = bufs[i].Bytes / 4096u;
        desc.Pitch = 4096u;
        desc.Format = D3DDDIFMT_A8R8G8B8;
        desc.SizeBytes = bufs[i].Bytes;

        D3DDDI_ALLOCATIONINFO2 ai = {};
        ai.pPrivateDriverData = &desc;
        ai.PrivateDriverDataSize = sizeof(desc);
        D3DKMT_CREATEALLOCATION ca = {};
        ca.hDevice = cd.hDevice;
        ca.NumAllocations = 1;
        ca.pAllocationInfo2 = &ai;
        st = D3DKMTCreateAllocation2(&ca);
        if (st < 0) { printf("pm4 FAIL CreateAlloc[%d] 0x%08lX\n", i, (unsigned long)st); exitCode = 7; break; }
        bufs[i].hAlloc = ai.hAllocation;

        st = EpiMakeResidentSync(cd.hDevice, cpq.hPagingQueue, cpq.hSyncObject, bufs[i].hAlloc);
        if (st < 0) { printf("pm4 FAIL MakeResident[%d] 0x%08lX\n", i, (unsigned long)st); exitCode = 8; break; }

        st = EpiMapGpuVaSync(cd.hDevice, cpq.hPagingQueue, cpq.hSyncObject, bufs[i].hAlloc,
                             bufs[i].Bytes, writable[i], &bufs[i].GpuVa);
        if (st < 0 || bufs[i].GpuVa == 0)
        {
            printf("pm4 FAIL MapGpuVa[%d] 0x%08lX va=0x%llX\n", i, (unsigned long)st,
                   (unsigned long long)bufs[i].GpuVa);
            exitCode = 9;
            break;
        }

        D3DKMT_LOCK2 lk = {};
        lk.hDevice = cd.hDevice;
        lk.hAllocation = bufs[i].hAlloc;
        st = D3DKMTLock2(&lk);
        if (st < 0 || lk.pData == NULL) { printf("pm4 FAIL Lock2[%d] 0x%08lX\n", i, (unsigned long)st); exitCode = 10; break; }
        bufs[i].Cpu = static_cast<volatile ULONG*>(lk.pData);
    }

    if (exitCode == 0)
    {
        printf("pm4 start: rounds=%u buf=%u KiB cmdVa=0x%llX dstVa=0x%llX srcVa=0x%llX\n",
               rounds, bufBytes / 1024u, (unsigned long long)bufs[0].GpuVa,
               (unsigned long long)bufs[1].GpuVa, (unsigned long long)bufs[2].GpuVa);
    }

    const ULONGLONG t0 = GetTickCount64();
    UINT64 fenceVal = 0;
    UINT64 fillDwords = 0, copyDwords = 0, errors = 0;
    const UINT numDwords = bufBytes / 4u;

    for (UINT r = 0; exitCode == 0 && r < rounds; ++r)
    {
        // A. User-mode PM4 2D-blit FILL
        const ULONG fillPat = 0xCAFE005Au | ((r & 0xFFu) << 8);
        for (UINT i = 0; i < numDwords; ++i) { bufs[1].Cpu[i] = 0x11111111u ^ r; }
        const UINT fillIbDw = EpiBuildPm4Blit2D(bufs[0].Cpu, cmdBytes / 4u, FALSE, bufs[1].GpuVa, 0, bufBytes, fillPat);
        MemoryBarrier();

        D3DKMT_SUBMITCOMMAND sc = {};
        sc.Commands = bufs[0].GpuVa;
        sc.CommandLength = fillIbDw * 4u;
        sc.BroadcastContextCount = 1;
        sc.BroadcastContext[0] = ccv.hContext;
        st = D3DKMTSubmitCommand(&sc);
        if (st < 0) { printf("pm4 FAIL SubmitCommand(FILL) r=%u 0x%08lX\n", r, (unsigned long)st); exitCode = 11; break; }

        ++fenceVal;
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = {};
        sig.ObjectCount = 1;
        sig.ObjectHandleArray = &cso.hSyncObject;
        sig.BroadcastContextCount = 1;
        sig.BroadcastContextArray = &ccv.hContext;
        sig.MonitoredFenceValueArray = &fenceVal;
        st = D3DKMTSignalSynchronizationObjectFromGpu2(&sig);
        if (st < 0) { printf("pm4 FAIL SignalFromGpu2(FILL) r=%u 0x%08lX\n", r, (unsigned long)st); exitCode = 12; break; }

        st = EpiWaitPagingFence(cd.hDevice, cso.hSyncObject, fenceVal);
        if (st < 0) { printf("pm4 FAIL WaitFence(FILL) r=%u 0x%08lX\n", r, (unsigned long)st); exitCode = 13; break; }
        MemoryBarrier();

        UINT roundFillErr = 0;
        for (UINT i = 0; i < numDwords; ++i)
        {
            const ULONG got = bufs[1].Cpu[i];
            if (got != fillPat)
            {
                if (roundFillErr < 4)
                {
                    printf("pm4 FILL MISMATCH r=%u idx=%u got=0x%08lX want=0x%08lX\n", r, i, got, fillPat);
                }
                ++roundFillErr;
                ++errors;
            }
        }
        fillDwords += numDwords;

        // B. User-mode PM4 2D-blit COPY
        for (UINT i = 0; i < numDwords; ++i)
        {
            bufs[2].Cpu[i] = 0x5A000000u ^ ((r & 0xFFu) << 16) ^ i;
            bufs[1].Cpu[i] = 0u;
        }
        const UINT copyIbDw = EpiBuildPm4Blit2D(bufs[0].Cpu, cmdBytes / 4u, TRUE, bufs[1].GpuVa, bufs[2].GpuVa, bufBytes, 0);
        MemoryBarrier();

        sc.CommandLength = copyIbDw * 4u;
        st = D3DKMTSubmitCommand(&sc);
        if (st < 0) { printf("pm4 FAIL SubmitCommand(COPY) r=%u 0x%08lX\n", r, (unsigned long)st); exitCode = 14; break; }

        ++fenceVal;
        st = D3DKMTSignalSynchronizationObjectFromGpu2(&sig);
        if (st < 0) { printf("pm4 FAIL SignalFromGpu2(COPY) r=%u 0x%08lX\n", r, (unsigned long)st); exitCode = 15; break; }

        st = EpiWaitPagingFence(cd.hDevice, cso.hSyncObject, fenceVal);
        if (st < 0) { printf("pm4 FAIL WaitFence(COPY) r=%u 0x%08lX\n", r, (unsigned long)st); exitCode = 16; break; }
        MemoryBarrier();

        UINT roundCopyErr = 0;
        for (UINT i = 0; i < numDwords; ++i)
        {
            const ULONG got = bufs[1].Cpu[i];
            const ULONG want = 0x5A000000u ^ ((r & 0xFFu) << 16) ^ i;
            if (got != want)
            {
                if (roundCopyErr < 4)
                {
                    printf("pm4 COPY MISMATCH r=%u idx=%u got=0x%08lX want=0x%08lX\n", r, i, got, want);
                }
                ++roundCopyErr;
                ++errors;
            }
        }
        copyDwords += numDwords;
        printf("pm4 round %u/%u: fill_ib=%u dw (err=%u) copy_ib=%u dw (err=%u) elapsed=%llu ms\n",
               r + 1u, rounds, fillIbDw, roundFillErr, copyIbDw, roundCopyErr,
               (unsigned long long)(GetTickCount64() - t0));
    }

    for (int i = 0; i < 3; ++i)
    {
        if (bufs[i].Cpu != NULL)
        {
            D3DKMT_UNLOCK2 ul = {};
            ul.hDevice = cd.hDevice;
            ul.hAllocation = bufs[i].hAlloc;
            D3DKMTUnlock2(&ul);
        }
        if (bufs[i].hAlloc != 0)
        {
            D3DKMT_EVICT ev = {};
            ev.hDevice = cd.hDevice;
            ev.NumAllocations = 1;
            ev.AllocationList = &bufs[i].hAlloc;
            D3DKMTEvict(&ev);
            D3DKMT_DESTROYALLOCATION2 da = {};
            da.hDevice = cd.hDevice;
            da.AllocationCount = 1;
            da.phAllocationList = &bufs[i].hAlloc;
            D3DKMTDestroyAllocation2(&da);
        }
    }
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT dso = { cso.hSyncObject };
    D3DKMTDestroySynchronizationObject(&dso);
    D3DKMT_DESTROYCONTEXT dc = { ccv.hContext };
    D3DKMTDestroyContext(&dc);
    D3DDDI_DESTROYPAGINGQUEUE dpq = { cpq.hPagingQueue };
    D3DKMTDestroyPagingQueue(&dpq);
    D3DKMT_DESTROYDEVICE dd = { cd.hDevice };
    D3DKMTDestroyDevice(&dd);
    D3DKMT_CLOSEADAPTER ca = { hAdapter };
    D3DKMTCloseAdapter(&ca);

    if (exitCode == 0 && errors != 0) { exitCode = 20; }
    printf("pm4 %s: rounds=%u fill_dwords=%llu copy_dwords=%llu errors=%llu elapsed=%llu ms\n",
           exitCode == 0 ? "PASS" : "FAIL", rounds, (unsigned long long)fillDwords,
           (unsigned long long)copyDwords, (unsigned long long)errors,
           (unsigned long long)(GetTickCount64() - t0));
    return exitCode;
}

static UINT EpiPageWord(UINT AllocIndex, UINT PageIndex, UINT Round, UINT Pos)
{
    UINT v = 0xA5000000u ^ ((AllocIndex & 0xFFu) << 16) ^ (PageIndex & 0xFFFFu) ^ (Pos * 0x10203041u);
    if (Round & 1u) { v = ~v; }
    return v;
}

// v144/v145 paging stress mode: overcommits VidMem with CPU-visible allocations so VidMm issues
// VIRTUAL_FILL and VIRTUAL_TRANSFER (evict/restore COPY), then verifies page contents in user mode.
static int EpiRunPagingStress(UINT CountArg, UINT KibArg, UINT RoundsArg, BOOL NoLock, UINT DelayMs)
{
    D3DKMT_ADAPTERINFO info[16] = {};
    D3DKMT_ENUMADAPTERS2 e = {};
    e.NumAdapters = 16;
    e.pAdapters = info;
    NTSTATUS st = D3DKMTEnumAdapters2(&e);
    if (st < 0)
    {
        printf("stress FAIL D3DKMTEnumAdapters2 0x%08lX\n", (unsigned long)st);
        return 1;
    }

    D3DKMT_HANDLE hAdapter = 0;
    EPI_PROBE_ADAPTER_INFO adInfo = {};
    for (UINT i = 0; i < e.NumAdapters; ++i)
    {
        EPI_PROBE_ADAPTER_INFO tmp = {};
        D3DKMT_QUERYADAPTERINFO q = {};
        q.hAdapter = info[i].hAdapter;
        q.Type = KMTQAITYPE_UMDRIVERPRIVATE;
        q.pPrivateDriverData = &tmp;
        q.PrivateDriverDataSize = sizeof(tmp);
        if (D3DKMTQueryAdapterInfo(&q) >= 0 && tmp.Magic == c_EpiUmdMagic && hAdapter == 0)
        {
            hAdapter = info[i].hAdapter;
            adInfo = tmp;
        }
        else
        {
            D3DKMT_CLOSEADAPTER c = { info[i].hAdapter };
            D3DKMTCloseAdapter(&c);
        }
    }
    if (hAdapter == 0)
    {
        printf("stress FAIL Epinephrine WDDM adapter not found (is WddmMode active?)\n");
        return 2;
    }

    const UINT vidMem = adInfo.VidMemBytes ? adInfo.VidMemBytes : (128u * 1024u * 1024u);
    UINT allocKib = KibArg ? KibArg : 4096u;
    if (allocKib < 4u) { allocKib = 4u; }
    if (allocKib > 16384u) { allocKib = 16384u; }
    const UINT allocBytes = (allocKib * 1024u + 4095u) & ~4095u;
    if (allocBytes > vidMem / 4u)
    {
        printf("stress FAIL alloc %u bytes too large for VidMem %u\n", allocBytes, vidMem);
        D3DKMT_CLOSEADAPTER ca = { hAdapter };
        D3DKMTCloseAdapter(&ca);
        return 3;
    }
    UINT count = CountArg ? CountArg : (UINT)((((UINT64)vidMem * 3u) / 2u) / allocBytes);
    if (!CountArg && count < 24u) { count = 24u; }
    if (count < 2u) { count = 2u; }
    if (count > 256u) { count = 256u; }
    UINT rounds = RoundsArg ? RoundsArg : 2u;
    if (rounds > 64u) { rounds = 64u; }
    if (DelayMs > 5000u) { DelayMs = 5000u; }

    printf("stress start: vidmem=%u MiB alloc=%u KiB x %u (total %u MiB) rounds=%u nolock=%d delay=%u ms\n",
           vidMem / (1024u * 1024u), allocBytes / 1024u, count,
           (UINT)(((UINT64)allocBytes * count) / (1024u * 1024u)), rounds, NoLock ? 1 : 0, DelayMs);

    D3DKMT_CREATEDEVICE cd = {};
    cd.hAdapter = hAdapter;
    st = D3DKMTCreateDevice(&cd);
    if (st < 0)
    {
        printf("stress FAIL CreateDevice 0x%08lX\n", (unsigned long)st);
        D3DKMT_CLOSEADAPTER ca = { hAdapter };
        D3DKMTCloseAdapter(&ca);
        return 4;
    }

    D3DKMT_CREATEPAGINGQUEUE cpq = {};
    cpq.hDevice = cd.hDevice;
    cpq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    st = D3DKMTCreatePagingQueue(&cpq);
    if (st < 0)
    {
        printf("stress FAIL CreatePagingQueue 0x%08lX\n", (unsigned long)st);
        D3DKMT_DESTROYDEVICE dd = { cd.hDevice };
        D3DKMTDestroyDevice(&dd);
        D3DKMT_CLOSEADAPTER ca = { hAdapter };
        D3DKMTCloseAdapter(&ca);
        return 5;
    }

    D3DKMT_HANDLE* allocs = static_cast<D3DKMT_HANDLE*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                                  sizeof(D3DKMT_HANDLE) * count));
    if (allocs == NULL)
    {
        printf("stress FAIL oom\n");
        D3DDDI_DESTROYPAGINGQUEUE dpq = { cpq.hPagingQueue };
        D3DKMTDestroyPagingQueue(&dpq);
        D3DKMT_DESTROYDEVICE dd = { cd.hDevice };
        D3DKMTDestroyDevice(&dd);
        D3DKMT_CLOSEADAPTER ca = { hAdapter };
        D3DKMTCloseAdapter(&ca);
        return 6;
    }

    const ULONGLONG t0 = GetTickCount64();
    UINT created = 0, residentOk = 0, evictOk = 0;
    UINT64 verifiedPages = 0, verifyErrors = 0;
    int exitCode = 0;

    for (UINT i = 0; i < count; ++i)
    {
        EPI_PROBE_ALLOC_DESC desc = {};
        desc.Magic = c_EpiAllocMagic;
        desc.Flags = c_EpiAllocCpuVis;
        desc.Width = 1024u;
        desc.Height = allocBytes / (1024u * 4u);
        if (desc.Height == 0) { desc.Height = 1u; desc.Width = allocBytes / 4u; }
        desc.Pitch = desc.Width * 4u;
        desc.Format = D3DDDIFMT_A8R8G8B8;
        desc.SizeBytes = allocBytes;

        D3DDDI_ALLOCATIONINFO2 ai = {};
        ai.pPrivateDriverData = &desc;
        ai.PrivateDriverDataSize = sizeof(desc);
        D3DKMT_CREATEALLOCATION ca = {};
        ca.hDevice = cd.hDevice;
        ca.NumAllocations = 1;
        ca.pAllocationInfo2 = &ai;
        st = D3DKMTCreateAllocation2(&ca);
        if (st < 0)
        {
            printf("stress FAIL CreateAllocation2[%u] 0x%08lX\n", i, (unsigned long)st);
            exitCode = 7;
            break;
        }
        allocs[i] = ai.hAllocation;
        ++created;
    }

    const UINT pagesPerAlloc = allocBytes / 4096u;
    for (UINT r = 0; exitCode == 0 && r < rounds; ++r)
    {
        for (UINT i = 0; i < created; ++i)
        {
            st = EpiMakeResidentSync(cd.hDevice, cpq.hPagingQueue, cpq.hSyncObject, allocs[i]);
            if (st < 0)
            {
                printf("stress FAIL MakeResident r=%u i=%u 0x%08lX\n", r, i, (unsigned long)st);
                exitCode = 8;
                break;
            }
            ++residentOk;

            if (!NoLock)
            {
                D3DKMT_LOCK2 lk = {};
                lk.hDevice = cd.hDevice;
                lk.hAllocation = allocs[i];
                st = D3DKMTLock2(&lk);
                if (st < 0 || lk.pData == NULL)
                {
                    printf("stress FAIL Lock2 r=%u i=%u 0x%08lX\n", r, i, (unsigned long)st);
                    if (st >= 0) { D3DKMT_UNLOCK2 ul = {}; ul.hDevice = cd.hDevice; ul.hAllocation = allocs[i]; D3DKMTUnlock2(&ul); }
                    exitCode = 9;
                    break;
                }

                volatile UINT* base = static_cast<volatile UINT*>(lk.pData);
                if (r > 0)
                {
                    for (UINT p = 0; p < pagesPerAlloc; ++p)
                    {
                        volatile UINT* pg = base + (SIZE_T)p * 1024u;
                        const UINT e0 = EpiPageWord(i, p, r - 1u, 0);
                        const UINT em = EpiPageWord(i, p, r - 1u, 1);
                        const UINT el = EpiPageWord(i, p, r - 1u, 2);
                        const UINT g0 = pg[0], gm = pg[512], gl = pg[1023];
                        if (g0 != e0 || gm != em || gl != el)
                        {
                            if (verifyErrors < 8)
                            {
                                printf("stress MISMATCH r=%u i=%u page=%u got(%08X,%08X,%08X) want(%08X,%08X,%08X)\n",
                                       r, i, p, g0, gm, gl, e0, em, el);
                            }
                            ++verifyErrors;
                        }
                        ++verifiedPages;
                    }
                }
                for (UINT p = 0; p < pagesPerAlloc; ++p)
                {
                    volatile UINT* pg = base + (SIZE_T)p * 1024u;
                    pg[0] = EpiPageWord(i, p, r, 0);
                    pg[512] = EpiPageWord(i, p, r, 1);
                    pg[1023] = EpiPageWord(i, p, r, 2);
                }

                D3DKMT_UNLOCK2 ul = {};
                ul.hDevice = cd.hDevice;
                ul.hAllocation = allocs[i];
                st = D3DKMTUnlock2(&ul);
                if (st < 0)
                {
                    printf("stress FAIL Unlock2 r=%u i=%u 0x%08lX\n", r, i, (unsigned long)st);
                    exitCode = 10;
                    break;
                }
            }

            D3DKMT_EVICT ev = {};
            ev.hDevice = cd.hDevice;
            ev.NumAllocations = 1;
            ev.AllocationList = &allocs[i];
            st = D3DKMTEvict(&ev);
            if (st < 0)
            {
                printf("stress FAIL Evict r=%u i=%u 0x%08lX\n", r, i, (unsigned long)st);
                exitCode = 11;
                break;
            }
            ++evictOk;
            if (DelayMs != 0) { Sleep(DelayMs); }
        }
        printf("stress round %u/%u done: resident=%u evict=%u verified_pages=%llu errors=%llu elapsed=%llu ms\n",
               r + 1u, rounds, residentOk, evictOk, (unsigned long long)verifiedPages,
               (unsigned long long)verifyErrors, (unsigned long long)(GetTickCount64() - t0));
    }

    // Final verification pass on the first 8 allocations after the last round's evictions.
    if (exitCode == 0 && !NoLock)
    {
        const UINT checkCount = created < 8u ? created : 8u;
        for (UINT i = 0; i < checkCount; ++i)
        {
            st = EpiMakeResidentSync(cd.hDevice, cpq.hPagingQueue, cpq.hSyncObject, allocs[i]);
            if (st < 0) { printf("stress FAIL final MakeResident[%u] 0x%08lX\n", i, (unsigned long)st); exitCode = 12; break; }
            ++residentOk;
            D3DKMT_LOCK2 lk = {};
            lk.hDevice = cd.hDevice;
            lk.hAllocation = allocs[i];
            st = D3DKMTLock2(&lk);
            if (st < 0 || lk.pData == NULL)
            {
                printf("stress FAIL final Lock2[%u] 0x%08lX\n", i, (unsigned long)st);
                if (st >= 0) { D3DKMT_UNLOCK2 ul = {}; ul.hDevice = cd.hDevice; ul.hAllocation = allocs[i]; D3DKMTUnlock2(&ul); }
                exitCode = 13;
                break;
            }
            volatile UINT* base = static_cast<volatile UINT*>(lk.pData);
            for (UINT p = 0; p < pagesPerAlloc; ++p)
            {
                volatile UINT* pg = base + (SIZE_T)p * 1024u;
                const UINT e0 = EpiPageWord(i, p, rounds - 1u, 0);
                const UINT em = EpiPageWord(i, p, rounds - 1u, 1);
                const UINT el = EpiPageWord(i, p, rounds - 1u, 2);
                const UINT g0 = pg[0], gm = pg[512], gl = pg[1023];
                if (g0 != e0 || gm != em || gl != el)
                {
                    if (verifyErrors < 8)
                    {
                        printf("stress FINAL MISMATCH i=%u page=%u got(%08X,%08X,%08X) want(%08X,%08X,%08X)\n",
                               i, p, g0, gm, gl, e0, em, el);
                    }
                    ++verifyErrors;
                }
                ++verifiedPages;
            }
            D3DKMT_UNLOCK2 ul = {};
            ul.hDevice = cd.hDevice;
            ul.hAllocation = allocs[i];
            st = D3DKMTUnlock2(&ul);
            if (st < 0) { printf("stress FAIL final Unlock2[%u] 0x%08lX\n", i, (unsigned long)st); exitCode = 14; break; }
            D3DKMT_EVICT ev = {};
            ev.hDevice = cd.hDevice;
            ev.NumAllocations = 1;
            ev.AllocationList = &allocs[i];
            st = D3DKMTEvict(&ev);
            if (st < 0) { printf("stress FAIL final Evict[%u] 0x%08lX\n", i, (unsigned long)st); exitCode = 15; break; }
            ++evictOk;
        }
    }

    for (UINT i = 0; i < created; ++i)
    {
        if (allocs[i] != 0)
        {
            D3DKMT_DESTROYALLOCATION2 da = {};
            da.hDevice = cd.hDevice;
            da.AllocationCount = 1;
            da.phAllocationList = &allocs[i];
            D3DKMTDestroyAllocation2(&da);
        }
    }
    HeapFree(GetProcessHeap(), 0, allocs);
    D3DDDI_DESTROYPAGINGQUEUE dpq = { cpq.hPagingQueue };
    D3DKMTDestroyPagingQueue(&dpq);
    D3DKMT_DESTROYDEVICE dd = { cd.hDevice };
    D3DKMTDestroyDevice(&dd);
    D3DKMT_CLOSEADAPTER ca = { hAdapter };
    D3DKMTCloseAdapter(&ca);

    if (verifyErrors != 0 && exitCode == 0) { exitCode = 20; }
    printf("stress %s: created=%u resident=%u evict=%u verified_pages=%llu errors=%llu elapsed=%llu ms\n",
           exitCode == 0 ? "PASS" : "FAIL", created, residentOk, evictOk,
           (unsigned long long)verifiedPages, (unsigned long long)verifyErrors,
           (unsigned long long)(GetTickCount64() - t0));
    return exitCode;
}

// Section 9.21.91: the CPU-emulated WDDM 2.0 UMD path. Clear / UpdateSubresource / Copy / Map on a default texture
// (system memory in the UMD), a shared texture (KMD allocation, Lock2) and a dynamic buffer; every check reads the
// result back through a staging resource. Prints "D3D11 res <name> ok|FAIL ...".
static void EpiProbeCheck(ID3D11Device* dev, ID3D11DeviceContext* ctx, const char* name, ID3D11Resource* src,
                          UINT w, UINT h, UINT expect0, UINT expectLast)
{
    ID3D11Texture2D* st = NULL;
    D3D11_TEXTURE2D_DESC sd = { w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, { 1, 0 }, D3D11_USAGE_STAGING, 0,
                                D3D11_CPU_ACCESS_READ, 0 };
    HRESULT hr = dev->CreateTexture2D(&sd, NULL, &st);
    if (FAILED(hr)) { printf("D3D11 res %s FAIL staging 0x%08lX\n", name, (unsigned long)hr); return; }
    ctx->CopyResource(st, src);
    D3D11_MAPPED_SUBRESOURCE m = {};
    hr = ctx->Map(st, 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) { printf("D3D11 res %s FAIL map 0x%08lX\n", name, (unsigned long)hr); st->Release(); return; }
    const UINT p0 = static_cast<const UINT*>(m.pData)[0];
    const UINT pl = reinterpret_cast<const UINT*>(static_cast<const BYTE*>(m.pData) + (SIZE_T)(h - 1) * m.RowPitch)[w - 1];
    ctx->Unmap(st, 0);
    st->Release();
    printf("D3D11 res %s %s first 0x%08X last 0x%08X (want 0x%08X 0x%08X) pitch %u\n", name,
           (p0 == expect0 && pl == expectLast) ? "ok" : "FAIL", p0, pl, expect0, expectLast, m.RowPitch);
}

static void EpiProbeResources(ID3D11Device* dev)
{
    ID3D11DeviceContext* ctx = NULL;
    dev->GetImmediateContext(&ctx);
    const UINT w = 64, h = 32;
    const FLOAT red[4] = { 1.f, 0.f, 0.f, 1.f };
    for (int shared = 0; shared < 2; ++shared)
    {
        const char* name = shared ? "clear-shared" : "clear-default";
        D3D11_TEXTURE2D_DESC td = { w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
                                    D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0,
                                    shared ? (UINT)D3D11_RESOURCE_MISC_SHARED : 0u };
        ID3D11Texture2D* t = NULL;
        HRESULT hr = dev->CreateTexture2D(&td, NULL, &t);
        if (FAILED(hr)) { printf("D3D11 res %s FAIL create 0x%08lX\n", name, (unsigned long)hr); continue; }
        ID3D11RenderTargetView* rtv = NULL;
        hr = dev->CreateRenderTargetView(t, NULL, &rtv);
        if (FAILED(hr)) { printf("D3D11 res %s FAIL rtv 0x%08lX\n", name, (unsigned long)hr); t->Release(); continue; }
        ctx->ClearRenderTargetView(rtv, red);
        EpiProbeCheck(dev, ctx, name, t, w, h, 0xFFFF0000u, 0xFFFF0000u);
        // UpdateSubresource of the last texel only, then the copy again.
        const UINT green = 0xFF00FF00u;
        const D3D11_BOX box = { w - 1, h - 1, 0, w, h, 1 };
        ctx->UpdateSubresource(t, 0, &box, &green, 4, 4);
        EpiProbeCheck(dev, ctx, shared ? "update-shared" : "update-default", t, w, h, 0xFFFF0000u, green);
        rtv->Release();
        t->Release();
    }
    // Dynamic buffer: Map WRITE_DISCARD, then CopyResource into a staging buffer.
    D3D11_BUFFER_DESC bd = { 256, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
    ID3D11Buffer* b = NULL;
    ID3D11Buffer* sb = NULL;
    HRESULT hr = dev->CreateBuffer(&bd, NULL, &b);
    D3D11_BUFFER_DESC sbd = { 256, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
    if (SUCCEEDED(hr)) { hr = dev->CreateBuffer(&sbd, NULL, &sb); }
    if (SUCCEEDED(hr))
    {
        D3D11_MAPPED_SUBRESOURCE m = {};
        hr = ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        if (SUCCEEDED(hr))
        {
            for (UINT i = 0; i < 64; ++i) { static_cast<UINT*>(m.pData)[i] = 0x1000u + i; }
            ctx->Unmap(b, 0);
            ctx->CopyResource(sb, b);
            hr = ctx->Map(sb, 0, D3D11_MAP_READ, 0, &m);
        }
        if (SUCCEEDED(hr))
        {
            const UINT v0 = static_cast<const UINT*>(m.pData)[0], v63 = static_cast<const UINT*>(m.pData)[63];
            ctx->Unmap(sb, 0);
            printf("D3D11 res buffer %s 0x%X 0x%X\n", (v0 == 0x1000u && v63 == 0x103Fu) ? "ok" : "FAIL", v0, v63);
        }
    }
    if (FAILED(hr)) { printf("D3D11 res buffer FAIL 0x%08lX\n", (unsigned long)hr); }
    if (sb != NULL) { sb->Release(); }
    if (b != NULL) { b->Release(); }
    ctx->Flush();
    ctx->Release();
}

static void KmtList(void)
{
    D3DKMT_ADAPTERINFO info[16] = {};
    D3DKMT_ENUMADAPTERS2 e = {};
    e.NumAdapters = 16;
    e.pAdapters = info;
    NTSTATUS s = D3DKMTEnumAdapters2(&e);
    printf("D3DKMTEnumAdapters2 0x%08lX count %u\n", (unsigned long)s, e.NumAdapters);
    if (s < 0) { return; }
    for (UINT i = 0; i < e.NumAdapters; ++i)
    {
        printf(" kmt[%u] luid %08lX:%08lX sources %u\n", i, (unsigned long)info[i].AdapterLuid.HighPart,
               info[i].AdapterLuid.LowPart, info[i].NumOfSources);
        const KMTUMDVERSION vers[] = { KMTUMDVERSION_DX9, KMTUMDVERSION_DX10, KMTUMDVERSION_DX11, KMTUMDVERSION_DX12 };
        for (KMTUMDVERSION v : vers)
        {
            D3DKMT_UMDFILENAMEINFO u = {};
            u.Version = v;
            D3DKMT_QUERYADAPTERINFO q = {};
            q.hAdapter = info[i].hAdapter;
            q.Type = KMTQAITYPE_UMDRIVERNAME;
            q.pPrivateDriverData = &u;
            q.PrivateDriverDataSize = sizeof(u);
            NTSTATUS qs = D3DKMTQueryAdapterInfo(&q);
            printf("   umd dx%d 0x%08lX %ls\n", v == KMTUMDVERSION_DX9 ? 9 : 10 + (int)v - 1, (unsigned long)qs,
                   qs >= 0 ? u.UmdFileName : L"-");
        }
        // Section 9.21.87: what the runtimes can read about the adapter before they create a device.
        static const struct { KMTQUERYADAPTERINFOTYPE t; const char* n; } qs[] = {
            { KMTQAITYPE_ADAPTERTYPE, "ADAPTERTYPE" }, { KMTQAITYPE_WDDM_2_0_CAPS, "WDDM_2_0_CAPS" },
            { KMTQAITYPE_QUERY_GPUMMU_CAPS, "GPUMMUCAPS" }, { KMTQAITYPE_DRIVERVERSION, "DRIVERVERSION" },
            { KMTQAITYPE_DRIVERCAPS_EXT, "DRIVERCAPS_EXT" }, { KMTQAITYPE_PHYSICALADAPTERCOUNT, "PHYSADAPTERCOUNT" },
            { KMTQAITYPE_GETSEGMENTSIZE, "SEGMENTSIZE" }, { KMTQAITYPE_WDDM_1_2_CAPS, "WDDM_1_2_CAPS" },
            { KMTQAITYPE_WDDM_1_3_CAPS, "WDDM_1_3_CAPS" }, { KMTQAITYPE_WDDM_2_7_CAPS, "WDDM_2_7_CAPS" },
            { KMTQAITYPE_ADAPTERTYPE_RENDER, "ADAPTERTYPE_RENDER" },
        };
        for (const auto& e2 : qs)
        {
            ULONG buf[64] = {};
            D3DKMT_QUERYADAPTERINFO q = {};
            q.hAdapter = info[i].hAdapter;
            q.Type = e2.t;
            q.pPrivateDriverData = buf;
            q.PrivateDriverDataSize = sizeof(buf);
            NTSTATUS st = D3DKMTQueryAdapterInfo(&q);
            if (st == (NTSTATUS)0xC000000DL)
            {
                // Exact-size queries: retry with the first sizes that can fit the known structures.
                for (UINT sz = 4; sz <= 64 && st == (NTSTATUS)0xC000000DL; sz += 4)
                {
                    RtlZeroMemory(buf, sizeof(buf));
                    q.PrivateDriverDataSize = sz;
                    st = D3DKMTQueryAdapterInfo(&q);
                }
            }
            printf("   qai %-18s 0x%08lX size %u : %08lX %08lX %08lX %08lX %08lX %08lX\n", e2.n, (unsigned long)st,
                   q.PrivateDriverDataSize, buf[0], buf[1], buf[2], buf[3], buf[4], buf[5]);
        }
        D3DKMT_CLOSEADAPTER c = { info[i].hAdapter };
        D3DKMTCloseAdapter(&c);
    }
}

static UINT EpiPackBgra(const FLOAT c[4])
{
    auto u8 = [](FLOAT f) -> UINT {
        f = f < 0.f ? 0.f : (f > 1.f ? 1.f : f);
        return static_cast<UINT>(f * 255.f + 0.5f);
    };
    return u8(c[2]) | (u8(c[1]) << 8) | (u8(c[0]) << 16) | (u8(c[3]) << 24);
}

// W-5b end-to-end Direct3D 11 GPU test: ClearRenderTargetView + CopySubresourceRegion + CopyResource + Map readback.
static int EpiRunD3d11GpuTest(UINT RoundsArg)
{
    const UINT rounds = (RoundsArg && RoundsArg <= 64u) ? RoundsArg : 8u;
    IDXGIFactory1* fac = NULL;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&fac));
    if (FAILED(hr) || fac == NULL) { printf("d3d11-gpu FAIL CreateDXGIFactory1 0x%08lX\n", (unsigned long)hr); return 1; }

    IDXGIAdapter1* target = NULL;
    IDXGIAdapter1* ad = NULL;
    for (UINT i = 0; fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 d = {};
        ad->GetDesc1(&d);
        if (target == NULL && d.VendorId != 0x1414)
        {
            printf("d3d11-gpu adapter: %ls ven=%04X dev=%04X vid=%zu MiB\n", d.Description, d.VendorId, d.DeviceId,
                   d.DedicatedVideoMemory / (1024u * 1024u));
            target = ad;
            target->AddRef();
        }
        ad->Release();
    }
    fac->Release();
    if (target == NULL) { printf("d3d11-gpu FAIL Epinephrine DXGI adapter not found\n"); return 2; }

    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                     D3D_FEATURE_LEVEL_10_0 };
    ID3D11Device* dev = NULL;
    ID3D11DeviceContext* ctx = NULL;
    D3D_FEATURE_LEVEL got = (D3D_FEATURE_LEVEL)0;
    hr = D3D11CreateDevice(target, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, fl, ARRAYSIZE(fl), D3D11_SDK_VERSION,
                           &dev, &got, &ctx);
    target->Release();
    if (FAILED(hr) || dev == NULL || ctx == NULL)
    {
        printf("d3d11-gpu FAIL D3D11CreateDevice 0x%08lX\n", (unsigned long)hr);
        return 3;
    }
    printf("d3d11-gpu device created: feature_level=0x%X rounds=%u\n", (unsigned)got, rounds);

    const UINT W = 256u, H = 256u;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W;
    td.Height = H;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    ID3D11Texture2D* rtA = NULL;
    ID3D11Texture2D* rtB = NULL;
    ID3D11Texture2D* stg = NULL;
    ID3D11RenderTargetView* rtvA = NULL;
    ID3D11RenderTargetView* rtvB = NULL;
    int exitCode = 0;

    if (FAILED(hr = dev->CreateTexture2D(&td, NULL, &rtA))) { printf("d3d11-gpu FAIL CreateTex rtA 0x%08lX\n", (unsigned long)hr); exitCode = 4; }
    if (exitCode == 0 && FAILED(hr = dev->CreateTexture2D(&td, NULL, &rtB))) { printf("d3d11-gpu FAIL CreateTex rtB 0x%08lX\n", (unsigned long)hr); exitCode = 5; }
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (exitCode == 0 && FAILED(hr = dev->CreateTexture2D(&td, NULL, &stg))) { printf("d3d11-gpu FAIL CreateTex stg 0x%08lX\n", (unsigned long)hr); exitCode = 6; }
    if (exitCode == 0 && FAILED(hr = dev->CreateRenderTargetView(rtA, NULL, &rtvA))) { printf("d3d11-gpu FAIL CreateRTV A 0x%08lX\n", (unsigned long)hr); exitCode = 7; }
    if (exitCode == 0 && FAILED(hr = dev->CreateRenderTargetView(rtB, NULL, &rtvB))) { printf("d3d11-gpu FAIL CreateRTV B 0x%08lX\n", (unsigned long)hr); exitCode = 8; }

    const ULONGLONG t0 = GetTickCount64();
    UINT64 totalPixels = 0, errors = 0;
    const UINT rx0 = 32u, ry0 = 48u, rw = 128u, rh = 96u;
    const D3D11_BOX srcBox = { 16u, 24u, 0u, 16u + rw, 24u + rh, 1u };

    for (UINT r = 0; exitCode == 0 && r < rounds; ++r)
    {
        const FLOAT colA[4] = { ((r * 37u + 40u) & 0xFFu) / 255.f, ((r * 73u + 90u) & 0xFFu) / 255.f,
                                ((r * 113u + 150u) & 0xFFu) / 255.f, 1.0f };
        const FLOAT colB[4] = { ((r * 29u + 180u) & 0xFFu) / 255.f, ((r * 53u + 20u) & 0xFFu) / 255.f,
                                ((r * 89u + 60u) & 0xFFu) / 255.f, 1.0f };
        const UINT wantA = EpiPackBgra(colA);
        const UINT wantB = EpiPackBgra(colB);

        ctx->ClearRenderTargetView(rtvA, colA);
        ctx->ClearRenderTargetView(rtvB, colB);
        ctx->CopySubresourceRegion(rtB, 0, rx0, ry0, 0, rtA, 0, &srcBox);
        ctx->CopyResource(stg, rtB);
        ctx->Flush();

        D3D11_MAPPED_SUBRESOURCE m = {};
        hr = ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m);
        if (FAILED(hr) || m.pData == NULL)
        {
            printf("d3d11-gpu FAIL Map r=%u 0x%08lX\n", r, (unsigned long)hr);
            exitCode = 9;
            break;
        }
        UINT roundErr = 0;
        const BYTE* base = static_cast<const BYTE*>(m.pData);
        for (UINT y = 0; y < H; ++y)
        {
            const UINT* row = reinterpret_cast<const UINT*>(base + (SIZE_T)y * m.RowPitch);
            for (UINT x = 0; x < W; ++x)
            {
                const BOOL inside = (x >= rx0 && x < rx0 + rw && y >= ry0 && y < ry0 + rh) ? TRUE : FALSE;
                const UINT want = inside ? wantA : wantB;
                const UINT gotPx = row[x];
                if (gotPx != want)
                {
                    if (roundErr < 4)
                    {
                        printf("d3d11-gpu MISMATCH r=%u (%u,%u) inside=%d got=0x%08X want=0x%08X\n",
                               r, x, y, inside ? 1 : 0, gotPx, want);
                    }
                    ++roundErr;
                    ++errors;
                }
                ++totalPixels;
            }
        }
        ctx->Unmap(stg, 0);
        printf("d3d11-gpu round %u/%u: wantA=0x%08X wantB=0x%08X err=%u elapsed=%llu ms\n",
               r + 1u, rounds, wantA, wantB, roundErr, (unsigned long long)(GetTickCount64() - t0));
    }

    if (rtvB) { rtvB->Release(); }
    if (rtvA) { rtvA->Release(); }
    if (stg)  { stg->Release(); }
    if (rtB)  { rtB->Release(); }
    if (rtA)  { rtA->Release(); }
    ctx->Release();
    dev->Release();

    if (exitCode == 0 && errors != 0) { exitCode = 20; }
    printf("d3d11-gpu %s: rounds=%u pixels=%llu errors=%llu elapsed=%llu ms\n",
           exitCode == 0 ? "PASS" : "FAIL", rounds, (unsigned long long)totalPixels,
           (unsigned long long)errors, (unsigned long long)(GetTickCount64() - t0));
    return exitCode;
}

// W-6a: Real HLSL-compiled DXBC shaders (fxc.exe /T vs_4_0 and /T ps_4_0):
//   VS: float4 pos : POSITION, float4 col : COLOR0 -> float4 pos : SV_POSITION, float4 col : COLOR0
//   PS: float4 col : COLOR0 -> float4 : SV_TARGET
static const BYTE g_TriVsDxbc[] = {
     68,  88,  66,  67,  28, 192, 160,  77,  47, 175, 202,  71,  59, 101,  88, 110,
    127, 105,   6,  31,   1,   0,   0,   0,  16,   2,   0,   0,   5,   0,   0,   0,
     52,   0,   0,   0, 128,   0,   0,   0, 208,   0,   0,   0,  36,   1,   0,   0,
    148,   1,   0,   0,  82,  68,  69,  70,  68,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,  28,   0,   0,   0,   0,   4, 254, 255,
      0,   1,   0,   0,  28,   0,   0,   0,  77, 105,  99, 114, 111, 115, 111, 102,
    116,  32,  40,  82,  41,  32,  72,  76,  83,  76,  32,  83, 104,  97, 100, 101,
    114,  32,  67, 111, 109, 112, 105, 108, 101, 114,  32,  49,  48,  46,  49,   0,
     73,  83,  71,  78,  72,   0,   0,   0,   2,   0,   0,   0,   8,   0,   0,   0,
     56,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   3,   0,   0,   0,
      0,   0,   0,   0,  15,  15,   0,   0,  65,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   3,   0,   0,   0,   1,   0,   0,   0,  15,  15,   0,   0,
     80,  79,  83,  73,  84,  73,  79,  78,   0,  67,  79,  76,  79,  82,   0, 171,
     79,  83,  71,  78,  76,   0,   0,   0,   2,   0,   0,   0,   8,   0,   0,   0,
     56,   0,   0,   0,   0,   0,   0,   0,   1,   0,   0,   0,   3,   0,   0,   0,
      0,   0,   0,   0,  15,   0,   0,   0,  68,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   3,   0,   0,   0,   1,   0,   0,   0,  15,   0,   0,   0,
     83,  86,  95,  80,  79,  83,  73,  84,  73,  79,  78,   0,  67,  79,  76,  79,
     82,   0, 171, 171,  83,  72,  68,  82, 104,   0,   0,   0,  64,   0,   1,   0,
     26,   0,   0,   0,  95,   0,   0,   3, 242,  16,  16,   0,   0,   0,   0,   0,
     95,   0,   0,   3, 242,  16,  16,   0,   1,   0,   0,   0, 103,   0,   0,   4,
    242,  32,  16,   0,   0,   0,   0,   0,   1,   0,   0,   0, 101,   0,   0,   3,
    242,  32,  16,   0,   1,   0,   0,   0,  54,   0,   0,   5, 242,  32,  16,   0,
      0,   0,   0,   0,  70,  30,  16,   0,   0,   0,   0,   0,  54,   0,   0,   5,
    242,  32,  16,   0,   1,   0,   0,   0,  70,  30,  16,   0,   1,   0,   0,   0,
     62,   0,   0,   1,  83,  84,  65,  84, 116,   0,   0,   0,   3,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   4,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   1,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   2,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0
};

static const BYTE g_TriPsDxbc[] = {
     68,  88,  66,  67,   5, 145, 138,  89, 190, 121, 149,  24,  25,  10,  55, 219,
     55, 198,  37, 159,   1,   0,   0,   0, 196,   1,   0,   0,   5,   0,   0,   0,
     52,   0,   0,   0, 128,   0,   0,   0, 212,   0,   0,   0,   8,   1,   0,   0,
     72,   1,   0,   0,  82,  68,  69,  70,  68,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,  28,   0,   0,   0,   0,   4, 255, 255,
      0,   1,   0,   0,  28,   0,   0,   0,  77, 105,  99, 114, 111, 115, 111, 102,
    116,  32,  40,  82,  41,  32,  72,  76,  83,  76,  32,  83, 104,  97, 100, 101,
    114,  32,  67, 111, 109, 112, 105, 108, 101, 114,  32,  49,  48,  46,  49,   0,
     73,  83,  71,  78,  76,   0,   0,   0,   2,   0,   0,   0,   8,   0,   0,   0,
     56,   0,   0,   0,   0,   0,   0,   0,   1,   0,   0,   0,   3,   0,   0,   0,
      0,   0,   0,   0,  15,   0,   0,   0,  68,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   3,   0,   0,   0,   1,   0,   0,   0,  15,  15,   0,   0,
     83,  86,  95,  80,  79,  83,  73,  84,  73,  79,  78,   0,  67,  79,  76,  79,
     82,   0, 171, 171,  79,  83,  71,  78,  44,   0,   0,   0,   1,   0,   0,   0,
      8,   0,   0,   0,  32,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      3,   0,   0,   0,   0,   0,   0,   0,  15,   0,   0,   0,  83,  86,  95,  84,
     65,  82,  71,  69,  84,   0, 171, 171,  83,  72,  68,  82,  56,   0,   0,   0,
     64,   0,   0,   0,  14,   0,   0,   0,  98,  16,   0,   3, 242,  16,  16,   0,
      1,   0,   0,   0, 101,   0,   0,   3, 242,  32,  16,   0,   0,   0,   0,   0,
     54,   0,   0,   5, 242,  32,  16,   0,   0,   0,   0,   0,  70,  30,  16,   0,
      1,   0,   0,   0,  62,   0,   0,   1,  83,  84,  65,  84, 116,   0,   0,   0,
      2,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   2,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   1,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   1,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      0,   0,   0,   0
};

// W-6a: End-to-end Direct3D 11 3D triangle test on Epinephrine Adreno 642L GPU:
//   CreateVertexShader / CreatePixelShader / CreateInputLayout / CreateBuffer(VB) ->
//   ClearRenderTargetView -> OMSetRenderTargets / RSSetViewports / IASetVertexBuffers / Draw(3, 0) ->
//   CopyResource -> Flush -> Map -> verify barycentric RGB interpolation & untouched background!
static int EpiRunD3d11TriTest(UINT rounds)
{
    if (rounds == 0u) { rounds = 1u; }
    IDXGIFactory1* f = NULL;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f));
    if (FAILED(hr)) { printf("d3d11-tri FAIL CreateDXGIFactory1 0x%08lX\n", (unsigned long)hr); return 1; }
    IDXGIAdapter1* target = NULL;
    IDXGIAdapter1* a = NULL;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 d = {};
        a->GetDesc1(&d);
        if (target == NULL && d.VendorId != 0x1414)
        {
            printf("d3d11-tri adapter: %ls (ven %04X dev %04X vid %zu MiB)\n",
                   d.Description, d.VendorId, d.DeviceId, d.DedicatedVideoMemory / (1024u * 1024u));
            target = a;
            a->AddRef();
        }
        a->Release();
    }
    f->Release();
    if (target == NULL) { printf("d3d11-tri FAIL no non-Microsoft DXGI adapter\n"); return 2; }

    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    ID3D11Device* dev = NULL;
    ID3D11DeviceContext* ctx = NULL;
    D3D_FEATURE_LEVEL got = (D3D_FEATURE_LEVEL)0;
    hr = D3D11CreateDevice(target, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, fl, ARRAYSIZE(fl), D3D11_SDK_VERSION,
                           &dev, &got, &ctx);
    target->Release();
    if (FAILED(hr) || dev == NULL || ctx == NULL)
    {
        printf("d3d11-tri FAIL D3D11CreateDevice 0x%08lX\n", (unsigned long)hr);
        return 3;
    }
    printf("d3d11-tri device created: feature_level=0x%X rounds=%u\n", (unsigned)got, rounds);

    const UINT W = 256u, H = 256u;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    ID3D11Texture2D* rt = NULL;
    ID3D11Texture2D* stg = NULL;
    ID3D11RenderTargetView* rtv = NULL;
    ID3D11VertexShader* vs = NULL;
    ID3D11PixelShader* ps = NULL;
    ID3D11InputLayout* il = NULL;
    ID3D11Buffer* vb = NULL;
    int exitCode = 0;

    if (FAILED(hr = dev->CreateTexture2D(&td, NULL, &rt))) { printf("d3d11-tri FAIL CreateTex rt 0x%08lX\n", (unsigned long)hr); exitCode = 4; }
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (exitCode == 0 && FAILED(hr = dev->CreateTexture2D(&td, NULL, &stg))) { printf("d3d11-tri FAIL CreateTex stg 0x%08lX\n", (unsigned long)hr); exitCode = 5; }
    if (exitCode == 0 && FAILED(hr = dev->CreateRenderTargetView(rt, NULL, &rtv))) { printf("d3d11-tri FAIL CreateRTV 0x%08lX\n", (unsigned long)hr); exitCode = 6; }
    if (exitCode == 0 && FAILED(hr = dev->CreateVertexShader(g_TriVsDxbc, sizeof(g_TriVsDxbc), NULL, &vs))) { printf("d3d11-tri FAIL CreateVS 0x%08lX\n", (unsigned long)hr); exitCode = 7; }
    if (exitCode == 0 && FAILED(hr = dev->CreatePixelShader(g_TriPsDxbc, sizeof(g_TriPsDxbc), NULL, &ps))) { printf("d3d11-tri FAIL CreatePS 0x%08lX\n", (unsigned long)hr); exitCode = 8; }

    const D3D11_INPUT_ELEMENT_DESC ied[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    if (exitCode == 0 && FAILED(hr = dev->CreateInputLayout(ied, ARRAYSIZE(ied), g_TriVsDxbc, sizeof(g_TriVsDxbc), &il)))
    {
        printf("d3d11-tri FAIL CreateInputLayout 0x%08lX\n", (unsigned long)hr);
        exitCode = 9;
    }

    // Standard D3D11 NDC vertices -> on 256x256 viewport map to exact pixels:
    //   V0 = (128, 32)  Red   (1, 0, 0, 1)
    //   V1 = ( 32, 224) Green (0, 1, 0, 1)
    //   V2 = (224, 224) Blue  (0, 0, 1, 1)
    struct TriVert { FLOAT pos[4]; FLOAT col[4]; };
    const TriVert verts[3] = {
        { {  0.00f,  0.75f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        { { -0.75f, -0.75f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } },
        { {  0.75f, -0.75f, 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f, 1.0f } },
    };
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = sizeof(verts);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA init = { verts, 0, 0 };
    if (exitCode == 0 && FAILED(hr = dev->CreateBuffer(&bd, &init, &vb)))
    {
        printf("d3d11-tri FAIL CreateBuffer VB 0x%08lX\n", (unsigned long)hr);
        exitCode = 10;
    }

    const ULONGLONG t0 = GetTickCount64();
    UINT64 coreInTotal = 0, coreOutTotal = 0, coreInErr = 0, coreOutErr = 0;
    UINT maxChErr[3] = { 0, 0, 0 };

    if (exitCode == 0)
    {
        const D3D11_VIEWPORT vp = { 0.f, 0.f, (FLOAT)W, (FLOAT)H, 0.f, 1.f };
        const UINT stride = sizeof(TriVert), offset = 0u;
        ctx->OMSetRenderTargets(1, &rtv, NULL);
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->VSSetShader(vs, NULL, 0);
        ctx->PSSetShader(ps, NULL, 0);
    }

    for (UINT r = 0; exitCode == 0 && r < rounds; ++r)
    {
        const FLOAT bg[4] = { (16.f + r * 11.f) / 255.f, (32.f + r * 7.f) / 255.f, (48.f + r * 13.f) / 255.f, 1.0f };
        const UINT wantBg = EpiPackBgra(bg);

        ctx->ClearRenderTargetView(rtv, bg);
        ctx->Draw(3, 0);
        ctx->CopyResource(stg, rt);
        ctx->Flush();

        D3D11_MAPPED_SUBRESOURCE m = {};
        hr = ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m);
        if (FAILED(hr) || m.pData == NULL)
        {
            printf("d3d11-tri FAIL Map r=%u 0x%08lX\n", r, (unsigned long)hr);
            exitCode = 11;
            break;
        }
        const BYTE* base = static_cast<const BYTE*>(m.pData);
        UINT rIn = 0, rOut = 0, rInBad = 0, rOutBad = 0;

        // Exact barycentric weights for V0=(128,32), V1=(32,224), V2=(224,224):
        //   w0 = (224 - y) / 192
        //   w1 = (128 + (y - 32)/2 - x) / 192 = (224 + y - 2*x) / 384
        //   w2 = (x - (128 - (y - 32)/2)) / 192 = (2*x + y - 288) / 384
        for (UINT y = 0; y < H; ++y)
        {
            const UINT* row = reinterpret_cast<const UINT*>(base + (SIZE_T)y * m.RowPitch);
            for (UINT x = 0; x < W; ++x)
            {
                const FLOAT px = (FLOAT)x + 0.5f;
                const FLOAT py = (FLOAT)y + 0.5f;
                const FLOAT w0 = (224.0f - py) / 192.0f;
                const FLOAT w1 = (224.0f + py - 2.0f * px) / 384.0f;
                const FLOAT w2 = (2.0f * px + py - 288.0f) / 384.0f;
                const FLOAT minW = (w0 < w1 ? (w0 < w2 ? w0 : w2) : (w1 < w2 ? w1 : w2));
                const UINT gotPx = row[x];

                if (minW > 0.02f)
                {
                    ++rIn;
                    const UINT wantB = (UINT)(w2 * 255.0f + 0.5f);
                    const UINT wantG = (UINT)(w1 * 255.0f + 0.5f);
                    const UINT wantR = (UINT)(w0 * 255.0f + 0.5f);
                    const UINT gotB = gotPx & 0xFFu;
                    const UINT gotG = (gotPx >> 8) & 0xFFu;
                    const UINT gotR = (gotPx >> 16) & 0xFFu;
                    const UINT gotA = (gotPx >> 24) & 0xFFu;
                    const UINT dB = gotB > wantB ? gotB - wantB : wantB - gotB;
                    const UINT dG = gotG > wantG ? gotG - wantG : wantG - gotG;
                    const UINT dR = gotR > wantR ? gotR - wantR : wantR - gotR;
                    if (dB > maxChErr[0]) { maxChErr[0] = dB; }
                    if (dG > maxChErr[1]) { maxChErr[1] = dG; }
                    if (dR > maxChErr[2]) { maxChErr[2] = dR; }
                    if (gotA != 0xFFu || dB > 2u || dG > 2u || dR > 2u)
                    {
                        if (rInBad < 4)
                        {
                            printf("d3d11-tri IN-MISMATCH r=%u (%u,%u) got=0x%08X want=0xFF%02X%02X%02X\n",
                                   r, x, y, gotPx, wantR, wantG, wantB);
                        }
                        ++rInBad;
                    }
                }
                else if (minW < -0.02f)
                {
                    ++rOut;
                    if (gotPx != wantBg)
                    {
                        if (rOutBad < 4)
                        {
                            printf("d3d11-tri OUT-MISMATCH r=%u (%u,%u) got=0x%08X wantBg=0x%08X\n",
                                   r, x, y, gotPx, wantBg);
                        }
                        ++rOutBad;
                    }
                }
            }
        }
        const auto pxAt = [&](UINT x, UINT y) -> UINT {
            return reinterpret_cast<const UINT*>(base + (SIZE_T)y * m.RowPitch)[x];
        };
        if (r == 0)
        {
            printf("d3d11-tri samples: center(128,160)=0x%08X topR(128,40)=0x%08X leftG(42,218)=0x%08X "
                   "rightB(214,218)=0x%08X bg(10,10)=0x%08X\n",
                   pxAt(128, 160), pxAt(128, 40), pxAt(42, 218), pxAt(214, 218), pxAt(10, 10));
        }
        ctx->Unmap(stg, 0);
        coreInTotal += rIn; coreOutTotal += rOut;
        coreInErr += rInBad; coreOutErr += rOutBad;
        printf("d3d11-tri round %u/%u: core_in=%u(err=%u) core_out=%u(err=%u) maxErr(B,G,R)=(%u,%u,%u) elapsed=%llu ms\n",
               r + 1u, rounds, rIn, rInBad, rOut, rOutBad, maxChErr[0], maxChErr[1], maxChErr[2],
               (unsigned long long)(GetTickCount64() - t0));
    }

    if (vb)  { vb->Release(); }
    if (il)  { il->Release(); }
    if (ps)  { ps->Release(); }
    if (vs)  { vs->Release(); }
    if (rtv) { rtv->Release(); }
    if (stg) { stg->Release(); }
    if (rt)  { rt->Release(); }
    ctx->Release();
    dev->Release();

    if (exitCode == 0 && (coreInErr != 0 || coreOutErr != 0 || coreInTotal == 0)) { exitCode = 20; }
    printf("d3d11-tri %s: rounds=%u core_in=%llu(err=%llu) core_out=%llu(err=%llu) maxErr(B,G,R)=(%u,%u,%u) elapsed=%llu ms\n",
           exitCode == 0 ? "PASS" : "FAIL", rounds,
           (unsigned long long)coreInTotal, (unsigned long long)coreInErr,
           (unsigned long long)coreOutTotal, (unsigned long long)coreOutErr,
           maxChErr[0], maxChErr[1], maxChErr[2],
           (unsigned long long)(GetTickCount64() - t0));
    return exitCode;
}

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc >= 2 && wcscmp(argv[1], L"--d3d11-tri") == 0)
    {
        const UINT r = (argc >= 3) ? (UINT)wcstoul(argv[2], NULL, 0) : 4u;
        return EpiRunD3d11TriTest(r);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--d3d11-gpu") == 0)
    {
        const UINT r = (argc >= 3) ? (UINT)wcstoul(argv[2], NULL, 0) : 8u;
        return EpiRunD3d11GpuTest(r);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--pm4") == 0)
    {
        const UINT r = (argc >= 3) ? (UINT)wcstoul(argv[2], NULL, 0) : 4u;
        const UINT k = (argc >= 4) ? (UINT)wcstoul(argv[3], NULL, 0) : 256u;
        return EpiRunPm4Test(r, k);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--stress") == 0)
    {
        UINT pos[3] = { 0u, 0u, 0u };
        int posCount = 0;
        BOOL noLock = FALSE;
        UINT delayMs = 0u;
        for (int a = 2; a < argc; ++a)
        {
            if (wcscmp(argv[a], L"--nolock") == 0) { noLock = TRUE; }
            else if (wcscmp(argv[a], L"--delay") == 0 && a + 1 < argc) { delayMs = (UINT)wcstoul(argv[++a], NULL, 0); }
            else if (posCount < 3) { pos[posCount++] = (UINT)wcstoul(argv[a], NULL, 0); }
        }
        return EpiRunPagingStress(pos[0], pos[1], pos[2], noLock, delayMs);
    }
    KmtList();
    IDXGIFactory1* f = NULL;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f));
    printf("CreateDXGIFactory1 0x%08lX\n", (unsigned long)hr);
    if (FAILED(hr)) { return 1; }
    IDXGIAdapter1* target = NULL;
    IDXGIAdapter1* a = NULL;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 d = {};
        a->GetDesc1(&d);
        printf(" dxgi[%u] %ls ven %04X dev %04X luid %08lX:%08lX flags 0x%X vid %zu\n", i, d.Description, d.VendorId,
               d.DeviceId, (unsigned long)d.AdapterLuid.HighPart, d.AdapterLuid.LowPart, d.Flags, d.DedicatedVideoMemory);
        if (target == NULL && d.VendorId != 0x1414) { target = a; a->AddRef(); }
        a->Release();
    }
    if (target == NULL) { printf("no non-Microsoft DXGI adapter\n"); f->Release(); return 2; }
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                     D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_1 };
    // Section 9.21.87: which feature levels / flags make the runtime go past GetCaps.
    static const struct { UINT off; UINT n; UINT flags; const char* name; } tries[] = {
        { 0, ARRAYSIZE(fl), 0, "11_1..9_1" }, { 1, 1, 0, "11_0" }, { 3, 1, 0, "10_0" },
        { 5, 1, 0, "9_1" }, { 0, ARRAYSIZE(fl), D3D11_CREATE_DEVICE_DEBUG, "11_1..9_1 debug" },
    };
    for (const auto& t : tries)
    {
        ID3D11Device* dev = NULL;
        D3D_FEATURE_LEVEL got = (D3D_FEATURE_LEVEL)0;
        hr = D3D11CreateDevice(target, D3D_DRIVER_TYPE_UNKNOWN, NULL, t.flags, fl + t.off, t.n, D3D11_SDK_VERSION, &dev,
                               &got, NULL);
        printf("D3D11CreateDevice [%s] 0x%08lX level 0x%X\n", t.name, (unsigned long)hr, (unsigned)got);
        if (dev != NULL && &t == &tries[0]) { EpiProbeResources(dev); }
        if (dev != NULL) { dev->Release(); }
    }
    target->Release();
    f->Release();
    return 0;
}
