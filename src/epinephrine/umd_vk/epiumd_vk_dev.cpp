// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - WDDM 2.0 device: creation, capabilities, function tables.
//
// D3D11 calls are recorded into one Vulkan command buffer. It is submitted, and waited for, at Flush, Present, when the
// CPU needs a result, and when some kind of transient memory is used up. The parts are in separate files:
//   epiumd_vk_cmd.inc    command buffer, barriers, deferred destruction, device loss
//   epiumd_vk_mem.inc    buffers, images, surfaces of the kernel driver, uploads
//   epiumd_vk_query.inc  queries and predication
//   epiumd_vk_view.inc   views, render passes, clears
//   epiumd_vk_res.inc    resources, Map, copies
//   epiumd_vk_pipe.inc   shaders, state objects, pipelines, draws, dispatches
//   epiumd_vk_dxgi.inc   flush and present
//   epiumd_vk_cache.h    pipeline cache on disk

#include "epiumd_vk_dev.h"

#include <algorithm>
#include <iterator>
#include <new>
#include <stddef.h>
#include <stdio.h>

namespace {

// What EpiVkGpuUsable found out in this process, see EpiVkProbeResult
SRWLOCK g_ProbeLock = SRWLOCK_INIT;
volatile LONG g_ProbeState = 0;
EpiVkAdapterCaps g_ProbeCaps = {};

inline EpiVkDevice* Dev(D3D10DDI_HDEVICE h) { return static_cast<EpiVkDevice*>(h.pDrvPrivate); }
inline EpiVkDevice* DevX(DXGI_DDI_HDEVICE h) { return reinterpret_cast<EpiVkDevice*>(h); }
inline EpiVkResource* Res(D3D10DDI_HRESOURCE h) { return static_cast<EpiVkResource*>(h.pDrvPrivate); }
inline EpiVkResource* ResX(DXGI_DDI_HRESOURCE h) { return reinterpret_cast<EpiVkResource*>(h); }

// For DDI slots without an implementation
SIZE_T APIENTRY EpiVkStubSize() { return 64; }
void APIENTRY EpiVkStubVoid() {}
HRESULT APIENTRY EpiVkStubOk() { return S_OK; }
HRESULT APIENTRY EpiVkStubNotImpl() { return E_NOTIMPL; }

VkSampleCountFlags SampleCounts(EpiVkDevice* d, DXGI_FORMAT fmt);
static bool InitTiledImageLayout(EpiVkDevice* d, EpiVkResource* r);
static bool CreateTilePool(EpiVkDevice* d, EpiVkResource* r);
static bool CreateTiledBuffer(EpiVkDevice* d, EpiVkResource* r);
static void ReleaseTiledResource(EpiVkDevice* d, EpiVkResource* r);

template <typename Table, typename Fn> void FillTable(Table* t, Fn stub)
{
    void** slots = reinterpret_cast<void**>(t);
    for (size_t i = 0; i < sizeof(*t) / sizeof(void*); ++i) slots[i] = reinterpret_cast<void*>(stub);
}

#include "epiumd_vk_cmd.inc"
#include "epiumd_vk_mem.inc"
#include "epiumd_vk_query.inc"
#include "epiumd_vk_view.inc"
#include "epiumd_vk_res.inc"
#include "epiumd_vk_tiled.inc"
#include "epiumd_vk_pipe.inc"
#include "epiumd_vk_dxgi.inc"
#include "epiumd_vk_video.inc"

// ---- Vulkan device ----

HMODULE g_IcdMod = nullptr;

bool LoadVulkanFuncs(EpiVkFuncs& f)
{
    HMODULE icd = static_cast<HMODULE>(InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_IcdMod), nullptr, nullptr));
    if (!icd) {
        HMODULE loaded = LoadLibraryExW(L"vulkan_freedreno.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loaded) loaded = LoadLibraryW(L"C:\\epinephrine\\turnip\\vulkan_freedreno.dll");
        if (!loaded) {
            EpiVkLog("LoadLibrary(vulkan_freedreno.dll) failed err=%lu", GetLastError());
            return false;
        }
        HMODULE prev = static_cast<HMODULE>(InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_IcdMod), loaded, nullptr));
        if (prev) { FreeLibrary(loaded); icd = prev; }
        else { icd = loaded; }
    }
    f.hMod = icd;
    f.pfnGipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(icd, "vk_icdGetInstanceProcAddr"));
    if (!f.pfnGipa) {
        EpiVkLog("vk_icdGetInstanceProcAddr missing");
        return false;
    }
    f.CreateInstance = reinterpret_cast<PFN_vkCreateInstance>(f.pfnGipa(VK_NULL_HANDLE, "vkCreateInstance"));
    return f.CreateInstance != nullptr;
}

bool HasExtension(const std::vector<VkExtensionProperties>& list, const char* name)
{
    return std::any_of(list.begin(), list.end(), [name](const VkExtensionProperties& e) { return strcmp(e.extensionName, name) == 0; });
}

struct EpiVkFeatureChain {
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    VkPhysicalDeviceVulkan11Features f11 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceRobustness2FeaturesEXT robust = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT };
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT divisor = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT };
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT };
    VkPhysicalDeviceMultisampledRenderToSingleSampledFeaturesEXT msrtss = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_FEATURES_EXT
    };
    std::vector<const char*> extensions;

    // Links the structures of the extensions that exist.
    void Link(const std::vector<VkExtensionProperties>& avail)
    {
        extensions.clear();
        void** next = &f2.pNext;
        const auto add = [&next](auto& s) { s.pNext = nullptr; *next = &s; next = &s.pNext; };
        add(f11);
        add(f12);
        add(f13);
        const auto ext = [&](const char* name, auto& s) {
            if (!HasExtension(avail, name)) return;
            extensions.push_back(name);
            add(s);
        };
        ext(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, robust);
        ext(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME, xfb);
        ext(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME, divisor);
        ext(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME, border);
        ext(VK_EXT_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_EXTENSION_NAME, msrtss);
        if (HasExtension(avail, VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME)) extensions.push_back(VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME);
    }
};

// Of what the device supports, enables what D3D11 or the generated shaders use. False when something essential is missing.
bool SelectFeatures(EpiVkDevice* d, const std::vector<VkExtensionProperties>& avail, EpiVkFeatureChain& on)
{
    EpiVkFeatureChain has;
    has.Link(avail);
    d->vk.GetPhysicalDeviceFeatures2(d->physDev, &has.f2);

    const char* missing = nullptr;
#define NEED(group, name) do { on.group.name = VK_TRUE; if (!has.group.name) missing = #name; } while (0)
#define WANT(group, name) on.group.name = has.group.name
    NEED(f13, dynamicRendering);
    NEED(f13, synchronization2);
    NEED(f13, maintenance4);
    NEED(f13, shaderDemoteToHelperInvocation);
    NEED(f13, shaderTerminateInvocation);
    NEED(f13, shaderZeroInitializeWorkgroupMemory);
    NEED(f12, vulkanMemoryModel);
    NEED(f12, hostQueryReset);
    NEED(f12, scalarBlockLayout);
    NEED(f12, uniformBufferStandardLayout);
    NEED(f12, samplerMirrorClampToEdge);
    NEED(f11, shaderDrawParameters);
    NEED(robust, nullDescriptor);
    NEED(robust, robustBufferAccess2);
    NEED(robust, robustImageAccess2);
    NEED(f2, features.robustBufferAccess);
    NEED(f2, features.shaderStorageImageReadWithoutFormat);
    NEED(f2, features.shaderStorageImageWriteWithoutFormat);
    NEED(f2, features.fragmentStoresAndAtomics);
    NEED(f2, features.vertexPipelineStoresAndAtomics);
    NEED(f2, features.independentBlend);
    WANT(f13, robustImageAccess);
    WANT(f12, shaderOutputViewportIndex);
    WANT(f12, shaderOutputLayer);
    WANT(f12, drawIndirectCount);
    WANT(f12, samplerFilterMinmax);
    WANT(f2, features.sparseBinding);
    WANT(f2, features.sparseResidencyBuffer);
    WANT(f2, features.sparseResidencyImage2D);
    WANT(f2, features.sparseResidencyAliased);
    WANT(f2, features.shaderResourceResidency);
    WANT(f2, features.shaderResourceMinLod);
    WANT(f2, features.fullDrawIndexUint32);
    WANT(f2, features.geometryShader);
    WANT(f2, features.tessellationShader);
    WANT(f2, features.multiViewport);
    WANT(f2, features.sampleRateShading);
    WANT(f2, features.occlusionQueryPrecise);
    WANT(f2, features.pipelineStatisticsQuery);
    WANT(f2, features.depthBiasClamp);
    WANT(f2, features.dualSrcBlend);
    WANT(f2, features.samplerAnisotropy);
    WANT(f2, features.depthClamp);
    WANT(f2, features.fillModeNonSolid);
    WANT(f2, features.imageCubeArray);
    WANT(f2, features.logicOp);
    WANT(f2, features.shaderClipDistance);
    WANT(f2, features.shaderCullDistance);
    WANT(f2, features.shaderImageGatherExtended);
    WANT(f2, features.shaderStorageImageExtendedFormats);
    WANT(f2, features.drawIndirectFirstInstance);
    WANT(f2, features.textureCompressionBC);
    WANT(xfb, transformFeedback);
    WANT(xfb, geometryStreams);
    WANT(divisor, vertexAttributeInstanceRateDivisor);
    WANT(divisor, vertexAttributeInstanceRateZeroDivisor);
    WANT(border, customBorderColors);
    WANT(border, customBorderColorWithoutFormat);
    WANT(msrtss, multisampledRenderToSingleSampled);
#undef NEED
#undef WANT
    if (missing) {
        EpiVkLog("Vulkan feature %s is missing", missing);
        return false;
    }
    d->feats = on.f2.features;
    d->hasXfb = on.xfb.transformFeedback != VK_FALSE;
    d->hasDivisor = on.divisor.vertexAttributeInstanceRateDivisor && on.divisor.vertexAttributeInstanceRateZeroDivisor;
    d->hasCustomBorder = on.border.customBorderColors && on.border.customBorderColorWithoutFormat;
    d->hasMsrtss = on.msrtss.multisampledRenderToSingleSampled != VK_FALSE;
    d->hasSamplerFilterMinmax = on.f12.samplerFilterMinmax != VK_FALSE;
    d->hasSparseBinding = on.f2.features.sparseBinding != VK_FALSE;
    d->hasSparseResidencyBuffer = on.f2.features.sparseResidencyBuffer != VK_FALSE;
    d->hasSparseResidencyImage2DFeature = on.f2.features.sparseResidencyImage2D != VK_FALSE;
    d->hasSparseResidencyImage2D = d->hasSparseResidencyImage2DFeature;
    d->hasSparseResidencyAliased = on.f2.features.sparseResidencyAliased != VK_FALSE;
    d->hasShaderResourceResidency = on.f2.features.shaderResourceResidency != VK_FALSE;
    d->hasShaderResourceMinLod = on.f2.features.shaderResourceMinLod != VK_FALSE;
    d->hasSparseResidency = d->hasSparseBinding && d->hasSparseResidencyBuffer && d->hasSparseResidencyImage2D;
    return true;
}

void ReadProperties(EpiVkDevice* d, char (&name)[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE])
{
    VkPhysicalDeviceVulkan12Properties p12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    p2.pNext = &p12;
    d->vk.GetPhysicalDeviceProperties2(d->physDev, &p2);
    d->limits = p2.properties.limits;
    memcpy(name, p2.properties.deviceName, sizeof(name));
    EpiVkCacheId& id = d->pipeStore.id;
    id.vendorID = p2.properties.vendorID;
    id.deviceID = p2.properties.deviceID;
    id.driverVersion = p2.properties.driverVersion;
    memcpy(id.uuid, p2.properties.pipelineCacheUUID, sizeof(id.uuid));
    const uint8_t* const pe = reinterpret_cast<const uint8_t*>(d->vk.hMod);
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(pe + reinterpret_cast<const IMAGE_DOS_HEADER*>(pe)->e_lfanew);
    id.icdStamp = nt->FileHeader.TimeDateStamp;
    id.icdBytes = nt->OptionalHeader.SizeOfImage;
    EpiVkShaderCaps& c = d->shaderCaps;
    c.ssboAlign = (uint32_t)std::max<VkDeviceSize>(4u, d->limits.minStorageBufferOffsetAlignment);
    c.maxTessFactor = (float)d->limits.maxTessellationGenerationLevel;
    c.independentDenorms = p12.denormBehaviorIndependence != VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE;
    c.denormFlush32 = p12.shaderDenormFlushToZeroFloat32;
    c.denormPreserve32 = p12.shaderDenormPreserveFloat32;
    c.rte32 = p12.shaderRoundingModeRTEFloat32;
    c.rtz32 = p12.shaderRoundingModeRTZFloat32;
    c.szInfNan32 = p12.shaderSignedZeroInfNanPreserveFloat32;
}

#define LOAD_INST(name) d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.pfnGipa(d->instance, "vk" #name)); if (!d->vk.name) missing = #name;
#define LOAD_DEV(name)  d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.GetDeviceProcAddr(d->dev, "vk" #name)); if (!d->vk.name) missing = #name;

bool CreateVulkanDevice(EpiVkDevice* d, char (&name)[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE])
{
    if (!LoadVulkanFuncs(d->vk)) return false;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "epiumd_vk";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &app;
    VkResult vr = d->vk.CreateInstance(&ici, nullptr, &d->instance);
    if (vr != VK_SUCCESS) { EpiVkLog("vkCreateInstance -> %d", (int)vr); return false; }

    const char* missing = nullptr;
    EPI_VK_INSTANCE_FUNCS(LOAD_INST)
    if (missing) { EpiVkLog("vk%s is missing", missing); return false; }

    uint32_t count = 1;
    vr = d->vk.EnumeratePhysicalDevices(d->instance, &count, &d->physDev);
    if ((vr != VK_SUCCESS && vr != VK_INCOMPLETE) || count == 0) {
        EpiVkLog("vkEnumeratePhysicalDevices -> %d count=%u", (int)vr, count);
        return false;
    }
    ReadProperties(d, name);
    d->vk.GetPhysicalDeviceMemoryProperties(d->physDev, &d->memProps);

    VkQueueFamilyProperties qf[8] = {};
    count = 8;
    d->vk.GetPhysicalDeviceQueueFamilyProperties(d->physDev, &count, qf);
    while (d->queueFamily + 1u < count && !(qf[d->queueFamily].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++d->queueFamily;
    const bool queueHasSparse = (d->queueFamily < count) && ((qf[d->queueFamily].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) != 0u);

    std::vector<VkExtensionProperties> avail;
    count = 0;
    d->vk.EnumerateDeviceExtensionProperties(d->physDev, nullptr, &count, nullptr);
    avail.resize(count);
    d->vk.EnumerateDeviceExtensionProperties(d->physDev, nullptr, &count, avail.data());
    EpiVkFeatureChain on;
    if (!SelectFeatures(d, avail, on)) return false;
    d->hasSparseQueue = queueHasSparse;
    if (!queueHasSparse) {
        on.f2.features.sparseBinding = VK_FALSE;
        on.f2.features.sparseResidencyBuffer = VK_FALSE;
        on.f2.features.sparseResidencyImage2D = VK_FALSE;
        on.f2.features.sparseResidencyAliased = VK_FALSE;
        on.f2.features.shaderResourceResidency = VK_FALSE;
        d->feats = on.f2.features;
        d->hasSparseBinding = false;
        d->hasSparseResidencyBuffer = false;
        d->hasSparseResidencyImage2DFeature = false;
        d->hasSparseResidencyImage2D = false;
        d->hasSparseResidencyAliased = false;
        d->hasShaderResourceResidency = false;
        d->hasSparseResidency = false;
    }
    on.Link(avail);

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = d->queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.pNext = &on.f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (uint32_t)on.extensions.size();
    dci.ppEnabledExtensionNames = on.extensions.data();
    vr = d->vk.CreateDevice(d->physDev, &dci, nullptr, &d->dev);
    if (vr != VK_SUCCESS) { d->dev = VK_NULL_HANDLE; EpiVkLog("vkCreateDevice -> %d", (int)vr); return false; }

    EPI_VK_DESTROY_FUNCS(LOAD_DEV)
    EPI_VK_DEVICE_FUNCS(LOAD_DEV)
    if (d->hasXfb) { EPI_VK_XFB_FUNCS(LOAD_DEV) }
    if (missing) { EpiVkLog("vk%s is missing", missing); return false; }
    d->vk.GetDeviceQueue(d->dev, d->queueFamily, 0, &d->queue);

    // Live-probe 2D sparse residency image creation when PRR sparse buffer/aliasing + sparse queue are present
    // but the Vulkan driver conservatively left sparseResidencyImage2D=0 (e.g. Turnip a6xx UBWC mutable gate).
    // Keep TILE6_3 safe: do NOT set bare MUTABLE_FORMAT_BIT without a non-swapped format list.
    bool sparseImg2DProbed = false;
    if (d->hasSparseBinding && d->hasSparseResidencyBuffer && d->hasSparseResidencyAliased &&
        d->hasSparseQueue && !d->hasSparseResidencyImage2DFeature) {
        VkImage testImg = VK_NULL_HANDLE;
        VkImageCreateInfo tci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        tci.flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                    VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                    VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
        tci.imageType = VK_IMAGE_TYPE_2D;
        tci.format = VK_FORMAT_R8G8B8A8_UNORM;
        tci.extent = { 256u, 256u, 1u };
        tci.mipLevels = 1u;
        tci.arrayLayers = 1u;
        tci.samples = VK_SAMPLE_COUNT_1_BIT;
        tci.tiling = VK_IMAGE_TILING_OPTIMAL;
        tci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        tci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        tci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (d->vk.CreateImage(d->dev, &tci, nullptr, &testImg) == VK_SUCCESS && testImg != VK_NULL_HANDLE) {
            uint32_t rc = 0;
            d->vk.GetImageSparseMemoryRequirements(d->dev, testImg, &rc, nullptr);
            if (rc > 0u) {
                VkSparseImageMemoryRequirements sreq = {};
                uint32_t one = 1u;
                d->vk.GetImageSparseMemoryRequirements(d->dev, testImg, &one, &sreq);
                if (sreq.formatProperties.imageGranularity.width > 0u &&
                    sreq.formatProperties.imageGranularity.height > 0u) {
                    sparseImg2DProbed = true;
                }
            }
            d->vk.DestroyImage(d->dev, testImg, nullptr);
        }
    }
    d->hasSparseResidencyImage2DProbed = sparseImg2DProbed;
    d->hasSparseResidencyImage2D = d->hasSparseResidencyImage2DFeature || d->hasSparseResidencyImage2DProbed;
    d->hasSparseResidency = d->hasSparseBinding && d->hasSparseResidencyBuffer &&
                            d->hasSparseResidencyImage2D && d->hasSparseQueue;

    d->probeCaps = {};
    d->probeCaps.gpuUsable = true;
    d->probeCaps.hasLogicOp = d->feats.logicOp != VK_FALSE;
    d->probeCaps.hasVertexPipelineStoresAndAtomics = d->feats.vertexPipelineStoresAndAtomics != VK_FALSE;
    d->probeCaps.hasStorageImageReadWithoutFormat = d->feats.shaderStorageImageReadWithoutFormat != VK_FALSE;
    d->probeCaps.hasStorageImageWriteWithoutFormat = d->feats.shaderStorageImageWriteWithoutFormat != VK_FALSE;
    d->probeCaps.hasSparseBinding = d->hasSparseBinding;
    d->probeCaps.hasSparseResidencyBuffer = d->hasSparseResidencyBuffer;
    d->probeCaps.hasSparseResidencyImage2DFeature = d->hasSparseResidencyImage2DFeature;
    d->probeCaps.hasSparseResidencyImage2DProbed = d->hasSparseResidencyImage2DProbed;
    d->probeCaps.hasSparseResidencyImage2D = d->hasSparseResidencyImage2D;
    d->probeCaps.hasSparseResidencyAliased = d->hasSparseResidencyAliased;
    d->probeCaps.hasSparseQueue = d->hasSparseQueue;
    d->probeCaps.hasShaderResourceResidency = d->hasShaderResourceResidency;
    d->probeCaps.hasShaderResourceMinLod = d->hasShaderResourceMinLod;
    d->probeCaps.hasSparseResidency = d->hasSparseResidency;
    d->probeCaps.hasSamplerFilterMinmax = d->hasSamplerFilterMinmax;
    d->d3dCaps = EpiVkComputeD3d11Caps(d->probeCaps);

    // Without the last two there is only a cache in memory.
    EpiVkCacheStore& pc = d->pipeStore;
    pc.dev = d->dev;
    pc.log = &EpiVkLog;
    const auto load = [d](const char* fn) { return d->vk.GetDeviceProcAddr(d->dev, fn); };
    pc.vk.Create = reinterpret_cast<PFN_vkCreatePipelineCache>(load("vkCreatePipelineCache"));
    pc.vk.Destroy = reinterpret_cast<PFN_vkDestroyPipelineCache>(load("vkDestroyPipelineCache"));
    pc.vk.GetData = reinterpret_cast<PFN_vkGetPipelineCacheData>(load("vkGetPipelineCacheData"));
    pc.vk.Merge = reinterpret_cast<PFN_vkMergePipelineCaches>(load("vkMergePipelineCaches"));
    if (!pc.vk.Create || !pc.vk.Destroy) { EpiVkLog("vkCreatePipelineCache is missing"); return false; }
    return true;
}

// Objects that every device needs. `probeOnly` allocates a single minimal slot + 4 KiB ring for EpiVkGpuUsable.
bool CreateDeviceObjects(EpiVkDevice* d, bool probeOnly)
{
    const uint32_t numSlots = probeOnly ? 1u : EPI_VK_SLOTS;
    const uint64_t slotRing = probeOnly ? EPI_VK_PROBE_RING_SIZE : EPI_VK_SLOT_RING_SIZE;
    const uint64_t totalRing = slotRing * numSlots;

    VkCommandPoolCreateInfo cp = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cp.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    cp.queueFamilyIndex = d->queueFamily;
    const VkFenceCreateInfo fc = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    for (uint32_t i = 0; i < numSlots; ++i) {
        EpiVkFrameSlot& s = d->slots[i];
        if (d->vk.CreateCommandPool(d->dev, &cp, nullptr, &s.cmdPool) != VK_SUCCESS) return false;
        d->slotCount = i + 1u;   // track immediately so VkDestroyDevice cleans up on partial failure
        VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ca.commandPool = s.cmdPool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        if (d->vk.AllocateCommandBuffers(d->dev, &ca, &s.cmd) != VK_SUCCESS) return false;
        if (d->vk.CreateFence(d->dev, &fc, nullptr, &s.fence) != VK_SUCCESS) return false;
        s.ringBase = (uint64_t)i * slotRing;
        s.ringSize = slotRing;
        s.ringPos = 0;
    }
    d->curSlot = 0;
    d->cmd = d->slots[0].cmd;

    if (!CreateSlab(d, &d->ring, totalRing, 1, /*forceDedicated=*/probeOnly)) return false;
    d->ringSize = totalRing;
    if (probeOnly) return true;

    WCHAR exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH - 1);
    if (!d->pipeStore.Open(exe, EpiVkCacheEnabled())) return false;

    VkQueryPoolCreateInfo qp = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    qp.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qp.queryCount = EPI_VK_TIMESTAMPS;
    if (d->vk.CreateQueryPool(d->dev, &qp, nullptr, &d->timestampPool) != VK_SUCCESS) return false;
    d->vk.ResetQueryPool(d->dev, d->timestampPool, 0, EPI_VK_TIMESTAMPS);

    // What D3D uses when no sampler is bound
    VkSamplerCreateInfo sc = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sc.magFilter = sc.minFilter = VK_FILTER_LINEAR;
    sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxLod = VK_LOD_CLAMP_NONE;
    if (d->vk.CreateSampler(d->dev, &sc, nullptr, &d->defaultSampler) != VK_SUCCESS) return false;

    const uint64_t counterBytes = (uint64_t)EPI_VK_COUNTERS * EPI_VK_COUNTER_STRIDE;
    if (!CreateSlab(d, &d->counters, counterBytes, 1)) return false;
    memset(d->counters.map, 0, (size_t)counterBytes);

    d->sparseMemTypeIndex = FindMemType(d->memProps, ~0u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (d->hasSparseBinding) {
        VkBufferCreateInfo sb = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        sb.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT;
        sb.size = EPI_VK_TILE_BYTES;
        sb.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        sb.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer probeBuf = VK_NULL_HANDLE;
        if (d->vk.CreateBuffer(d->dev, &sb, nullptr, &probeBuf) == VK_SUCCESS && probeBuf != VK_NULL_HANDLE) {
            VkMemoryRequirements mr = {};
            d->vk.GetBufferMemoryRequirements(d->dev, probeBuf, &mr);
            d->sparseMemTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            d->vk.DestroyBuffer(d->dev, probeBuf, nullptr);
        }
    }
    return true;
}

// Lets the GPU write a value that is new for this device. The KMD completes fences even when it cannot run anything
// (GMU not started yet, or stopped after an error), so a completed fence alone does not prove that the GPU works.
bool TestGpu(EpiVkDevice* d)
{
    const uint32_t magic = (uint32_t)NowUs() ^ GetCurrentProcessId();
    uint64_t off = 0;
    volatile uint32_t* probe = reinterpret_cast<volatile uint32_t*>(RingAlloc(d, 64, 64, &off));
    if (!probe || !EnsureCmd(d)) return false;
    for (int i = 0; i < 16; ++i) probe[i] = ~magic;
    d->vk.CmdFillBuffer(d->cmd, d->ring.buf, off, 64, magic);
    SubmitAndWait(d, "self-test");
    if (d->deviceLost) return false;
    for (int i = 0; i < 16; ++i) {
        const uint32_t got = probe[i];
        if (got == magic) continue;
        EpiVkLog("GPU self-test failed: word %d is 0x%08X, not 0x%08X", i, got, magic);
        return false;
    }
    return true;
}

bool InitVulkanDevice(EpiVkDevice* d, bool probeOnly, bool runSelfTest)
{
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE] = {};
    if (!CreateVulkanDevice(d, name) || !CreateDeviceObjects(d, probeOnly) || (runSelfTest && !TestGpu(d))) return false;
    EpiVkLogVerbose("Vulkan ready: %s FL=%s xfb=%d divisor=%d border=%d msrtss=%d sparse=%d(buf=%d,img2d=%d[f:%d,p:%d],alias=%d,res=%d,minlod=%d) minmax=%d viewports=%d heap=%llu MB slots=%u",
             name, d->d3dCaps.supportsFl12_0 ? "12_0" : "11_1",
             (int)d->hasXfb, (int)d->hasDivisor, (int)d->hasCustomBorder, (int)d->hasMsrtss,
             (int)d->hasSparseBinding, (int)d->hasSparseResidencyBuffer, (int)d->hasSparseResidencyImage2D,
             (int)d->hasSparseResidencyImage2DFeature, (int)d->hasSparseResidencyImage2DProbed,
             (int)d->hasSparseResidencyAliased, (int)d->hasShaderResourceResidency, (int)d->hasShaderResourceMinLod,
             (int)d->hasSamplerFilterMinmax, (int)d->feats.multiViewport,
             (unsigned long long)(d->memProps.memoryHeaps[0].size >> 20), d->slotCount);
    return true;
}

void APIENTRY VkDestroyDevice(D3D10DDI_HDEVICE hDev)
{
    EpiVkDevice* d = Dev(hDev);
    if (!d) return;
    if (d->ready) {
        if (d->deviceLost) {
            EpiVkLog("DestroyDevice draws=%ld disp=%ld clears=%ld copies=%ld presents=%ld submits=%ld pipes=%ld (%u from cache) lost=1", d->cntDraws, d->cntDispatches,
                     d->cntClears, d->cntCopies, d->cntPresents, d->cntSubmits, d->cntPipelines, d->pipeStore.hits);
        } else {
            EpiVkLogVerbose("DestroyDevice draws=%ld disp=%ld clears=%ld copies=%ld presents=%ld submits=%ld pipes=%ld (%u from cache) memPool(sub=%llu ded=%llu chunks=%llu/%llu) lost=0",
                     d->cntDraws, d->cntDispatches, d->cntClears, d->cntCopies, d->cntPresents, d->cntSubmits, d->cntPipelines,
                     d->pipeStore.hits, (unsigned long long)d->memPool.statSubAllocs, (unsigned long long)d->memPool.statDedicatedAllocs,
                     (unsigned long long)d->memPool.statChunksCreated, (unsigned long long)d->memPool.statChunksFreed);
        }
        LogLatency(d);
    }
    d->pipeStore.Stop();
    if (d->dev && d->slotCount > 0) {
        if (!GpuIdle(d, EPI_VK_WAIT_NS)) EpiVkLog("DestroyDevice: the GPU did not finish, the Vulkan device is leaked");
        SubmitAndWait(d, "destroy device");
        if (!GpuIdle(d, EPI_VK_WAIT_NS)) EpiVkLog("DestroyDevice: the GPU did not finish, the Vulkan device is leaked");
        // A lost device never submits its last command buffer; nothing refers to these objects any more.
        d->cmdRecording = false;
        EmptyAllTrash(d);
        for (auto& kv : d->pipeCache) DiscardPipeline(d, kv.second);
        for (auto& kv : d->computeCache) DiscardPipeline(d, kv.second);
        d->pipeCache.clear();
        d->computeCache.clear();
        EpiVkVideoDestroy(d);
        StoreDiscard(d, d->bltStore);
        Discard(d, VK_OBJECT_TYPE_IMAGE, d->bltImg);
        DiscardSubAlloc(d, d->bltImgAlloc);
        DiscardSlab(d, d->ring, 0);
        DiscardSlab(d, d->counters, 0);
        DestroySubAllocator(d);
        for (EpiVkQueryClassState& q : d->qc) if (q.pool) d->vk.DestroyQueryPool(d->dev, q.pool, nullptr);
        if (d->timestampPool) d->vk.DestroyQueryPool(d->dev, d->timestampPool, nullptr);
        if (d->defaultSampler) d->vk.DestroySampler(d->dev, d->defaultSampler, nullptr);
        if (d->sparseFence) { d->vk.DestroyFence(d->dev, d->sparseFence, nullptr); d->sparseFence = VK_NULL_HANDLE; }
        if (!d->gpuPending) d->pipeStore.Destroy();
        for (uint32_t i = 0; i < d->slotCount; ++i) {
            EpiVkFrameSlot& s = d->slots[i];
            for (VkDescriptorPool p : s.descPools) d->vk.DestroyDescriptorPool(d->dev, p, nullptr);
            if (s.fence) d->vk.DestroyFence(d->dev, s.fence, nullptr);
            if (s.cmdPool) d->vk.DestroyCommandPool(d->dev, s.cmdPool, nullptr);
        }
    }
    if (d->dev && d->vk.DestroyDevice) d->vk.DestroyDevice(d->dev, nullptr);
    if (d->instance && d->vk.DestroyInstance) d->vk.DestroyInstance(d->instance, nullptr);

    if (d->hPagingQueue) {
        D3DDDI_DESTROYPAGINGQUEUE q = { d->hPagingQueue };
        (void)d->kt->pfnDestroyPagingQueueCb(d->hRtDevice.handle, &q);
    }
    if (d->hContext) {
        D3DDDICB_DESTROYCONTEXT c = { d->hContext };
        (void)d->kt->pfnDestroyContextCb(d->hRtDevice.handle, &c);
    }
    d->~EpiVkDevice();
}

// ---- Capabilities ----

// Sample counts of render targets and depth buffers with this format. The runtime refuses the whole device when a format
// that cannot be one of these claims any.
VkSampleCountFlags SampleCounts(EpiVkDevice* d, DXGI_FORMAT fmt)
{
    if (EpiVkIsNv12(fmt)) return 0u;
    const EpiVkFormatInfo f = EpiVkGetFormatInfo(fmt);
    if (f.vkFmt == VK_FORMAT_UNDEFINED || f.blockW != 1u || EpiVkIsDepthReadFormat(fmt)) return 0;
    const bool depth = (f.aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
    VkImageFormatProperties p = {};
    const VkResult vr = d->vk.GetPhysicalDeviceImageFormatProperties(d->physDev, f.vkFmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_SAMPLED_BIT | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), 0, &p);
    return vr == VK_SUCCESS ? p.sampleCounts : 0u;
}

void APIENTRY VkCheckFormatSupport(D3D10DDI_HDEVICE hDev, DXGI_FORMAT fmt, UINT* pSupport)
{
    EpiVkDevice* d = Dev(hDev);
    *pSupport = 0;
    if (EpiVkIsNv12(fmt)) {
        const VkFormatFeatureFlags yFf = FormatProps(d, VK_FORMAT_R8_UNORM).optimalTilingFeatures;
        const VkFormatFeatureFlags uvFf = FormatProps(d, VK_FORMAT_R8G8_UNORM).optimalTilingFeatures;
        if ((yFf & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && (uvFf & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
            // Do not advertise RENDERTARGET on NV12: epiumd_vk exposes dual-plane SRVs, decoder output,
            // and VideoProcessor input, while NV12 RTV/VPOV output targets are not implemented.
            *pSupport = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                        D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT |
                        D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT;
        }
        return;
    }
    const EpiVkFormatInfo f = EpiVkGetFormatInfo(fmt);
    if (f.vkFmt == VK_FORMAT_UNDEFINED) return;
    const VkFormatProperties p = FormatProps(d, f.vkFmt);
    const VkFormatFeatureFlags img = p.optimalTilingFeatures, buf = p.bufferFeatures;
    const bool depth = (f.aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
    UINT s = 0;
    if (img & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) s |= D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER;
    if (!depth && (img & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
        s |= D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET;
        if (img & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) s |= D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
        if (!f.isSrgb && EpiVkSupportsLogicOp(f.vkFmt) && d->feats.logicOp) s |= D3D11_1DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP;
    }
    const VkFormatFeatureFlags target = depth ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if (img & target) {
        const bool ms = (SampleCounts(d, fmt) & VK_SAMPLE_COUNT_4_BIT) != 0;
        if (ms) s |= D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
        if (ms || EpiVkIsDepthReadFormat(fmt)) s |= D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
    }
    if (buf & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) s |= D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
    if (buf & VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT) s |= D3D11_1DDI_FORMAT_SUPPORT_BUFFER;
    // A8 is stored in the red channel, where shaders cannot put it through a UAV.
    if (!f.isA8 && !f.isSrgb && !depth && !EpiVkIsTypelessFormat(fmt) &&
        ((img & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || (buf & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT))) {
        s |= D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES;
        if (EpiVkFormatSupportsTypedUavLoad(fmt, img, buf, d->feats.shaderStorageImageReadWithoutFormat != VK_FALSE)) {
            s |= D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS;
        }
    }
    if (d->hasSparseResidency && EpiVkFormatSupportsTiled(fmt)) {
        const bool imgOk = depth ? ((img & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0u)
                                 : ((img & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0u);
        if (imgOk) {
            VkImageFormatProperties sp = {};
            const VkImageUsageFlags spUsage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_SAMPLED_BIT);
            // When sparseResidencyImage2D was live-probed (Turnip a6xx gates GetPhysicalDeviceImageFormatProperties
            // with SPARSE_RESIDENCY_BIT on ubwc_all_formats_compatible), query standard optimal 2D support instead.
            const VkImageCreateFlags spFlags = d->hasSparseResidencyImage2DFeature
                ? (VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)
                : 0u;
            if (d->vk.GetPhysicalDeviceImageFormatProperties(d->physDev, f.vkFmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                             spUsage, spFlags, &sp) == VK_SUCCESS) {
                s |= D3DWDDM1_3DDI_FORMAT_SUPPORT_TILED;
            }
        }
    }
    *pSupport = s;
}

void APIENTRY VkCheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDev, DXGI_FORMAT fmt, UINT samples, UINT flags, UINT* pNum)
{
    EpiVkDevice* d = Dev(hDev);
    if (EpiVkIsNv12(fmt)) {
        *pNum = (flags == 0 && samples == 1u) ? 1u : 0u;
        return;
    }
    const EpiVkFormatInfo f = EpiVkGetFormatInfo(fmt);
    const bool known = f.vkFmt != VK_FORMAT_UNDEFINED;
    if (flags == D3DWDDM1_3DDI_CHECK_MULTISAMPLE_QUALITY_LEVELS_TILED_RESOURCE) {
        if (!d->hasSparseResidency || !known || f.blockW != 1u || !EpiVkFormatSupportsTiled(fmt)) { *pNum = 0u; return; }
        VkSampleCountFlags counts = 0u;
        if (d->hasSparseResidencyImage2DFeature) {
            const bool depth = (f.aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
            VkImageFormatProperties p = {};
            const VkResult vr = d->vk.GetPhysicalDeviceImageFormatProperties(
                d->physDev, f.vkFmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_SAMPLED_BIT | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
                VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT, &p);
            if (vr == VK_SUCCESS) counts = p.sampleCounts;
        } else {
            counts = SampleCounts(d, fmt);
        }
        const bool ok = (samples == 1u) || (samples <= 32u && (samples & (samples - 1u)) == 0 && (counts & samples) != 0);
        *pNum = ok ? 1u : 0u;
        return;
    }
    const bool ok = flags == 0 && known && (samples == 1u || (samples <= 32u && (samples & (samples - 1u)) == 0 &&
                                                               (SampleCounts(d, fmt) & samples) != 0));
    *pNum = ok ? 1u : 0u;
}

void APIENTRY VkCheckCounterInfo(D3D10DDI_HDEVICE, D3D10DDI_COUNTER_INFO* pInfo)
{
    // Advertise 0 device-dependent counters so CheckCounter is never called.
    static const D3D10DDI_COUNTER_INFO c_None = { (D3D10DDI_QUERY)0, 0, 0 };
    *pInfo = c_None;
}

void APIENTRY VkCheckDirectFlipSupport(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, D3D10DDI_HRESOURCE, UINT, BOOL* pSup) { *pSup = FALSE; }

// ---- Function tables ----

#define EPI_VK_STAGE_FUNCS(f, X, S) \
    f->pfn##X##SetShader = VkSetShader<EpiVkStage::S>; \
    f->pfn##X##SetShaderWithIfaces = VkSetShaderIfaces<EpiVkStage::S>; \
    f->pfn##X##SetConstantBuffers = VkSetConstantBuffers<EpiVkStage::S>; \
    f->pfn##X##SetShaderResources = VkSetShaderResources<EpiVkStage::S>; \
    f->pfn##X##SetSamplers = VkSetSamplers<EpiVkStage::S>

void FillDeviceFuncs(D3DWDDM2_0DDI_DEVICEFUNCS* f)
{
    FillTable(f, &EpiVkStubVoid);
    f->pfnCalcPrivateDeferredContextSize = reinterpret_cast<PFND3D11DDI_CALCPRIVATEDEFERREDCONTEXTSIZE>(&EpiVkStubSize);
    f->pfnCalcPrivateCommandListSize = reinterpret_cast<PFND3D11DDI_CALCPRIVATECOMMANDLISTSIZE>(&EpiVkStubSize);

    EPI_VK_STAGE_FUNCS(f, Vs, Vs);
    EPI_VK_STAGE_FUNCS(f, Ps, Ps);
    EPI_VK_STAGE_FUNCS(f, Gs, Gs);
    EPI_VK_STAGE_FUNCS(f, Hs, Hs);
    EPI_VK_STAGE_FUNCS(f, Ds, Ds);
    EPI_VK_STAGE_FUNCS(f, Cs, Cs);
    f->pfnCsSetUnorderedAccessViews = VkCsSetUavs;

    f->pfnIaSetInputLayout = VkIaSetInputLayout;
    f->pfnIaSetVertexBuffers = VkIaSetVertexBuffers;
    f->pfnIaSetIndexBuffer = VkIaSetIndexBuffer;
    f->pfnIaSetTopology = VkIaSetTopology;
    f->pfnSoSetTargets = VkSoSetTargets;
    f->pfnSetRenderTargets = VkSetRenderTargets;
    f->pfnSetBlendState = VkSetBlendState;
    f->pfnSetDepthStencilState = VkSetDepthStencilState;
    f->pfnSetRasterizerState = VkSetRasterizerState;
    f->pfnSetViewports = VkSetViewports;
    f->pfnSetScissorRects = VkSetScissorRects;
    f->pfnSetPredication = VkSetPredication;

    f->pfnClearRenderTargetView = VkClearRtv;
    f->pfnClearDepthStencilView = VkClearDsv;
    f->pfnClearUnorderedAccessViewUint = VkClearUavUint;
    f->pfnClearUnorderedAccessViewFloat = VkClearUavFloat;
    f->pfnClearView = VkClearView;
    f->pfnDraw = VkDraw;
    f->pfnDrawInstanced = VkDrawInstanced;
    f->pfnDrawIndexed = VkDrawIndexed;
    f->pfnDrawIndexedInstanced = VkDrawIndexedInstanced;
    f->pfnDrawAuto = VkDrawAuto;
    f->pfnDrawInstancedIndirect = VkDrawInstancedIndirect;
    f->pfnDrawIndexedInstancedIndirect = VkDrawIndexedInstancedIndirect;
    f->pfnDispatch = VkDispatch;
    f->pfnDispatchIndirect = VkDispatchIndirect;
    f->pfnFlush = VkFlush;

    f->pfnDefaultConstantBufferUpdateSubresourceUP = VkResourceUpdateSubresourceUP;
    f->pfnResourceUpdateSubresourceUP = VkResourceUpdateSubresourceUP;
    f->pfnResourceCopy = VkResourceCopy;
    f->pfnResourceConvert = VkResourceCopy;
    f->pfnResourceCopyRegion = VkResourceCopyRegion;
    f->pfnResourceConvertRegion = VkResourceCopyRegion;
    f->pfnResourceResolveSubresource = VkResourceResolveSubresource;
    f->pfnCopyStructureCount = VkCopyStructureCount;
    f->pfnGenMips = VkGenMips;
    f->pfnResourceMap = VkResourceMap;
    f->pfnResourceUnmap = VkResourceUnmap;
    f->pfnStagingResourceMap = VkResourceMap;
    f->pfnStagingResourceUnmap = VkResourceUnmap;
    f->pfnDynamicResourceMapDiscard = VkResourceMap;
    f->pfnDynamicResourceUnmap = VkResourceUnmap;
    f->pfnDynamicIABufferMapNoOverwrite = VkResourceMap;
    f->pfnDynamicIABufferMapDiscard = VkResourceMap;
    f->pfnDynamicIABufferUnmap = VkResourceUnmap;
    f->pfnDynamicConstantBufferMapDiscard = VkResourceMap;
    f->pfnDynamicConstantBufferMapNoOverwrite = VkResourceMap;
    f->pfnDynamicConstantBufferUnmap = VkResourceUnmap;
    f->pfnResourceIsStagingBusy = VkResourceIsStagingBusy;

    f->pfnCalcPrivateResourceSize = VkCalcPrivateResourceSize;
    f->pfnCalcPrivateOpenedResourceSize = VkCalcPrivateOpenedResourceSize;
    f->pfnCreateResource = VkCreateResource;
    f->pfnOpenResource = VkOpenResource;
    f->pfnDestroyResource = VkDestroyResource;
    f->pfnCalcPrivateShaderResourceViewSize = VkCalcPrivateSrvSize;
    f->pfnCreateShaderResourceView = VkCreateSrv;
    f->pfnDestroyShaderResourceView = VkDestroySrv;
    f->pfnCalcPrivateRenderTargetViewSize = VkCalcPrivateRtvSize;
    f->pfnCreateRenderTargetView = VkCreateRtv;
    f->pfnDestroyRenderTargetView = VkDestroyRtv;
    f->pfnCalcPrivateDepthStencilViewSize = VkCalcPrivateDsvSize;
    f->pfnCreateDepthStencilView = VkCreateDsv;
    f->pfnDestroyDepthStencilView = VkDestroyDsv;
    f->pfnCalcPrivateUnorderedAccessViewSize = VkCalcPrivateUavSize;
    f->pfnCreateUnorderedAccessView = VkCreateUav;
    f->pfnDestroyUnorderedAccessView = VkDestroyUav;

    f->pfnCalcPrivateElementLayoutSize = VkCalcPrivateIlSize;
    f->pfnCreateElementLayout = VkCreateIl;
    f->pfnDestroyElementLayout = VkDestroyIl;
    f->pfnCalcPrivateBlendStateSize = VkCalcPrivateBlendSize;
    f->pfnCreateBlendState = VkCreateBlend;
    f->pfnDestroyBlendState = VkDestroyBlend;
    f->pfnCalcPrivateDepthStencilStateSize = VkCalcPrivateDssSize;
    f->pfnCreateDepthStencilState = VkCreateDss;
    f->pfnDestroyDepthStencilState = VkDestroyDss;
    f->pfnCalcPrivateRasterizerStateSize = VkCalcPrivateRastSize;
    f->pfnCreateRasterizerState = VkCreateRast;
    f->pfnDestroyRasterizerState = VkDestroyRast;
    f->pfnCalcPrivateSamplerSize = VkCalcPrivateSamplerSize;
    f->pfnCreateSampler = VkCreateSampler;
    f->pfnDestroySampler = VkDestroySampler;

    f->pfnCalcPrivateShaderSize = VkCalcPrivateShaderSize;
    f->pfnCalcPrivateGeometryShaderWithStreamOutput = VkCalcPrivateGsSoSize;
    f->pfnCalcPrivateTessellationShaderSize = VkCalcPrivateTessShaderSize;
    f->pfnCreateVertexShader = VkCreateVs;
    f->pfnCreatePixelShader = VkCreatePs;
    f->pfnCreateGeometryShader = VkCreateGs;
    f->pfnCreateGeometryShaderWithStreamOutput = VkCreateGsSo;
    f->pfnCreateHullShader = VkCreateHs;
    f->pfnCreateDomainShader = VkCreateDs;
    f->pfnCreateComputeShader = VkCreateCs;
    f->pfnDestroyShader = VkDestroyShader;

    f->pfnCalcPrivateQuerySize = VkCalcPrivateQuerySize;
    f->pfnCreateQuery = VkCreateQuery;
    f->pfnDestroyQuery = VkDestroyQuery;
    f->pfnQueryBegin = VkQueryBegin;
    f->pfnQueryEnd = VkQueryEnd;
    f->pfnQueryGetData = VkQueryGetData;

    f->pfnCheckFormatSupport = VkCheckFormatSupport;
    f->pfnCheckMultisampleQualityLevels = VkCheckMultisampleQualityLevels;
    f->pfnCheckCounterInfo = VkCheckCounterInfo;
    f->pfnCheckDirectFlipSupport = VkCheckDirectFlipSupport;

    // WDDM 1.3 / D3D11.2 Tiled Resources Tier 1
    f->pfnUpdateTileMappings = VkUpdateTileMappings;
    f->pfnCopyTileMappings = VkCopyTileMappings;
    f->pfnCopyTiles = VkCopyTiles;
    f->pfnUpdateTiles = VkUpdateTiles;
    f->pfnTiledResourceBarrier = VkTiledResourceBarrier;
    f->pfnGetMipPacking = VkGetMipPacking;
    f->pfnResizeTilePool = VkResizeTilePool;

    f->pfnDestroyDevice = VkDestroyDevice;
}

// Overlays, gamma and custom durations stay E_NOTIMPL.
void FillDxgiFuncs(DXGI1_4_DDI_BASE_FUNCTIONS* f)
{
    FillTable(f, &EpiVkStubNotImpl);
    f->pfnPresent = VkDxgiPresent;
    f->pfnPresent1 = VkDxgiPresent1;
    f->pfnBlt = VkDxgiBlt;
    f->pfnBlt1 = VkDxgiBlt1;
    f->pfnSetDisplayMode = VkDxgiSetDisplayMode;
    f->pfnRotateResourceIdentities = VkDxgiRotate;
    f->pfnResolveSharedResource = VkDxgiResolveShared;
    f->pfnQueryResourceResidency = VkDxgiQueryResidency;
    f->pfnSetResourcePriority = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_SETRESOURCEPRIORITY*)>(&EpiVkStubOk);
    f->pfnOfferResources = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_OFFERRESOURCES*)>(&EpiVkStubOk);
    f->pfnReclaimResources = VkDxgiReclaimResources;
    f->pfnTrimResidencySet = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_TRIMRESIDENCYSET*)>(&EpiVkStubOk);
}

} // namespace

// Runs one job on a Vulkan device of its own. The answer is kept for the life of the process: the runtime opens the
// adapter more than once for one device, and all of them have to report the same caps. Losing a device clears a
// positive answer. `probeWord` receives the answer for EpiVkProbeForget and EpiVkProbeReject.
bool EpiVkGpuUsable(LONG* probeWord, EpiVkAdapterCaps* capsOut)
{
    AcquireSRWLockExclusive(&g_ProbeLock);
    LONG word = InterlockedCompareExchange(&g_ProbeState, 0, 0);
    if (EpiVkProbeResult(word) == 0) {
        const uint64_t t0 = NowUs();
        bool works = false;
        EpiVkAdapterCaps probedCaps = {};
        if (void* mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(EpiVkDevice))) {
            EpiVkDevice* d = new (mem) EpiVkDevice();
            works = InitVulkanDevice(d, /*probeOnly=*/true, /*runSelfTest=*/true);
            if (works) {
                probedCaps = d->probeCaps;
            }
            D3D10DDI_HDEVICE h = {};
            h.pDrvPrivate = d;
            VkDestroyDevice(h);
            HeapFree(GetProcessHeap(), 0, mem);
        }
        g_ProbeCaps = probedCaps;
        // Only this function replaces an unknown state, under the lock.
        word = EpiVkProbeNext(word, works ? 1 : 2);
        InterlockedExchange(&g_ProbeState, word);
        if (works) {
            const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(probedCaps);
            EpiVkLogVerbose("GPU probe: works (%llu us) FL=%s sparseRes=%d(feat=%d,probe=%d) tiledFlags=0x%X",
                            (unsigned long long)(NowUs() - t0), c.supportsFl12_0 ? "12_0" : "11_1",
                            (int)probedCaps.hasSparseResidency, (int)probedCaps.hasSparseResidencyImage2DFeature,
                            (int)probedCaps.hasSparseResidencyImage2DProbed, c.tiledResourcesSupportFlags);
        } else {
            EpiVkLog("GPU probe: not usable (%llu us)", (unsigned long long)(NowUs() - t0));
        }
    }
    if (capsOut) *capsOut = g_ProbeCaps;
    ReleaseSRWLockExclusive(&g_ProbeLock);
    *probeWord = word;
    return EpiVkProbeResult(word) == 1;
}

HRESULT EpiVkCreateDeviceImpl(EpiVkAdapter* a, D3D10DDIARG_CREATEDEVICE* p)
{
    if (p->Interface != D3DWDDM2_0_DDI_INTERFACE_VERSION) {
        EpiVkLog("CreateDevice unsupported Interface=0x%08X", p->Interface);
        return E_NOTIMPL;
    }
    EpiVkDevice* d = new (p->hDrvDevice.pDrvPrivate) EpiVkDevice();
    d->adapter = a;
    d->probeWord = a->ProbeWord;
    d->hRtDevice = p->hRTDevice;
    d->kt = p->pKTCallbacks;
    d->hRtCoreLayer = p->hRTCoreLayer;
    d->um = p->p11UMCallbacks;
    d->um20 = p->pWDDM2_0UMCallbacks;
    d->dxgi = p->DXGIBaseDDI.pDXGIBaseCallbacks;

    // Require both virtual context & paging queue on Epinephrine KMD
    D3DWDDM2_0DDICB_CREATECONTEXTVIRTUAL cc = {};
    cc.NodeOrdinal = 0;
    cc.EngineAffinity = 1;
    cc.ContextTypeFlags = D3DWDDM2_0DDI_CONTEXTTYPE_3D;
    const HRESULT hrCtx = d->um20->pfnCreateContextVirtualCb(d->hRtCoreLayer, &cc);
    if (SUCCEEDED(hrCtx)) d->hContext = cc.hContext;

    D3DDDICB_CREATEPAGINGQUEUE pq = {};
    pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    const HRESULT hrPq = d->kt->pfnCreatePagingQueueCb(d->hRtDevice.handle, &pq);
    if (SUCCEEDED(hrPq)) {
        d->hPagingQueue = pq.hPagingQueue;
        d->hPagingFence = pq.hSyncObject;
        d->pagingFenceCpu = static_cast<volatile uint64_t*>(pq.FenceValueCPUVirtualAddress);
    }

    // Skip the redundant GPU self-test only if the process probe is still live and matches this adapter's probeWord.
    const LONG curProbe = InterlockedCompareExchange(&g_ProbeState, 0, 0);
    const bool needSelfTest = (curProbe != d->probeWord) || (EpiVkProbeResult(curProbe) != 1);
    if (!d->hContext || !d->hPagingQueue || !InitVulkanDevice(d, /*probeOnly=*/false, needSelfTest)) {
        EpiVkLog("CreateDevice init failed (ctxHr=0x%08X pqHr=0x%08X)", (UINT)hrCtx, (UINT)hrPq);
        // The next OpenAdapter in this process falls straight back to WARP, even if a Vulkan-only probe would succeed.
        EpiVkProbeReject(&g_ProbeState, d->probeWord);
        VkDestroyDevice({ d });
        return E_FAIL;
    }

    FillDeviceFuncs(p->pWDDM2_0DeviceFuncs);
    FillDxgiFuncs(p->DXGIBaseDDI.pDXGIDDIBaseFunctions5);
    if (p->ppfnRetrieveSubObject) *p->ppfnRetrieveSubObject = VkRetrieveSubObject;
    d->ready = true;
    EpiVkLogVerbose("CreateDevice S_OK (Adreno Turnip WDDM 2.0, ctx=%p pq=0x%X)", d->hContext, d->hPagingQueue);
    return S_OK;
}
