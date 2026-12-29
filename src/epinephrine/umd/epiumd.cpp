// Epinephrine user-mode display driver (G0_GPU_SURVEY sections 9.21.79 and 9.21.87).
// SPDX-License-Identifier: MIT
// The adapter part follows the render-only sample's rosumd (RosUmdAdapter.cpp, Microsoft, MIT, see
// LICENSE-ROS-MIT.txt). It answers the D3D10/11 adapter DDI, logs every call to
// C:\ProgramData\Epinephrine\umd.log (one line per call, appended). The device it returns by default is WARP drawing
// into Epinephrine's surfaces (epiumd_warp.inc); the other devices are bring-up probes selected by umd.cfg.
#include <windows.h>
#include <strsafe.h>
#include <stdlib.h>
// d3d10umddi.h includes d3dkmddi.h (NTSTATUS) and dxgiddi.h (nameless unions), as in rosumd's d3dumddi_.h.
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d10umddi.h>
#include <d3dkmthk.h>
#pragma warning(pop)

#include "epi_umd_cfg.hxx"

#ifndef EPI_UMD_DIR
#define EPI_UMD_DIR L"C:\\ProgramData\\Epinephrine\\"   // umd.log and umd.cfg; host tests use their own directory
#endif

// Same layout as EPI_UMD_ADAPTER_INFO in epi_wddm.hxx (DXGKQAITYPE_UMDRIVERPRIVATE).
struct EPI_UMD_ADAPTER_INFO
{
    ULONG Magic;          // 'EPUM'
    ULONG Version;
    ULONG WddmVersion;
    ULONG VidMemBytes;
};

struct EPI_UMD_ADAPTER
{
    D3D10DDI_HRTADAPTER hRtAdapter;
    UINT Interface, Version;
    const D3DDDI_ADAPTERCALLBACKS* Cb;
    EPI_UMD_ADAPTER_INFO Info;
    HRESULT InfoHr;
    // Versions=4 (epiumd_warp.inc): d3d10warp.dll opened on the Basic Render adapter
    BOOL WarpOpen;
    D3DKMT_HANDLE WarpKmt;
    D3D10DDI_HADAPTER hWarp;
    D3D10_2DDI_ADAPTERFUNCS WarpFuncs;
    D3DDDI_ADAPTERCALLBACKS WarpCb;
    // umd.cfg VkApps: epiumd_vk.dll. While VkOpen is set, all calls go to it and no WARP adapter is open.
    BOOL VkOpen;
    D3D10DDI_HADAPTER hVk;
    D3D10_2DDI_ADAPTERFUNCS VkFuncs;
};

static void EpiLogV(_In_z_ _Printf_format_string_ const char* Fmt, va_list a)
{
    char line[512];
    SYSTEMTIME t;
    GetLocalTime(&t);
    size_t used = 0;
    StringCchPrintfA(line, ARRAYSIZE(line), "%02u:%02u:%02u.%03u %lu %s ", t.wHour, t.wMinute, t.wSecond,
                     t.wMilliseconds, GetCurrentProcessId(), EpiCachedExeName());
    StringCchLengthA(line, ARRAYSIZE(line), &used);
    StringCchVPrintfA(line + used, ARRAYSIZE(line) - used, Fmt, a);
    StringCchCatA(line, ARRAYSIZE(line), "\r\n");
    StringCchLengthA(line, ARRAYSIZE(line), &used);
    HANDLE h = EpiOpenLog(EPI_UMD_DIR L"umd.log", EPI_UMD_DIR L"umd.log.1", EPI_LOG_MAX_BYTES);
    if (h == INVALID_HANDLE_VALUE) { return; }
    DWORD n = 0;
    WriteFile(h, line, (DWORD)used, &n, NULL);
    CloseHandle(h);
}

static void EpiLog(_In_z_ _Printf_format_string_ const char* Fmt, ...)
{
    va_list a;
    va_start(a, Fmt);
    EpiLogV(Fmt, a);
    va_end(a);
}

static volatile LONG g_LogLevel = EPI_LOG_LEVEL_DEFAULT;

static void EpiLogVerbose(_In_z_ _Printf_format_string_ const char* Fmt, ...)
{
    if (InterlockedCompareExchange(&g_LogLevel, 0, 0) == 0) { return; }
    va_list a;
    va_start(a, Fmt);
    EpiLogV(Fmt, a);
    va_end(a);
}

// Section 9.21.88: test knobs, read from C:\ProgramData\Epinephrine\umd.cfg ([umd], values in C notation) at
// OpenAdapter10_2, so the caps can be bisected without a new driver package. Missing file or key: the default.
//   Shader    D3D11DDI_SHADER_CAPS.Caps          (default 0x7 = doubles, CS 4.x, debuggable, as rosumd)
//   Options   bit 0 OutputMergerLogicOp, bit 1 AssignDebugBinarySupport (default 0x3, as rosumd)
//   Threading D3D11DDI_THREADING_CAPS.Caps       (default 0)
//   Pipeline  D3D11DDI_3DPIPELINESUPPORT_CAPS    (default 9_1 to 11_1 = 0x7F)
//   Versions  4 = WDDM 2.0 device drawn by WARP (epiumd_warp.inc), the default and the only one that draws.
//             Probes: 0 = WDDM 2.3..2.0, 1.3, 11.1, 11.0; 1 = WDDM 1.3 stub (rosumd); 2 = 11.1, 11.0 (CreateDevice
//             fails, and DWM then ends itself with 0x8898008D: black panel); 3 = WDDM 2.0 CPU device without Draw
//             (section 9.21.91, epiumd_dev20.inc)
// Shader, Options, Threading and Pipeline apply to the probes only; with Versions=4 the caps are WARP's.
//   VkApps    processes that draw with the GPU through epiumd_vk.dll, see epi_umd_cfg.hxx (default * = all)
//   D3d12Apps processes that route OpenAdapter12 to epiumd12_vk.dll, see epi_umd_cfg.hxx (default empty = none)
//   ForceWarp 1 = no process does, whatever VkApps / D3d12Apps say (default 0)
// v105 (9.21.88): the runtime calls CalcPrivateDeviceSize / CreateDevice only when Shader has bit 0x2
// (D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X); W-1c-2 starts on the WDDM 1.3 DDI.
struct EPI_UMD_CFG
{
    UINT Shader, Threading, Pipeline, Versions, Options, GpuRender, Gpu3d, ProfileDdi, ForceWarp, LogLevel;
    WCHAR VkApps[256];
};
static const UINT EPI_UMD_VERSIONS_WARP = 4;
static EPI_UMD_CFG g_Cfg = { 0x7, 0, 0x7F, EPI_UMD_VERSIONS_WARP, 0x3, 0, 0, 0, 0, EPI_LOG_LEVEL_DEFAULT, EPI_VK_APPS_DEFAULT };

static UINT EpiCfgValue(const WCHAR* Key, UINT Default)
{
    WCHAR s[32] = {};
    GetPrivateProfileStringW(L"umd", Key, L"", s, ARRAYSIZE(s), EPI_UMD_DIR L"umd.cfg");
    if (s[0] == 0) { return Default; }
    return (UINT)wcstoul(s, NULL, 0);
}

static const WCHAR c_CfgPath[] = EPI_UMD_DIR L"umd.cfg";
static SRWLOCK g_CfgLock = SRWLOCK_INIT;
static HMODULE g_SelfMod = NULL;
static HMODULE g_VkMod = NULL;
static HMODULE g_Vk12Mod = NULL;

static void EpiCfgRead()
{
    EPI_UMD_CFG c = {};
    c.Shader = EpiCfgValue(L"Shader", 0x7);
    c.Options = EpiCfgValue(L"Options", 0x3);
    c.Threading = EpiCfgValue(L"Threading", 0);
    c.Pipeline = EpiCfgValue(L"Pipeline", 0x7F);
    c.Versions = EpiCfgValue(L"Versions", EPI_UMD_VERSIONS_WARP);
    c.GpuRender = EpiCfgValue(L"GpuRender", 0);
    c.Gpu3d = EpiCfgValue(L"Gpu3d", 0);
    c.ProfileDdi = EpiCfgValue(L"ProfileDdi", 0);
    c.ForceWarp = EpiCfgValue(L"ForceWarp", 0);
    c.LogLevel = EpiCfgValue(L"LogLevel", EPI_LOG_LEVEL_DEFAULT);
    GetPrivateProfileStringW(L"umd", L"VkApps", EPI_VK_APPS_DEFAULT, c.VkApps, ARRAYSIZE(c.VkApps), EPI_UMD_DIR L"umd.cfg");
    if (c.Versions == EPI_UMD_VERSIONS_WARP) { c.GpuRender = c.Gpu3d = 0; }
    InterlockedExchange(&g_LogLevel, (LONG)c.LogLevel);
    AcquireSRWLockExclusive(&g_CfgLock);
    g_Cfg = c;
    ReleaseSRWLockExclusive(&g_CfgLock);
}

static EPI_UMD_ADAPTER* EpiAdapter(D3D10DDI_HADAPTER h) { return static_cast<EPI_UMD_ADAPTER*>(h.pDrvPrivate); }

// ---------------------------------------------------------------------------------------------------------------
// W-1c-2 step A (section 9.21.89): a device whose DDIs are named logging stubs (epiumd_stubs.inc, generated from the
// EWDK headers by tools/gen_umd_stubs.py). The few DDIs that must write an output are real. The goal is to see which
// DDIs the runtime, DXGI and DWM call once CreateDevice succeeds; drawing and presenting come in the next steps.
// A stub takes no arguments and returns 0 (or a private size for the CalcPrivate* slots): on ARM64 the caller's
// arguments are in registers and ignored, and the return register is read as void / HRESULT / SIZE_T.

struct EPI_STUB_SLOT
{
    const char* Name;
    int ReturnsSize;
    volatile LONG Hits;
};

static UINT_PTR EpiStubHit(int Table, int Index);
template <int T, int I> static UINT_PTR APIENTRY EpiStub() { return EpiStubHit(T, I); }

#include "epiumd_stubs.inc"

static_assert(sizeof(D3DWDDM1_3DDI_DEVICEFUNCS) == EPI_DEV_SLOTS * sizeof(void*), "WDDM 1.3 device table");
static_assert(sizeof(DXGI1_3_DDI_BASE_FUNCTIONS) == EPI_DXGI_SLOTS * sizeof(void*), "DXGI 1.3 table");
static_assert(sizeof(D3DWDDM2_0DDI_DEVICEFUNCS) == EPI_DEV20_SLOTS * sizeof(void*), "WDDM 2.0 device table");
static_assert(sizeof(DXGI1_4_DDI_BASE_FUNCTIONS) == EPI_DXGI14_SLOTS * sizeof(void*), "DXGI 1.4 table");

static const SIZE_T c_PrivateObjectSize = 256;   // every CalcPrivate*Size answer; the stubs never touch the storage

static UINT_PTR EpiStubHit(int Table, int Index)
{
    EPI_STUB_SLOT& s = c_StubTables[Table][Index];
    const LONG n = InterlockedIncrement(&s.Hits);
    if (n <= 2) { EpiLog("DDI %s %s #%ld", c_StubTableNames[Table], s.Name, n); }
    return s.ReturnsSize ? c_PrivateObjectSize : 0;
}

struct EPI_UMD_DEVICE
{
    ULONG Magic;   // 'EPDV'
    EPI_UMD_ADAPTER* Adapter;
    D3D10DDI_HRTDEVICE hRtDevice;
    const D3DDDI_DEVICECALLBACKS* Kt;
    D3D10DDI_HRTCORELAYER hRtCoreLayer;
    const D3D11DDI_CORELAYER_DEVICECALLBACKS* Um;
    const D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS* Um20;   // WDDM 2.0 interface only (section 9.21.91)
    DXGI_DDI_BASE_CALLBACKS* Dxgi;
    int DevTable, DxgiTable;                                // stub tables in use (0 / 1 or 2 / 3)
    HANDLE hContext;                                        // WDDM 2.0: virtual context
    D3DKMT_HANDLE hPagingQueue, hPagingFence;
    // W-5b: GPU PM4 IB1 submission state (opt-in via umd.cfg GpuRender=1)
    BOOL GpuReady, PendingGpu;
    D3DKMT_HANDLE hRenderFence, hCmdAlloc;
    UINT64 RenderFenceVal;
    D3DGPU_VIRTUAL_ADDRESS CmdGpuVa;
    volatile ULONG* CmdCpu;
    UINT CmdCapDw, CmdDw;
    LONG GpuSubmits, GpuClears, GpuCopies;
    // W-6a: minimal 3D pipeline state (opt-in via umd.cfg GpuRender=1 + Gpu3d=1)
    BOOL Gpu3dReady, Gpu3dVbDirty;
    D3DKMT_HANDLE h3dAlloc;
    D3DGPU_VIRTUAL_ADDRESS Gpu3dVa;
    volatile ULONG* Gpu3dCpu;
    LONG GpuDraws;
    void* CurRtv;
    void* CurVb;
    UINT CurVbStride, CurVbOffset;
    D3D10_DDI_PRIMITIVE_TOPOLOGY CurTopology;
    D3D10_DDI_VIEWPORT CurViewport;
    BOOL HasViewport, HasScissor;
    D3D10_DDI_RECT CurScissor;
    volatile LONG Resources, Allocations;
};

// Counts a call of a DDI that is implemented (not a stub) in the hit table of the device's interface.
#define EPI_HIT(hDevice, Name)                                                                                       do {                                                                                                                 const EPI_UMD_DEVICE* d_ = static_cast<const EPI_UMD_DEVICE*>((hDevice).pDrvPrivate);                            InterlockedIncrement((d_ != NULL && d_->DevTable == 2) ? &g_Dev20Slots[EpiDev20_##Name].Hits                                                                            : &g_DevSlots[EpiDev_##Name].Hits);                   } while (0)

static void EpiLogHits(const char* Tag, EPI_STUB_SLOT* Slots, int Count)
{
    char line[400] = {};
    for (int i = 0; i < Count; ++i)
    {
        if (Slots[i].Hits == 0) { continue; }
        char one[96];
        StringCchPrintfA(one, ARRAYSIZE(one), " %s=%ld", Slots[i].Name + 3, Slots[i].Hits);
        if (FAILED(StringCchCatA(line, ARRAYSIZE(line), one)))
        {
            EpiLog("hits %s%s", Tag, line);
            StringCchCopyA(line, ARRAYSIZE(line), one);
        }
    }
    EpiLog("hits %s%s", Tag, line);
}

// Answers taken from rosumd (RosUmdDevice::CheckFormatSupport / CheckCounterInfo / CheckMultisampleQualityLevels).
static void APIENTRY EpiCheckFormatSupport(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT* pSupport)
{
    UNREFERENCED_PARAMETER(Format);
    *pSupport = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
                D3D10_DDI_FORMAT_SUPPORT_BLENDABLE | D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER |
                D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES | D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER;
    EPI_HIT(hDevice, CheckFormatSupport);
}

static void APIENTRY EpiCheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT SampleCount,
                                                      UINT Flags, UINT* pNumQualityLevels)
{
    UNREFERENCED_PARAMETER(Format);
    UNREFERENCED_PARAMETER(SampleCount);
    UNREFERENCED_PARAMETER(Flags);
    *pNumQualityLevels = 0;
    EPI_HIT(hDevice, CheckMultisampleQualityLevels);
}

static void APIENTRY EpiCheckCounterInfo(D3D10DDI_HDEVICE hDevice, D3D10DDI_COUNTER_INFO* pInfo)
{
    UNREFERENCED_PARAMETER(hDevice);
    static const D3D10DDI_COUNTER_INFO c_None = { D3D10DDI_QUERY(D3D10DDI_COUNTER_DEVICE_DEPENDENT_0 + 3), 3, 1 };
    *pInfo = c_None;
    EpiLog("DDI dev CheckCounterInfo");
}

static void APIENTRY EpiCheckDirectFlipSupport(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource1,
                                               D3D10DDI_HRESOURCE hResource2, UINT Flags, BOOL* pSupported)
{
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(hResource1);
    UNREFERENCED_PARAMETER(hResource2);
    UNREFERENCED_PARAMETER(Flags);
    *pSupported = FALSE;
    EpiLog("DDI dev CheckDirectFlipSupport -> FALSE");
}

static void EpiDestroyContext20(EPI_UMD_DEVICE* d);

static void APIENTRY EpiDestroyDevice(D3D10DDI_HDEVICE hDevice)
{
    EPI_UMD_DEVICE* d = static_cast<EPI_UMD_DEVICE*>(hDevice.pDrvPrivate);
    if (d == NULL) { return; }
    EpiLog("DestroyDevice magic=0x%08X resources %ld allocations %ld gpu(ready=%d 3d=%d submits=%ld clears=%ld copies=%ld draws=%ld)",
           d->Magic, d->Resources, d->Allocations, d->GpuReady ? 1 : 0, d->Gpu3dReady ? 1 : 0,
           d->GpuSubmits, d->GpuClears, d->GpuCopies, d->GpuDraws);
    EpiLogHits(c_StubTableNames[d->DevTable], c_StubTables[d->DevTable], c_StubTableSlots[d->DevTable]);
    EpiLogHits(c_StubTableNames[d->DxgiTable], c_StubTables[d->DxgiTable], c_StubTableSlots[d->DxgiTable]);
    if (d->DevTable == 2) { EpiDestroyContext20(d); }
    d->Magic = 0;
}

#include "epiumd_dev20.inc"
#include "epiumd_warp.inc"

static SIZE_T APIENTRY EpiCalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter, const D3D10DDIARG_CALCPRIVATEDEVICESIZE* p)
{
    EPI_UMD_ADAPTER* a = EpiAdapter(hAdapter);
    if (a->VkOpen) { return a->VkFuncs.pfnCalcPrivateDeviceSize(a->hVk, p); }
    if (a->WarpOpen) { return a->WarpFuncs.pfnCalcPrivateDeviceSize(a->hWarp, p); }
    EpiLog("CalcPrivateDeviceSize Interface=0x%08X Version=0x%08X Flags=0x%08X", p->Interface, p->Version,
           *reinterpret_cast<const UINT*>(&p->Flags));
    return sizeof(EPI_UMD_DEVICE);
}

static HRESULT APIENTRY EpiCreateDevice(D3D10DDI_HADAPTER hAdapter, D3D10DDIARG_CREATEDEVICE* p)
{
    const BOOL wddm20 = (p->Interface == D3DWDDM2_0_DDI_INTERFACE_VERSION) ? TRUE : FALSE;
    if (EpiAdapter(hAdapter)->VkOpen)
    {
        // No WARP device here: the runtime has already set itself up for the caps of the Vulkan device, and DWM crashed
        // (0xC0000005 in D3D10Warp.dll or dwmcore.dll) with a WARP device behind them. The caller sees the failure and
        // opens the adapter again, which then is WARP if the GPU does not work (EpiVkOpen).
        const EPI_UMD_ADAPTER* a = EpiAdapter(hAdapter);
        const HRESULT hr = a->VkFuncs.pfnCreateDevice(a->hVk, p);
        if (FAILED(hr)) { EpiLog("CreateDevice epiumd_vk.dll -> 0x%08X", (UINT)hr); }
        else { EpiLogVerbose("CreateDevice epiumd_vk.dll -> 0x%08X", (UINT)hr); }
        return hr;
    }
    if (EpiAdapter(hAdapter)->WarpOpen) { return wddm20 ? EpiWarpCreateDevice(EpiAdapter(hAdapter), p) : E_NOTIMPL; }
    if (p->Interface != D3DWDDM1_3_DDI_INTERFACE_VERSION && !wddm20)
    {
        // WDDM 1.3 (stub device, 9.21.89) and WDDM 2.0 (CPU-emulated device, 9.21.91) only; umd.cfg Versions 0 / 2
        // can make the runtime pick another one.
        EpiLog("CreateDevice Interface=0x%08X Version=0x%08X -> E_NOTIMPL (only WDDM 1.3 / 2.0)", p->Interface, p->Version);
        return E_NOTIMPL;
    }
    EPI_UMD_DEVICE* d = static_cast<EPI_UMD_DEVICE*>(p->hDrvDevice.pDrvPrivate);
    RtlZeroMemory(d, sizeof(*d));
    d->Magic = 0x56445045;
    d->Adapter = EpiAdapter(hAdapter);
    d->hRtDevice = p->hRTDevice;
    d->Kt = p->pKTCallbacks;
    d->hRtCoreLayer = p->hRTCoreLayer;
    d->Um = p->p11UMCallbacks;
    d->Dxgi = p->DXGIBaseDDI.pDXGIBaseCallbacks;
    if (wddm20)
    {
        d->Um20 = p->pWDDM2_0UMCallbacks;
        d->DevTable = 2;
        d->DxgiTable = 3;
        EpiFillDevice20(p->pWDDM2_0DeviceFuncs);
        EpiFillDxgi14(p->DXGIBaseDDI.pDXGIDDIBaseFunctions5);
        EpiCreateContext20(d);
        EpiLog("CreateDevice Interface=0x%08X Version=0x%08X Flags=0x%08X -> S_OK (WDDM 2.0 CPU device, %d + %d DDIs)",
               p->Interface, p->Version, *reinterpret_cast<const UINT*>(&p->Flags), EPI_DEV20_SLOTS, EPI_DXGI14_SLOTS);
        return S_OK;
    }
    d->DevTable = 0;
    d->DxgiTable = 1;

    memcpy(p->pWDDM1_3DeviceFuncs, c_DevStubs, sizeof(c_DevStubs));
    D3DWDDM1_3DDI_DEVICEFUNCS* f = p->pWDDM1_3DeviceFuncs;
    f->pfnCheckFormatSupport = EpiCheckFormatSupport;
    f->pfnCheckMultisampleQualityLevels = EpiCheckMultisampleQualityLevels;
    f->pfnCheckCounterInfo = EpiCheckCounterInfo;
    f->pfnCheckDirectFlipSupport = EpiCheckDirectFlipSupport;
    f->pfnDestroyDevice = EpiDestroyDevice;
    memcpy(p->DXGIBaseDDI.pDXGIDDIBaseFunctions4, c_DxgiStubs, sizeof(c_DxgiStubs));

    EpiLog("CreateDevice Interface=0x%08X Version=0x%08X Flags=0x%08X -> S_OK (stub device, %d + %d DDIs)",
           p->Interface, p->Version, *reinterpret_cast<const UINT*>(&p->Flags), EPI_DEV_SLOTS, EPI_DXGI_SLOTS);
    return S_OK;
}

static HRESULT APIENTRY EpiCloseAdapter(D3D10DDI_HADAPTER hAdapter)
{
    EPI_UMD_ADAPTER* a = EpiAdapter(hAdapter);
    if (a->VkOpen) { (void)a->VkFuncs.pfnCloseAdapter(a->hVk); }
    if (a->WarpOpen) { EpiWarpClose(a); }
    else { EpiLogVerbose("CloseAdapter"); }
    HeapFree(GetProcessHeap(), 0, a);
    return S_OK;
}

// Section 9.21.87: the KMD reported WDDM 2.3 in profiles 1 and 2 (9.21.86) until v175, and 2.2 since v176. v94 to v102 listed WDDM 2.6, 1.3,
// D3D11.1 and D3D11.0, and the runtime closed the adapter after GetCaps without CalcPrivateDeviceSize: no entry
// matched a WDDM 2.3 kernel driver. List the WDDM 2.x DDIs up to 2.3 first; CalcPrivateDeviceSize and CreateDevice
// log the Interface / Version the runtime picks.
static const UINT64 c_Versions0[] = { D3DWDDM2_3_DDI_SUPPORTED, D3DWDDM2_2_DDI_SUPPORTED, D3DWDDM2_1_DDI_SUPPORTED,
                                      D3DWDDM2_0_DDI_SUPPORTED, D3DWDDM1_3_DDI_SUPPORTED, D3D11_1_DDI_SUPPORTED,
                                      D3D11_0_DDI_SUPPORTED };
static const UINT64 c_Versions1[] = { D3DWDDM1_3_DDI_SUPPORTED };
static const UINT64 c_Versions2[] = { D3D11_1_DDI_SUPPORTED, D3D11_0_DDI_SUPPORTED };
static const UINT64 c_Versions3[] = { D3DWDDM2_0_DDI_SUPPORTED };

static HRESULT APIENTRY EpiGetSupportedVersions(D3D10DDI_HADAPTER hAdapter, UINT32* puEntries, UINT64* pVersions)
{
    const EPI_UMD_ADAPTER* a = EpiAdapter(hAdapter);
    if (a->VkOpen) { return a->VkFuncs.pfnGetSupportedVersions(a->hVk, puEntries, pVersions); }
    if (!a->WarpOpen)
    {
        EpiLog("GetSupportedVersions entries=%u buffer=%s", *puEntries, pVersions ? "yes" : "no");
    }
    const UINT64* v = c_Versions0;
    UINT32 n = ARRAYSIZE(c_Versions0);
    switch (g_Cfg.Versions)
    {
    case 1: v = c_Versions1; n = ARRAYSIZE(c_Versions1); break;
    case 2: v = c_Versions2; n = ARRAYSIZE(c_Versions2); break;
    case 3:
    case EPI_UMD_VERSIONS_WARP: v = c_Versions3; n = ARRAYSIZE(c_Versions3); break;
    default: break;
    }
    if (pVersions != NULL && *puEntries < n) { return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER); }
    *puEntries = n;
    if (pVersions != NULL) { memcpy(pVersions, v, n * sizeof(*v)); }
    return S_OK;
}

static HRESULT APIENTRY EpiGetCaps(D3D10DDI_HADAPTER hAdapter, const D3D10_2DDIARG_GETCAPS* p)
{
    const EPI_UMD_ADAPTER* a = EpiAdapter(hAdapter);
    if (a->VkOpen) { return a->VkFuncs.pfnGetCaps(a->hVk, p); }
    if (a->WarpOpen) { return a->WarpFuncs.pfnGetCaps(a->hWarp, p); }
    HRESULT hr = S_OK;
    switch (p->Type)
    {
    case D3D11DDICAPS_THREADING:
        if (p->DataSize != sizeof(D3D11DDI_THREADING_CAPS)) { hr = E_UNEXPECTED; break; }
        static_cast<D3D11DDI_THREADING_CAPS*>(p->pData)->Caps = g_Cfg.Threading;
        break;
    case D3D11DDICAPS_3DPIPELINESUPPORT:
        if (p->DataSize != sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS)) { hr = E_UNEXPECTED; break; }
        // Feature level 9_1 to 11_1, as the final D3D11 UMD on Turnip intends (section 9.21.70).
        // Default 0x7F = levels 10_0 (bit 0) to 9_3 (bit 6), i.e. 9_1 to 11_1; umd.cfg Pipeline overrides it.
        static_cast<D3D11DDI_3DPIPELINESUPPORT_CAPS*>(p->pData)->Caps = g_Cfg.Pipeline;
        break;
    case D3D11DDICAPS_SHADER:
        if (p->DataSize != sizeof(D3D11DDI_SHADER_CAPS)) { hr = E_UNEXPECTED; break; }
        static_cast<D3D11DDI_SHADER_CAPS*>(p->pData)->Caps = g_Cfg.Shader;
        break;
    case D3D11_1DDICAPS_D3D11_OPTIONS:
    {
        if (p->DataSize != sizeof(D3D11_1DDI_D3D11_OPTIONS_DATA)) { hr = E_UNEXPECTED; break; }
        // Section 9.21.88: feature level 11_1 requires the logic op; v104 answered 0 and the runtime closed.
        D3D11_1DDI_D3D11_OPTIONS_DATA* o = static_cast<D3D11_1DDI_D3D11_OPTIONS_DATA*>(p->pData);
        o->OutputMergerLogicOp = (g_Cfg.Options & 1) ? TRUE : FALSE;
        o->AssignDebugBinarySupport = (g_Cfg.Options & 2) ? TRUE : FALSE;
        break;
    }
    case D3D11_1DDICAPS_ARCHITECTURE_INFO:
        if (p->DataSize != sizeof(D3D11_1DDI_ARCHITECTURE_INFO_DATA)) { hr = E_UNEXPECTED; break; }
        static_cast<D3D11_1DDI_ARCHITECTURE_INFO_DATA*>(p->pData)->TileBasedDeferredRenderer = TRUE;   // Adreno
        break;
    case D3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT:
        if (p->DataSize != sizeof(D3D11_DDI_SHADER_MIN_PRECISION_SUPPORT_DATA)) { hr = E_UNEXPECTED; break; }
        memset(p->pData, 0, p->DataSize);
        break;
    case D3DWDDM2_0DDICAPS_GPUVA_CAPS:
        // Section 9.21.92: v110 answered 0 bits (default branch) and DWM gave up on the WDDM 2.0 device after
        // 8 tries (0x8898008D). Same as the KMD's DXGK_GPUMMUCAPS::VirtualAddressBitCount (EPI_GPUVA_BITS 36).
        if (p->DataSize != sizeof(D3DWDDM2_0DDI_GPUVA_CAPS_DATA)) { hr = E_UNEXPECTED; break; }
        static_cast<D3DWDDM2_0DDI_GPUVA_CAPS_DATA*>(p->pData)->MaxGPUVirtualAddressBitsPerResource = 36;
        break;
    default:
        // Unknown types: zero data, success. W-1c-1 only wants to see what is asked.
        if (p->pData != NULL && p->DataSize != 0) { memset(p->pData, 0, p->DataSize); }
        hr = S_OK;
        break;
    }
    EpiLogVerbose("GetCaps Type=%u DataSize=%u -> 0x%08X", (UINT)p->Type, p->DataSize, (UINT)hr);
    return hr;
}

// Opens epiumd_vk.dll instead of WARP, unless umd.cfg keeps the process on WARP. It runs a job on the GPU first and
// refuses when that does not work, for example when DWM starts before the GMU is up. The adapter is WARP then, with the
// caps of WARP.
static void EpiVkOpen(EPI_UMD_ADAPTER* a, const D3D10DDIARG_OPENADAPTER* p)
{
    AcquireSRWLockShared(&g_CfgLock);
    const EPI_UMD_CFG cfg = g_Cfg;
    ReleaseSRWLockShared(&g_CfgLock);
    WCHAR exe[MAX_PATH] = {};
    GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (cfg.Versions != EPI_UMD_VERSIONS_WARP || cfg.ForceWarp || !EpiAppListAllows(cfg.VkApps, EpiBaseName(exe))) { return; }

    typedef HRESULT(APIENTRY * OPEN_VK)(D3D10DDIARG_OPENADAPTER*);
    HMODULE m = static_cast<HMODULE>(InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_VkMod), NULL, NULL));
    if (m == NULL)
    {
        HMODULE loaded = LoadLibraryExW(L"epiumd_vk.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (loaded == NULL) { loaded = LoadLibraryW(L"C:\\epinephrine\\turnip\\epiumd_vk.dll"); }
        if (loaded != NULL)
        {
            HMODULE prev = static_cast<HMODULE>(InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_VkMod), loaded, NULL));
            if (prev != NULL) { FreeLibrary(loaded); m = prev; }
            else { m = loaded; }
        }
    }
    OPEN_VK fn = (m != NULL) ? reinterpret_cast<OPEN_VK>(GetProcAddress(m, "OpenAdapter10_2")) : NULL;
    if (fn == NULL)
    {
        EpiLog("OpenAdapter10_2 epiumd_vk.dll load/export failed (mod=%p err=%lu)", m, GetLastError());
        return;
    }
    D3D10DDIARG_OPENADAPTER q = *p;
    q.pAdapterFuncs_2 = &a->VkFuncs;
    q.hAdapter.pDrvPrivate = NULL;
    const HRESULT hr = fn(&q);
    if (FAILED(hr)) { EpiLog("OpenAdapter10_2 epiumd_vk.dll -> 0x%08X (falling back to WARP)", (UINT)hr); return; }
    EpiLogVerbose("OpenAdapter10_2 epiumd_vk.dll -> 0x%08X", (UINT)hr);
    a->hVk = q.hAdapter;
    a->VkOpen = TRUE;
}

extern "C" HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER* p)
{
    EpiCfgRead();
    EPI_UMD_ADAPTER* a = static_cast<EPI_UMD_ADAPTER*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*a)));
    if (a == NULL) { EpiLog("OpenAdapter10_2 out of memory"); return E_OUTOFMEMORY; }
    a->hRtAdapter = p->hRTAdapter;
    a->Interface = p->Interface;
    a->Version = p->Version;
    a->Cb = p->pAdapterCallbacks;
    D3DDDICB_QUERYADAPTERINFO q = {};
    q.pPrivateDriverData = &a->Info;
    q.PrivateDriverDataSize = sizeof(a->Info);
    a->InfoHr = a->Cb->pfnQueryAdapterInfoCb(a->hRtAdapter.handle, &q);
    EpiLogVerbose("OpenAdapter10_2 Interface=0x%08X Version=0x%08X QueryAdapterInfo=0x%08X Magic=0x%08X Ver=%u Wddm=0x%X "
           "VidMem=%u cfg Shader=0x%X Threading=0x%X Pipeline=0x%X Versions=%u Options=0x%X GpuRender=%u Gpu3d=%u",
           p->Interface, p->Version, (UINT)a->InfoHr, a->Info.Magic, a->Info.Version,
           a->Info.WddmVersion, a->Info.VidMemBytes, g_Cfg.Shader, g_Cfg.Threading, g_Cfg.Pipeline, g_Cfg.Versions,
           g_Cfg.Options, g_Cfg.GpuRender, g_Cfg.Gpu3d);
    EpiVkOpen(a, p);
    if (g_Cfg.Versions == EPI_UMD_VERSIONS_WARP && !a->VkOpen)
    {
        const HRESULT hr = EpiWarpOpen(a, p);
        if (FAILED(hr)) { HeapFree(GetProcessHeap(), 0, a); return hr; }
    }
    const D3D10_2DDI_ADAPTERFUNCS f = { EpiCalcPrivateDeviceSize, EpiCreateDevice, EpiCloseAdapter,
                                        EpiGetSupportedVersions, EpiGetCaps };
    *p->pAdapterFuncs_2 = f;
    p->hAdapter.pDrvPrivate = a;
    return S_OK;
}

static HMODULE EpiLoadSiblingDll(const WCHAR* DllName)
{
    if (g_SelfMod == NULL) { return NULL; }
    WCHAR path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(g_SelfMod, path, ARRAYSIZE(path));
    if (n == 0 || n >= ARRAYSIZE(path)) { return NULL; }
    WCHAR* slash = wcsrchr(path, L'\\');
    if (slash == NULL) { slash = wcsrchr(path, L'/'); }
    if (slash == NULL) { return NULL; }
    slash[1] = L'\0';
    if (FAILED(StringCchCatW(path, ARRAYSIZE(path), DllName))) { return NULL; }
    return LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}

// D3D12 entry point: opt-in router to epiumd12_vk.dll via [umd] D3d12Apps= in umd.cfg.
// Non-opted-in processes fail immediately without loading any DLL so d3d12core.dll cleanly uses WARP D3D12.
extern "C" HRESULT APIENTRY OpenAdapter12(void* pOpenAdapter)
{
    if (!EpiPickD3d12Backend(c_CfgPath, EpiCachedExeName())) { return E_FAIL; }
    if (pOpenAdapter == NULL) { return E_INVALIDARG; }

    InterlockedExchange(&g_LogLevel, (LONG)EpiReadLogLevel(c_CfgPath));

    typedef HRESULT(APIENTRY * OPEN_VK12)(void*);
    HMODULE m = static_cast<HMODULE>(InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_Vk12Mod), NULL, NULL));
    if (m == NULL)
    {
        HMODULE loaded = LoadLibraryExW(L"epiumd12_vk.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (loaded == NULL) { loaded = EpiLoadSiblingDll(L"epiumd12_vk.dll"); }
        if (loaded == NULL)
        {
            loaded = LoadLibraryExW(L"C:\\Windows\\System32\\epiumd12_vk.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        }
        if (loaded != NULL)
        {
            HMODULE prev = static_cast<HMODULE>(
                InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_Vk12Mod), loaded, NULL));
            if (prev != NULL) { FreeLibrary(loaded); m = prev; }
            else { m = loaded; }
        }
    }

    OPEN_VK12 fn = (m != NULL) ? reinterpret_cast<OPEN_VK12>(GetProcAddress(m, "OpenAdapter12")) : NULL;
    if (fn == NULL)
    {
        EpiLog("OpenAdapter12 epiumd12_vk.dll load/export failed (mod=%p err=%lu)", m, GetLastError());
        return E_FAIL;
    }

    const HRESULT hr = fn(pOpenAdapter);
    if (FAILED(hr))
    {
        EpiLog("OpenAdapter12 epiumd12_vk.dll -> 0x%08X (failing closed to WARP)", (UINT)hr);
        return E_FAIL;
    }
    EpiLogVerbose("OpenAdapter12 epiumd12_vk.dll -> 0x%08X", (UINT)hr);
    return hr;
}

// D3D9 entry point (UserModeDriverName is also read by the D3D9 runtime): logged and refused.
extern "C" HRESULT APIENTRY OpenAdapter(D3DDDIARG_OPENADAPTER* p)
{
    EpiLog("OpenAdapter (D3D9) Interface=%u Version=%u -> E_NOTIMPL (W-1c-1)", p->Interface, p->Version);
    return E_NOTIMPL;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD Reason, LPVOID Reserved)
{
    UNREFERENCED_PARAMETER(Reserved);
    if (Reason == DLL_PROCESS_ATTACH)
    {
        g_SelfMod = hInst;
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}
