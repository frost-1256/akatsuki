// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD (epiumd12_vk.dll) - Adapter DDI entry points, opt-in gate, caps & logging.

#include "epiumd12_vk_dev.h"

#include <stdarg.h>
#include <stdio.h>

static const WCHAR c_LogPath[]    = L"C:\\ProgramData\\Epinephrine\\umd12_vk.log";
static const WCHAR c_OldLogPath[] = L"C:\\ProgramData\\Epinephrine\\umd12_vk.log.1";
static const WCHAR c_CfgPath[]    = L"C:\\ProgramData\\Epinephrine\\umd.cfg";
static volatile LONG g_Vk12LogLevel = EPI_LOG_LEVEL_DEFAULT;

static void EpiVk12LogV(const char* fmt, va_list ap)
{
    char line[512];
    SYSTEMTIME t;
    GetLocalTime(&t);

    int n = snprintf(line, sizeof(line), "%02u:%02u:%02u.%03u %lu %s [vk12] ",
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

void EpiVk12Log(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    EpiVk12LogV(fmt, ap);
    va_end(ap);
}

void EpiVk12LogVerbose(const char* fmt, ...)
{
    if (InterlockedCompareExchange(&g_Vk12LogLevel, 0, 0) == 0) return;
    va_list ap;
    va_start(ap, fmt);
    EpiVk12LogV(fmt, ap);
    va_end(ap);
}

static bool IsProcessOptedInD3d12()
{
    WCHAR list[1024] = {};
    GetPrivateProfileStringW(L"umd", L"D3d12Apps", EPI_D3D12_APPS_DEFAULT, list,
                             (DWORD)(sizeof(list) / sizeof(list[0])), c_CfgPath);
    WCHAR exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH - 1);
    return EpiVk12D3d12AppsAllows(list, exe) != FALSE;
}

// ---- Adapter DDI callbacks ----

static SIZE_T APIENTRY EpiVk12CalcPrivateDeviceSize(D3D12DDI_HADAPTER, const D3D12DDIARG_CALCPRIVATEDEVICESIZE* p)
{
    EpiVk12LogVerbose("CalcPrivateDeviceSize if=0x%08X ver=0x%08X -> %zu", p ? p->Interface : 0, p ? p->Version : 0, sizeof(EpiVk12Device));
    return sizeof(EpiVk12Device);
}

static HRESULT APIENTRY EpiVk12CreateDevice(D3D12DDI_HADAPTER hAdapter, const D3D12DDIARG_CREATEDEVICE_0003* p)
{
    return EpiVk12CreateDeviceImpl(static_cast<EpiVk12Adapter*>(hAdapter.pDrvPrivate), p);
}

static void APIENTRY EpiVk12DestroyDevice(D3D12DDI_HDEVICE hDev)
{
    EpiVk12DestroyDeviceImpl(hDev);
}

static HRESULT APIENTRY EpiVk12CloseAdapter(D3D12DDI_HADAPTER hAdapter)
{
    EpiVk12LogVerbose("CloseAdapter");
    HeapFree(GetProcessHeap(), 0, hAdapter.pDrvPrivate);
    return S_OK;
}

static HRESULT APIENTRY EpiVk12GetSupportedVersions(D3D12DDI_HADAPTER, UINT32* puEntries, UINT64* pVersions)
{
    static const UINT64 c_Versions[] = { D3D12DDI_SUPPORTED_0022 };
    constexpr UINT32 c_Count = (UINT32)(sizeof(c_Versions) / sizeof(c_Versions[0]));
    if (!puEntries) return E_INVALIDARG;
    const UINT32 inCount = *puEntries;
    if (pVersions) {
        if (*puEntries < c_Count) {
            *puEntries = c_Count;
            EpiVk12LogVerbose("GetSupportedVersions in=%u pVersions!=null -> INSUFFICIENT (%u)", inCount, c_Count);
            return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        }
        for (UINT32 i = 0; i < c_Count; ++i) pVersions[i] = c_Versions[i];
    }
    *puEntries = c_Count;
    EpiVk12LogVerbose("GetSupportedVersions in=%u pVersions=%p -> S_OK count=%u ver0=0x%016llX",
                      inCount, pVersions, c_Count, (unsigned long long)c_Versions[0]);
    return S_OK;
}

static HRESULT APIENTRY EpiVk12GetOptionalDDITables(D3D12DDI_HADAPTER, UINT32* puEntries, D3D12DDI_TABLE_REQUEST* pReq)
{
    if (!puEntries) return E_INVALIDARG;
    EpiVk12LogVerbose("GetOptionalDDITables in=%u pReq=%p -> 0", *puEntries, pReq);
    *puEntries = 0;
    return S_OK;
}

static HRESULT APIENTRY EpiVk12FillDDITable(
    D3D12DDI_HADAPTER hAdapter,
    D3D12DDI_TABLE_TYPE tableType,
    VOID* pTable,
    SIZE_T tableSize,
    UINT ddiVersion,
    D3D12DDI_HRTTABLE hRTTable)
{
    return EpiVk12FillDDITableImpl(static_cast<EpiVk12Adapter*>(hAdapter.pDrvPrivate), tableType, pTable, tableSize, ddiVersion, hRTTable);
}

static HRESULT APIENTRY EpiVk12GetCaps(D3D12DDI_HADAPTER hAdapter, const D3D12DDIARG_GETCAPS* p)
{
    if (!p) return E_INVALIDARG;
    const auto* a = static_cast<const EpiVk12Adapter*>(hAdapter.pDrvPrivate);
    const EpiVk12D3d12Caps caps = a ? a->caps : EpiVk12D3d12Caps{};
    EpiVk12LogVerbose("GetCaps type=%u pInfo=%p pData=%p size=%u", (UINT)p->Type, p->pInfo, p->pData, p->DataSize);
    switch (p->Type) {
    case D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS)) return E_INVALIDARG;
        auto* m = static_cast<D3D12DDI_MEMORY_ARCHITECTURE_CAPS*>(p->pData);
        memset(p->pData, 0, p->DataSize);
        m->UMA = TRUE;
        m->IOCoherent = FALSE;
        m->CacheCoherent = FALSE;
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS: {
        if (!p->pData) return E_INVALIDARG;
        if (p->pInfo) {
            if (p->DataSize < sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS)) return E_INVALIDARG;
            auto* rm = static_cast<D3D12DDI_ROW_MAJOR_LAYOUT_CAPS*>(p->pData);
            memset(rm, 0, sizeof(*rm));
            rm->SubCaps[0].MaxElementSize = 16;
            rm->SubCaps[0].BaseOffsetAlignment = EPI_VK12_PLACEMENT_ALIGN;
            rm->SubCaps[0].PitchAlignment = EPI_VK12_ROW_PITCH_ALIGN;
            rm->SubCaps[0].DepthPitchAlignment = EPI_VK12_ROW_PITCH_ALIGN;
            rm->SubCaps[1] = rm->SubCaps[0];
            rm->Flags = D3D12DDI_ROW_MAJOR_LAYOUT_FLAG_NONE;
            return S_OK;
        }
        memset(p->pData, 0, p->DataSize);
        if (p->DataSize >= sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001)) {
            auto* tl = static_cast<D3D12DDI_TEXTURE_LAYOUT_CAPS_0001*>(p->pData);
            tl->DeviceDependentLayoutCount = 0;
            tl->DeviceDependentSwizzleCount = 0;
            tl->Supports64KStandardSwizzle = FALSE;
            tl->SupportsRowMajorTexture = TRUE;
        } else if (p->DataSize >= sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS)) {
            auto* tl = static_cast<D3D12DDI_TEXTURE_LAYOUT_CAPS*>(p->pData);
            tl->DeviceDependentLayoutCount = 0;
            tl->DeviceDependentSwizzleCount = 0;
            tl->Supports64KStandardSwizzle = FALSE;
        }
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT:
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1:
    case D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT:
    case D3D12DDICAPS_TYPE_SWIZZLE_PATTERN:
    case D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN:
        if (p->pData && p->DataSize) memset(p->pData, 0, p->DataSize);
        return S_OK;
    case D3D12DDICAPS_TYPE_SHADER: {
        if (!p->pData) return E_INVALIDARG;
        memset(p->pData, 0, p->DataSize);
        if (p->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0015)) {
            auto* s = static_cast<D3D12DDI_SHADER_CAPS_0015*>(p->pData);
            s->MinPrecision = D3D12DDI_SHADER_MIN_PRECISION_NONE;
            s->DoubleOps = FALSE;
            s->ShaderSpecifiedStencilRef = FALSE;
            s->TypedUAVLoadAdditionalFormats = caps.typedUavLoadAdditionalFormats ? TRUE : FALSE;
            s->ROVs = FALSE;
            s->WaveOps = TRUE;
            s->WaveLaneCountMin = 64;
            s->WaveLaneCountMax = 128;
            s->TotalLaneCount = 512;
            s->Int64Ops = caps.int64Ops ? TRUE : FALSE;
            return S_OK;
        }
        if (p->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0012)) {
            auto* s = static_cast<D3D12DDI_SHADER_CAPS_0012*>(p->pData);
            s->MinPrecision = D3D12DDI_SHADER_MIN_PRECISION_NONE;
            s->Doubles = FALSE;
            s->ShaderSpecifiedStencilRef = FALSE;
            s->TypedUAVLoadAdditionalFormats = caps.typedUavLoadAdditionalFormats ? TRUE : FALSE;
            s->ROVs = FALSE;
            s->WaveOps = FALSE;
            s->WaveLaneCountMin = 0;
            s->WaveLaneCountMax = 0;
            s->TotalLaneCount = 0;
            return S_OK;
        }
        if (p->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0003)) {
            auto* s = static_cast<D3D12DDI_SHADER_CAPS_0003*>(p->pData);
            s->MinPrecision = D3D12DDI_SHADER_MIN_PRECISION_NONE;
            s->Doubles = FALSE;
            return S_OK;
        }
        return E_INVALIDARG;
    }
    case D3D12DDICAPS_TYPE_0011_SHADER_MODELS: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011)) return E_INVALIDARG;
        auto* sm = static_cast<D3D12DDI_D3D12_SHADER_MODELS_DATA_0011*>(p->pData);
        if (!sm->pNumShaderModelsSupported) return E_INVALIDARG;
        static const D3D12DDI_SHADER_MODEL c_Models[] = {
            D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
            D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
        };
        constexpr UINT c_Count = (UINT)(sizeof(c_Models) / sizeof(c_Models[0]));
        if (sm->pShaderModelsSupported) {
            if (*sm->pNumShaderModelsSupported < c_Count) {
                *sm->pNumShaderModelsSupported = c_Count;
                return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
            }
            for (UINT i = 0; i < c_Count; ++i) sm->pShaderModelsSupported[i] = c_Models[i];
        }
        *sm->pNumShaderModelsSupported = c_Count;
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_ARCHITECTURE_INFO: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDI_ARCHITECTURE_INFO_DATA)) return E_INVALIDARG;
        static_cast<D3D12DDI_ARCHITECTURE_INFO_DATA*>(p->pData)->TileBasedDeferredRenderer = TRUE;
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_D3D12_OPTIONS: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003)) return E_INVALIDARG;
        auto* o = static_cast<D3D12DDI_D3D12_OPTIONS_DATA_0003*>(p->pData);
        memset(p->pData, 0, p->DataSize);
        o->ResourceBindingTier = static_cast<D3D12DDI_RESOURCE_BINDING_TIER>(caps.resourceBindingTier);
        o->ConservativeRasterizationTier = D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
        o->TiledResourcesTier = static_cast<D3D12DDI_TILED_RESOURCES_TIER>(caps.tiledResourcesTier);
        o->CrossNodeSharingTier = D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
        o->VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation = FALSE;
        o->OutputMergerLogicOp = caps.outputMergerLogicOp ? TRUE : FALSE;
        o->ResourceHeapTier = D3D12DDI_RESOURCE_HEAP_TIER_2;
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_3DPIPELINESUPPORT: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDI_3DPIPELINELEVEL)) return E_INVALIDARG;
        *static_cast<D3D12DDI_3DPIPELINELEVEL*>(p->pData) = static_cast<D3D12DDI_3DPIPELINELEVEL>(caps.pipelineLevel);
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081)) return E_INVALIDARG;
        auto* ps = static_cast<D3D12DDI_3DPIPELINESUPPORT1_DATA_0081*>(p->pData);
        D3D12DDI_3DPIPELINELEVEL level = static_cast<D3D12DDI_3DPIPELINELEVEL>(caps.pipelineLevel);
        if (ps->HighestRuntimeSupportedFeatureLevel != 0 && level > ps->HighestRuntimeSupportedFeatureLevel) {
            level = ps->HighestRuntimeSupportedFeatureLevel;
        }
        ps->MaximumDriverSupportedFeatureLevel = level;
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_GPUVA_CAPS: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDI_GPUVA_CAPS_0004)) return E_INVALIDARG;
        static_cast<D3D12DDI_GPUVA_CAPS_0004*>(p->pData)->MaxGPUVirtualAddressBitsPerResource = 36u;
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS)) return E_INVALIDARG;
        *static_cast<D3D12DDI_COMMAND_QUEUE_FLAGS*>(p->pData) = D3D12DDI_COMMAND_QUEUE_FLAG_NONE;
        return S_OK;
    }
    case D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS: {
        if (!p->pData || p->DataSize < sizeof(D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050)) return E_INVALIDARG;
        static_cast<D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050*>(p->pData)->ComputeQueuesPer3DQueue = 0u;
        return S_OK;
    }
    default:
        EpiVk12LogVerbose("GetCaps unsupported type=%u size=%u -> E_NOTIMPL", (UINT)p->Type, p->DataSize);
        return E_NOTIMPL;
    }
}

extern "C" HRESULT APIENTRY OpenAdapter12(D3D12DDIARG_OPENADAPTER* p)
{
    if (!p || !p->pAdapterCallbacks || !p->pAdapterFuncs) return E_INVALIDARG;
    InterlockedExchange(&g_Vk12LogLevel, (LONG)EpiReadLogLevel(c_CfgPath));

    if (!IsProcessOptedInD3d12()) {
        EpiVk12LogVerbose("OpenAdapter12 skipped: process not in [umd] D3d12Apps");
        return E_FAIL;
    }

    auto* a = static_cast<EpiVk12Adapter*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(EpiVk12Adapter)));
    if (!a) return E_OUTOFMEMORY;
    a->magic = 0x32315645u;
    a->hRtAdapter = p->hRTAdapter;
    a->cb = p->pAdapterCallbacks;

    D3DDDICB_QUERYADAPTERINFO q = {};
    q.pPrivateDriverData = &a->info;
    q.PrivateDriverDataSize = sizeof(a->info);
    a->infoHr = a->cb->pfnQueryAdapterInfoCb(a->hRtAdapter.handle, &q);

    EpiVk12LogVerbose("OpenAdapter12 InfoHr=0x%08X Magic=0x%08X Wddm=0x%08X VidMem=%u",
                      (UINT)a->infoHr, a->info.Magic, a->info.WddmVersion, a->info.VidMemBytes);
    if (FAILED(a->infoHr) || a->info.Magic != EPI_VK12_INFO_MAGIC) {
        EpiVk12Log("OpenAdapter12 refused: not Epinephrine KMD (hr=0x%08X magic=0x%08X)", (UINT)a->infoHr, a->info.Magic);
        HeapFree(GetProcessHeap(), 0, a);
        return E_FAIL;
    }

    if (!EpiVk12ProbeGpu(&a->vkCaps)) {
        EpiVk12Log("OpenAdapter12 refused: Vulkan GPU self-test failed");
        HeapFree(GetProcessHeap(), 0, a);
        return E_FAIL;
    }
    a->caps = EpiVk12ComputeD3d12Caps(a->vkCaps);
    a->probeOk = 1;

    D3D12DDI_ADAPTERFUNCS f = {};
    f.pfnCalcPrivateDeviceSize = EpiVk12CalcPrivateDeviceSize;
    f.pfnCreateDevice          = EpiVk12CreateDevice;
    f.pfnCloseAdapter          = EpiVk12CloseAdapter;
    f.pfnGetSupportedVersions  = EpiVk12GetSupportedVersions;
    f.pfnGetCaps               = EpiVk12GetCaps;
    f.pfnGetOptionalDDITables  = EpiVk12GetOptionalDDITables;
    f.pfnFillDDITable          = EpiVk12FillDDITable;
    f.pfnDestroyDevice         = EpiVk12DestroyDevice;
    *p->pAdapterFuncs = f;
    p->hAdapter.pDrvPrivate = a;
    EpiVk12LogVerbose("OpenAdapter12 S_OK (DDI 0022, FL %s, BindTier=%u, TiledTier=%u, TypedUavLoad=%d, sparseBuf=%d, sparseImg2D=%d[feat=%d,probe=%d], nullDesc=%d, SM 6.0)",
                      a->caps.pipelineLevel >= EPI_VK12_3DPIPELINELEVEL_12_0 ? "12_0" : "11_0",
                      a->caps.resourceBindingTier, a->caps.tiledResourcesTier,
                      (int)a->caps.typedUavLoadAdditionalFormats,
                      (int)a->vkCaps.hasSparseResidencyBuffer,
                      (int)a->vkCaps.HasSparseImage2D(),
                      (int)a->vkCaps.hasSparseResidencyImage2DFeature,
                      (int)a->vkCaps.hasSparseResidencyImage2DProbed,
                      (int)a->vkCaps.hasNullDescriptor);
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(hInst);
    return TRUE;
}
