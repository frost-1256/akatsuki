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
    ID3D11Device* dev = NULL;
    D3D_FEATURE_LEVEL got = (D3D_FEATURE_LEVEL)0;
    hr = D3D11CreateDevice(target, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, fl, ARRAYSIZE(fl), D3D11_SDK_VERSION, &dev, &got,
                           NULL);
    printf("D3D11CreateDevice 0x%08lX level 0x%X\n", (unsigned long)hr, (unsigned)got);
    if (dev != NULL) { dev->Release(); }
    target->Release();
    f->Release();
    return 0;
}
