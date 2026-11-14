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
        if (dev != NULL) { dev->Release(); }
    }
    target->Release();
    f->Release();
    return 0;
}
