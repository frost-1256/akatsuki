// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - Adapter DDI entry points & logging.

#include "epiumd_vk_dev.h"
#include "../umd/epi_umd_cfg.hxx"

#include <stdarg.h>
#include <stdio.h>

static const WCHAR c_LogPath[] = L"C:\\ProgramData\\Epinephrine\\umd_vk.log";
static const WCHAR c_OldLogPath[] = L"C:\\ProgramData\\Epinephrine\\umd_vk.log.1";
static const WCHAR c_CfgPath[] = L"C:\\ProgramData\\Epinephrine\\umd.cfg";
static volatile LONG g_VkLogLevel = EPI_LOG_LEVEL_DEFAULT;

static void EpiVkLogV(const char* fmt, va_list ap)
{
    char line[512];
    SYSTEMTIME t;
    GetLocalTime(&t);

    int n = snprintf(line, sizeof(line), "%02u:%02u:%02u.%03u %lu %s [vk] ",
                     t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId(), EpiCachedExeName());
    if (n < 0) n = 0;
    if ((size_t)n < sizeof(line) - 4) {
        int m = vsnprintf(line + n, sizeof(line) - (size_t)n - 3, fmt, ap);
        if (m > 0) n += m;
    }
    if ((size_t)n > sizeof(line) - 3) n = (int)sizeof(line) - 3;
    line[n++] = '\r';
    line[n++] = '\n';
    line[n] = '\0';

    HANDLE h = EpiOpenLog(c_LogPath, c_OldLogPath, EPI_LOG_MAX_BYTES);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, line, (DWORD)n, &w, nullptr);
        CloseHandle(h);
    }
}

void EpiVkLog(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    EpiVkLogV(fmt, ap);
    va_end(ap);
}

void EpiVkLogVerbose(const char* fmt, ...)
{
    if (InterlockedCompareExchange(&g_VkLogLevel, 0, 0) == 0) return;
    va_list ap;
    va_start(ap, fmt);
    EpiVkLogV(fmt, ap);
    va_end(ap);
}

static SIZE_T APIENTRY EpiVkCalcPrivateDeviceSize(D3D10DDI_HADAPTER, const D3D10DDIARG_CALCPRIVATEDEVICESIZE*)
{
    return sizeof(EpiVkDevice);
}

static HRESULT APIENTRY EpiVkCreateDevice(D3D10DDI_HADAPTER hAdapter, D3D10DDIARG_CREATEDEVICE* p)
{
    return EpiVkCreateDeviceImpl(static_cast<EpiVkAdapter*>(hAdapter.pDrvPrivate), p);
}

static HRESULT APIENTRY EpiVkCloseAdapter(D3D10DDI_HADAPTER hAdapter)
{
    EpiVkLogVerbose("CloseAdapter");
    HeapFree(GetProcessHeap(), 0, hAdapter.pDrvPrivate);
    return S_OK;
}

static HRESULT APIENTRY EpiVkGetSupportedVersions(D3D10DDI_HADAPTER, UINT32* puEntries, UINT64* pVersions)
{
    static const UINT64 c_Ver[] = { D3DWDDM2_0_DDI_SUPPORTED };
    if (!puEntries) return E_INVALIDARG;
    if (pVersions && *puEntries < 1u) {
        *puEntries = 1u;
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    *puEntries = 1u;
    if (pVersions) pVersions[0] = c_Ver[0];
    return S_OK;
}

static HRESULT APIENTRY EpiVkGetCaps(D3D10DDI_HADAPTER hAdapter, const D3D10_2DDIARG_GETCAPS* p)
{
    if (!p) return E_INVALIDARG;
    const EpiVkAdapter* a = static_cast<const EpiVkAdapter*>(hAdapter.pDrvPrivate);
    const EpiVkD3d11Caps d3d = a ? a->D3dCaps : EpiVkD3d11Caps{};

    switch (p->Type) {
    case D3D11DDICAPS_THREADING:
        if (!p->pData || p->DataSize != sizeof(D3D11DDI_THREADING_CAPS)) {
            EpiVkLog("GetCaps(THREADING) size mismatch %u vs %zu", p->DataSize, sizeof(D3D11DDI_THREADING_CAPS));
            return E_UNEXPECTED;
        }
        static_cast<D3D11DDI_THREADING_CAPS*>(p->pData)->Caps = 0;
        return S_OK;
    case D3D11DDICAPS_3DPIPELINESUPPORT:
        if (!p->pData || p->DataSize != sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS)) return E_UNEXPECTED;
        // Feature levels 9_1 through 11_1 always, plus genuine FL 12_0 (D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0)
        // strictly when verified sparse residency Tier 2 + HW PRR + TypedUAVLoadAdditionalFormats + LogicOp are present.
        static_cast<D3D11DDI_3DPIPELINESUPPORT_CAPS*>(p->pData)->Caps = d3d.pipelineSupportCaps;
        return S_OK;
    case D3D11DDICAPS_SHADER:
        if (!p->pData || p->DataSize != sizeof(D3D11DDI_SHADER_CAPS)) return E_UNEXPECTED;
        // No doubles (GPU has no fp64), no ROVs, no PS-specified stencil ref; TypedUAVLoadAdditionalFormats when verified.
        static_cast<D3D11DDI_SHADER_CAPS*>(p->pData)->Caps = d3d.shaderCaps;
        return S_OK;
    case D3D11_1DDICAPS_D3D11_OPTIONS: {
        if (!p->pData || p->DataSize != sizeof(D3D11_1DDI_D3D11_OPTIONS_DATA)) return E_UNEXPECTED;
        auto* o = static_cast<D3D11_1DDI_D3D11_OPTIONS_DATA*>(p->pData);
        memset(o, 0, sizeof(*o));
        o->OutputMergerLogicOp = d3d.outputMergerLogicOp ? TRUE : FALSE;
        o->AssignDebugBinarySupport = TRUE;
        return S_OK;
    }
    case D3D11_1DDICAPS_ARCHITECTURE_INFO:
        if (!p->pData || p->DataSize != sizeof(D3D11_1DDI_ARCHITECTURE_INFO_DATA)) return E_UNEXPECTED;
        static_cast<D3D11_1DDI_ARCHITECTURE_INFO_DATA*>(p->pData)->TileBasedDeferredRenderer = TRUE;
        return S_OK;
    case D3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT:
        if (!p->pData || p->DataSize != sizeof(D3D11_DDI_SHADER_MIN_PRECISION_SUPPORT_DATA)) return E_UNEXPECTED;
        memset(p->pData, 0, p->DataSize);
        return S_OK;
    case D3DWDDM1_3DDICAPS_D3D11_OPTIONS1: {
        if (!p->pData || p->DataSize != sizeof(D3DWDDM1_3DDI_D3D11_OPTIONS_DATA1)) return E_UNEXPECTED;
        auto* o1 = static_cast<D3DWDDM1_3DDI_D3D11_OPTIONS_DATA1*>(p->pData);
        // Strictly gated on verified Vulkan sparse residency + HW PRR + MinMaxFiltering (+ residency/minLod for Tier 2).
        o1->TiledResourcesSupportFlags = d3d.tiledResourcesSupportFlags;
        return S_OK;
    }
    case D3DWDDM2_0DDICAPS_D3D11_OPTIONS2: {
        if (!p->pData || p->DataSize < sizeof(D3DWDDM2_0DDI_D3D11_OPTIONS2_DATA)) return E_UNEXPECTED;
        memset(p->pData, 0, p->DataSize);
        auto* o2 = static_cast<D3DWDDM2_0DDI_D3D11_OPTIONS2_DATA*>(p->pData);
        o2->ConservativeRasterizationTier =
            static_cast<D3DWDDM2_0DDI_CONSERVATIVE_RASTERIZATION_TIER>(d3d.conservativeRasterizationTier);
        return S_OK;
    }
    case D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE: {
        if (!p->pData || p->DataSize != sizeof(D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS)) return E_UNEXPECTED;
        auto* ma = static_cast<D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS*>(p->pData);
        ma->UMA = d3d.unifiedMemoryArchitecture ? TRUE : FALSE;
        ma->CacheCoherent = d3d.cacheCoherentUma ? TRUE : FALSE;
        return S_OK;
    }
    case D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT: {
        if (!p->pData || p->DataSize < sizeof(D3DWDDM2_0DDI_TEXTURE_LAYOUT_CAPS)) return E_UNEXPECTED;
        memset(p->pData, 0, p->DataSize);
        if (!p->pInfo) {
            auto* tl = static_cast<D3DWDDM2_0DDI_TEXTURE_LAYOUT_CAPS*>(p->pData);
            tl->DeviceDependentLayoutCount = 0;
            tl->DeviceDependentSwizzleCount = 0;
            tl->Supports64KStandardSwizzle = d3d.standardSwizzle64K ? TRUE : FALSE;
        }
        return S_OK;
    }
    case D3DWDDM2_0DDICAPS_D3D11_OPTIONS3: {
        if (!p->pData || p->DataSize != sizeof(D3DWDDM2_0DDI_D3D11_OPTIONS3_DATA)) return E_UNEXPECTED;
        auto* o3 = static_cast<D3DWDDM2_0DDI_D3D11_OPTIONS3_DATA*>(p->pData);
        o3->VPAndRTArrayIndexFromAnyShaderFeedingRasterizer = d3d.vpAndRtArrayIndexFromAnyShader ? TRUE : FALSE;
        return S_OK;
    }
    case D3DWDDM2_0DDICAPS_GPUVA_CAPS:
        if (!p->pData || p->DataSize != sizeof(D3DWDDM2_0DDI_GPUVA_CAPS_DATA)) return E_UNEXPECTED;
        static_cast<D3DWDDM2_0DDI_GPUVA_CAPS_DATA*>(p->pData)->MaxGPUVirtualAddressBitsPerResource = 36;
        return S_OK;
    default:
        if (p->pData && p->DataSize) memset(p->pData, 0, p->DataSize);
        return S_OK;
    }
}

extern "C" HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER* p)
{
    InterlockedExchange(&g_VkLogLevel, (LONG)EpiReadLogLevel(c_CfgPath));
    EpiVkAdapter* a = static_cast<EpiVkAdapter*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*a)));
    if (!a) return E_OUTOFMEMORY;
    a->hRtAdapter = p->hRTAdapter;
    a->Interface = p->Interface;
    a->Version = p->Version;
    a->Cb = p->pAdapterCallbacks;

    D3DDDICB_QUERYADAPTERINFO q = {};
    q.pPrivateDriverData = &a->Info;
    q.PrivateDriverDataSize = sizeof(a->Info);
    a->InfoHr = a->Cb->pfnQueryAdapterInfoCb(a->hRtAdapter.handle, &q);

    EpiVkLogVerbose("OpenAdapter10_2 Interface=0x%08X Version=0x%08X InfoHr=0x%08X Magic=0x%08X VidMem=%u",
             p->Interface, p->Version, (UINT)a->InfoHr, a->Info.Magic, a->Info.VidMemBytes);
    if (FAILED(a->InfoHr) || a->Info.Magic != EPI_VK_INFO_MAGIC) {
        EpiVkLog("OpenAdapter10_2 refused: not Epinephrine KMD (magic=0x%08X)", a->Info.Magic);
        HeapFree(GetProcessHeap(), 0, a);
        return E_FAIL;
    }
    // The runtime reads the caps before CreateDevice, so this is the last moment for the caller (epiumd.dll) to use
    // its WARP adapter instead, for example when DWM starts before the GMU is up.
    if (!EpiVkGpuUsable(&a->ProbeWord, &a->Caps)) {
        EpiVkLog("OpenAdapter10_2 refused: the GPU does not run jobs");
        HeapFree(GetProcessHeap(), 0, a);
        return E_FAIL;
    }
    a->D3dCaps = EpiVkComputeD3d11Caps(a->Caps);
    EpiVkLogVerbose("OpenAdapter10_2 S_OK FL=%s tiledFlags=0x%X typedUavLoad=%d sparseImg2D=%d(feat=%d,probe=%d) minmax=%d",
                    a->D3dCaps.supportsFl12_0 ? "12_0" : "11_1",
                    a->D3dCaps.tiledResourcesSupportFlags,
                    (int)a->D3dCaps.typedUavLoadAdditionalFormats,
                    (int)a->Caps.HasSparseImage2D(),
                    (int)a->Caps.hasSparseResidencyImage2DFeature,
                    (int)a->Caps.hasSparseResidencyImage2DProbed,
                    (int)a->Caps.hasSamplerFilterMinmax);

    const D3D10_2DDI_ADAPTERFUNCS f = {
        EpiVkCalcPrivateDeviceSize,
        EpiVkCreateDevice,
        EpiVkCloseAdapter,
        EpiVkGetSupportedVersions,
        EpiVkGetCaps
    };
    *p->pAdapterFuncs_2 = f;
    p->hAdapter.pDrvPrivate = a;
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(hInst);
    return TRUE;
}
