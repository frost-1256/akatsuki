// Epinephrine user-mode display driver, W-1c-1 (G0_GPU_SURVEY sections 9.21.79 and 9.21.87): the probe UMD.
// SPDX-License-Identifier: MIT
// The adapter part follows the render-only sample's rosumd (RosUmdAdapter.cpp, Microsoft, MIT, see
// LICENSE-ROS-MIT.txt). It answers the D3D10/11 adapter DDI, logs every call to
// C:\ProgramData\Epinephrine\umd.log (one line per call, appended), and fails CreateDevice: W-1c-1 only finds out
// who loads the UMD and what the runtime asks before a device exists.
#include <windows.h>
#include <strsafe.h>
#include <stdlib.h>
// d3d10umddi.h includes d3dkmddi.h (NTSTATUS) and dxgiddi.h (nameless unions), as in rosumd's d3dumddi_.h.
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d10umddi.h>
#pragma warning(pop)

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
};

static void EpiLog(_In_z_ _Printf_format_string_ const char* Fmt, ...)
{
    char line[512];
    SYSTEMTIME t;
    GetLocalTime(&t);
    WCHAR exeW[MAX_PATH] = L"?";
    GetModuleFileNameW(NULL, exeW, MAX_PATH);
    const WCHAR* base = exeW;
    for (const WCHAR* p = exeW; *p; ++p) { if (*p == L'\\') { base = p + 1; } }
    char exe[64];
    WideCharToMultiByte(CP_UTF8, 0, base, -1, exe, sizeof(exe), NULL, NULL);
    size_t used = 0;
    StringCchPrintfA(line, ARRAYSIZE(line), "%02u:%02u:%02u.%03u %lu %s ", t.wHour, t.wMinute, t.wSecond,
                     t.wMilliseconds, GetCurrentProcessId(), exe);
    StringCchLengthA(line, ARRAYSIZE(line), &used);
    va_list a;
    va_start(a, Fmt);
    StringCchVPrintfA(line + used, ARRAYSIZE(line) - used, Fmt, a);
    va_end(a);
    StringCchCatA(line, ARRAYSIZE(line), "\r\n");
    StringCchLengthA(line, ARRAYSIZE(line), &used);
    HANDLE h = CreateFileW(L"C:\\ProgramData\\Epinephrine\\umd.log", FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { return; }
    DWORD n = 0;
    WriteFile(h, line, (DWORD)used, &n, NULL);
    CloseHandle(h);
}

// Section 9.21.88: test knobs, read from C:\ProgramData\Epinephrine\umd.cfg ([umd], values in C notation) at
// OpenAdapter10_2, so the caps can be bisected without a new driver package. Missing file or key: the default.
//   Shader    D3D11DDI_SHADER_CAPS.Caps          (default 0x7 = doubles, CS 4.x, debuggable, as rosumd)
//   Options   bit 0 OutputMergerLogicOp, bit 1 AssignDebugBinarySupport (default 0x3, as rosumd)
//   Threading D3D11DDI_THREADING_CAPS.Caps       (default 0)
//   Pipeline  D3D11DDI_3DPIPELINESUPPORT_CAPS    (default 9_1 to 11_1 = 0x7F)
//   Versions  0 = WDDM 2.3..2.0, 1.3, 11.1, 11.0; 1 = WDDM 1.3 only (rosumd, default); 2 = 11.1, 11.0;
//             3 = WDDM 2.0 only
// v105 (9.21.88): the runtime calls CalcPrivateDeviceSize / CreateDevice only when Shader has bit 0x2
// (D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X); W-1c-2 starts on the WDDM 1.3 DDI.
struct EPI_UMD_CFG
{
    UINT Shader, Threading, Pipeline, Versions, Options;
};
static EPI_UMD_CFG g_Cfg = { 0x7, 0, 0x7F, 1, 0x3 };

static UINT EpiCfgValue(const WCHAR* Key, UINT Default)
{
    WCHAR s[32] = {};
    GetPrivateProfileStringW(L"umd", Key, L"", s, ARRAYSIZE(s), L"C:\\ProgramData\\Epinephrine\\umd.cfg");
    if (s[0] == 0) { return Default; }
    return (UINT)wcstoul(s, NULL, 0);
}

static void EpiCfgRead()
{
    g_Cfg.Shader = EpiCfgValue(L"Shader", 0x7);
    g_Cfg.Options = EpiCfgValue(L"Options", 0x3);
    g_Cfg.Threading = EpiCfgValue(L"Threading", 0);
    g_Cfg.Pipeline = EpiCfgValue(L"Pipeline", 0x7F);
    g_Cfg.Versions = EpiCfgValue(L"Versions", 1);
}

static EPI_UMD_ADAPTER* EpiAdapter(D3D10DDI_HADAPTER h) { return static_cast<EPI_UMD_ADAPTER*>(h.pDrvPrivate); }

static SIZE_T APIENTRY EpiCalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter, const D3D10DDIARG_CALCPRIVATEDEVICESIZE* p)
{
    UNREFERENCED_PARAMETER(hAdapter);
    EpiLog("CalcPrivateDeviceSize Interface=0x%08X Version=0x%08X Flags=0x%08X", p->Interface, p->Version,
           *reinterpret_cast<const UINT*>(&p->Flags));
    return 64;
}

static HRESULT APIENTRY EpiCreateDevice(D3D10DDI_HADAPTER hAdapter, D3D10DDIARG_CREATEDEVICE* p)
{
    UNREFERENCED_PARAMETER(hAdapter);
    EpiLog("CreateDevice Interface=0x%08X Version=0x%08X Flags=0x%08X -> E_NOTIMPL (W-1c-1)", p->Interface,
           p->Version, *reinterpret_cast<const UINT*>(&p->Flags));
    return E_NOTIMPL;
}

static HRESULT APIENTRY EpiCloseAdapter(D3D10DDI_HADAPTER hAdapter)
{
    EpiLog("CloseAdapter");
    HeapFree(GetProcessHeap(), 0, EpiAdapter(hAdapter));
    return S_OK;
}

// Section 9.21.87: the KMD reports WDDM 2.3 in profiles 1 and 2 (9.21.86). v94 to v102 listed WDDM 2.6, 1.3,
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
    UNREFERENCED_PARAMETER(hAdapter);
    EpiLog("GetSupportedVersions entries=%u buffer=%s", *puEntries, pVersions ? "yes" : "no");
    const UINT64* v = c_Versions0;
    UINT32 n = ARRAYSIZE(c_Versions0);
    switch (g_Cfg.Versions)
    {
    case 1: v = c_Versions1; n = ARRAYSIZE(c_Versions1); break;
    case 2: v = c_Versions2; n = ARRAYSIZE(c_Versions2); break;
    case 3: v = c_Versions3; n = ARRAYSIZE(c_Versions3); break;
    default: break;
    }
    if (pVersions != NULL && *puEntries < n) { return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER); }
    *puEntries = n;
    if (pVersions != NULL) { memcpy(pVersions, v, n * sizeof(*v)); }
    return S_OK;
}

static HRESULT APIENTRY EpiGetCaps(D3D10DDI_HADAPTER hAdapter, const D3D10_2DDIARG_GETCAPS* p)
{
    UNREFERENCED_PARAMETER(hAdapter);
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
    default:
        // Unknown types: zero data, success. W-1c-1 only wants to see what is asked.
        if (p->pData != NULL && p->DataSize != 0) { memset(p->pData, 0, p->DataSize); }
        hr = S_OK;
        break;
    }
    EpiLog("GetCaps Type=%u DataSize=%u -> 0x%08X", (UINT)p->Type, p->DataSize, (UINT)hr);
    return hr;
}

extern "C" HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER* p)
{
    EPI_UMD_ADAPTER* a = static_cast<EPI_UMD_ADAPTER*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*a)));
    if (a == NULL) { EpiLog("OpenAdapter10_2 out of memory"); return E_OUTOFMEMORY; }
    EpiCfgRead();
    a->hRtAdapter = p->hRTAdapter;
    a->Interface = p->Interface;
    a->Version = p->Version;
    a->Cb = p->pAdapterCallbacks;
    D3DDDICB_QUERYADAPTERINFO q = {};
    q.pPrivateDriverData = &a->Info;
    q.PrivateDriverDataSize = sizeof(a->Info);
    a->InfoHr = a->Cb->pfnQueryAdapterInfoCb(a->hRtAdapter.handle, &q);
    EpiLog("OpenAdapter10_2 Interface=0x%08X Version=0x%08X QueryAdapterInfo=0x%08X Magic=0x%08X Ver=%u Wddm=0x%X "
           "VidMem=%u cfg Shader=0x%X Threading=0x%X Pipeline=0x%X Versions=%u Options=0x%X", p->Interface, p->Version, (UINT)a->InfoHr, a->Info.Magic, a->Info.Version,
           a->Info.WddmVersion, a->Info.VidMemBytes, g_Cfg.Shader, g_Cfg.Threading, g_Cfg.Pipeline, g_Cfg.Versions,
           g_Cfg.Options);
    const D3D10_2DDI_ADAPTERFUNCS f = { EpiCalcPrivateDeviceSize, EpiCreateDevice, EpiCloseAdapter,
                                        EpiGetSupportedVersions, EpiGetCaps };
    *p->pAdapterFuncs_2 = f;
    p->hAdapter.pDrvPrivate = a;
    return S_OK;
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
        DisableThreadLibraryCalls(hInst);
        EpiLog("DllMain attach");
    }
    return TRUE;
}
