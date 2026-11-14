// Epinephrine user-mode display driver, W-1c-1 (G0_GPU_SURVEY section 9.21.79): the probe UMD.
// SPDX-License-Identifier: MIT
// The adapter part follows the render-only sample's rosumd (RosUmdAdapter.cpp, Microsoft, MIT, see
// LICENSE-ROS-MIT.txt). It answers the D3D10/11 adapter DDI, logs every call to
// C:\ProgramData\Epinephrine\umd.log (one line per call, appended), and fails CreateDevice: W-1c-1 only finds out
// who loads the UMD and what the runtime asks before a device exists.
#include <windows.h>
#include <strsafe.h>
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

// WDDM 2.6 DDI with the D3D11.1 feature set (the KMD reports WDDM 2.6 in profiles 1 and 2).
static const UINT64 c_Versions[] = { D3DWDDM2_6_DDI_SUPPORTED, D3DWDDM1_3_DDI_SUPPORTED, D3D11_1_DDI_SUPPORTED,
                                     D3D11_0_DDI_SUPPORTED };

static HRESULT APIENTRY EpiGetSupportedVersions(D3D10DDI_HADAPTER hAdapter, UINT32* puEntries, UINT64* pVersions)
{
    UNREFERENCED_PARAMETER(hAdapter);
    EpiLog("GetSupportedVersions entries=%u buffer=%s", *puEntries, pVersions ? "yes" : "no");
    if (pVersions != NULL && *puEntries < ARRAYSIZE(c_Versions)) { return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER); }
    *puEntries = ARRAYSIZE(c_Versions);
    if (pVersions != NULL) { memcpy(pVersions, c_Versions, sizeof(c_Versions)); }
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
        static_cast<D3D11DDI_THREADING_CAPS*>(p->pData)->Caps = 0;
        break;
    case D3D11DDICAPS_3DPIPELINESUPPORT:
        if (p->DataSize != sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS)) { hr = E_UNEXPECTED; break; }
        // Feature level 9_1 to 11_1, as the final D3D11 UMD on Turnip intends (section 9.21.70).
        static_cast<D3D11DDI_3DPIPELINESUPPORT_CAPS*>(p->pData)->Caps =
            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_11_1) |
            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0) |
            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_1) |
            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_0) |
            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_9_3) |
            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_9_2) |
            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_9_1);
        break;
    case D3D11DDICAPS_SHADER:
        if (p->DataSize != sizeof(D3D11DDI_SHADER_CAPS)) { hr = E_UNEXPECTED; break; }
        static_cast<D3D11DDI_SHADER_CAPS*>(p->pData)->Caps = 0;
        break;
    case D3D11_1DDICAPS_D3D11_OPTIONS:
        if (p->DataSize != sizeof(D3D11_1DDI_D3D11_OPTIONS_DATA)) { hr = E_UNEXPECTED; break; }
        memset(p->pData, 0, p->DataSize);
        break;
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
    a->hRtAdapter = p->hRTAdapter;
    a->Interface = p->Interface;
    a->Version = p->Version;
    a->Cb = p->pAdapterCallbacks;
    D3DDDICB_QUERYADAPTERINFO q = {};
    q.pPrivateDriverData = &a->Info;
    q.PrivateDriverDataSize = sizeof(a->Info);
    a->InfoHr = a->Cb->pfnQueryAdapterInfoCb(a->hRtAdapter.handle, &q);
    EpiLog("OpenAdapter10_2 Interface=0x%08X Version=0x%08X QueryAdapterInfo=0x%08X Magic=0x%08X Ver=%u Wddm=0x%X "
           "VidMem=%u", p->Interface, p->Version, (UINT)a->InfoHr, a->Info.Magic, a->Info.Version,
           a->Info.WddmVersion, a->Info.VidMemBytes);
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
