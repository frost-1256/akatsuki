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

int wmain(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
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
