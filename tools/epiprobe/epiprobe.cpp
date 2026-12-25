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

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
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
