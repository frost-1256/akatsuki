// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD (epiumd12_vk.dll) - Vulkan 1.3 device init, GPU probe, DDI table wiring.

#include "epiumd12_vk_dev.h"

#include <new>
#include <stdio.h>

namespace {

inline EpiVk12Device* Dev(D3D12DDI_HDEVICE h) { return static_cast<EpiVk12Device*>(h.pDrvPrivate); }

static void APIENTRY Vk12StubVoid() {}
static HRESULT APIENTRY Vk12StubOk() { return S_OK; }
static HRESULT APIENTRY Vk12StubNotImpl() { return E_NOTIMPL; }
static SIZE_T APIENTRY Vk12StubZeroSize() { return 0; }

template <typename Table, typename Fn>
static void FillTable(Table* t, Fn stub)
{
    void** slots = reinterpret_cast<void**>(t);
    for (size_t i = 0; i < sizeof(*t) / sizeof(void*); ++i) slots[i] = reinterpret_cast<void*>(stub);
}

#include "epiumd12_vk_res.inc"
#include "epiumd12_vk_pipe.inc"
#include "epiumd12_vk_cmd.inc"
#include "epiumd12_vk_dxgi.inc"

// ---- Vulkan 1.3 ICD direct loader (zero vulkan-1.dll dependency) ----

static HMODULE g_IcdMod = nullptr;
static SRWLOCK g_ProbeLock = SRWLOCK_INIT;
static volatile LONG g_ProbeState = 0; // 0 = unknown, 1 = usable, 2 = failed
static EpiVk12VkProbeCaps g_ProbeCaps = {};

static bool LoadVulkan13Funcs(EpiVk12Funcs& f)
{
    HMODULE icd = static_cast<HMODULE>(InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_IcdMod), nullptr, nullptr));
    if (!icd) {
        HMODULE loaded = LoadLibraryExW(L"vulkan_freedreno.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loaded) loaded = LoadLibraryW(L"C:\\epinephrine\\turnip\\vulkan_freedreno.dll");
        if (!loaded) {
            EpiVk12Log("LoadLibrary(vulkan_freedreno.dll) failed err=%lu", GetLastError());
            return false;
        }
        HMODULE prev = static_cast<HMODULE>(InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_IcdMod), loaded, nullptr));
        if (prev) { FreeLibrary(loaded); icd = prev; }
        else { icd = loaded; }
    }
    f.hMod = icd;
    f.pfnGipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(icd, "vk_icdGetInstanceProcAddr"));
    if (!f.pfnGipa) {
        EpiVk12Log("vk_icdGetInstanceProcAddr missing");
        return false;
    }
    f.CreateInstance = reinterpret_cast<PFN_vkCreateInstance>(f.pfnGipa(VK_NULL_HANDLE, "vkCreateInstance"));
    return f.CreateInstance != nullptr;
}

#define LOAD_INST(name) d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.pfnGipa(d->instance, "vk" #name)); if (!d->vk.name) missing = #name;
#define LOAD_DEV(name)  d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.GetDeviceProcAddr(d->dev, "vk" #name)); if (!d->vk.name) missing = #name;

static bool InitVulkan13Device(EpiVk12Device* d)
{
    if (!LoadVulkan13Funcs(d->vk)) return false;

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "epiumd12_vk";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &app;

    VkResult vr = d->vk.CreateInstance(&ici, nullptr, &d->instance);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("vkCreateInstance -> %d", (int)vr);
        return false;
    }

    const char* missing = nullptr;
    EPI_VK12_INSTANCE_FUNCS(LOAD_INST)
    if (missing) { EpiVk12Log("vk%s missing", missing); return false; }

    uint32_t count = 1;
    vr = d->vk.EnumeratePhysicalDevices(d->instance, &count, &d->physDev);
    if ((vr != VK_SUCCESS && vr != VK_INCOMPLETE) || count == 0) {
        EpiVk12Log("vkEnumeratePhysicalDevices -> %d count=%u", (int)vr, count);
        return false;
    }

    VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    d->vk.GetPhysicalDeviceProperties2(d->physDev, &p2);
    d->limits = p2.properties.limits;
    d->vk.GetPhysicalDeviceMemoryProperties(d->physDev, &d->memProps);

    VkQueueFamilyProperties qf[8] = {};
    count = 8;
    d->vk.GetPhysicalDeviceQueueFamilyProperties(d->physDev, &count, qf);
    while (d->queueFamily + 1u < count && !(qf[d->queueFamily].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++d->queueFamily;

    bool hasSparseQueue = false;
    d->sparseQueueFamily = d->queueFamily;
    if (d->queueFamily < count && (qf[d->queueFamily].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT)) {
        hasSparseQueue = true;
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            if (qf[i].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) {
                d->sparseQueueFamily = i;
                hasSparseQueue = true;
                break;
            }
        }
    }

    // Check optional device extensions (VK_EXT_robustness2 for Tier 2 nullDescriptor).
    bool hasExtRobustness2 = false;
    uint32_t extCount = 0;
    if (d->vk.EnumerateDeviceExtensionProperties(d->physDev, nullptr, &extCount, nullptr) == VK_SUCCESS && extCount > 0) {
        std::vector<VkExtensionProperties> exts(extCount);
        if (d->vk.EnumerateDeviceExtensionProperties(d->physDev, nullptr, &extCount, exts.data()) == VK_SUCCESS) {
            for (const auto& e : exts) {
                if (strcmp(e.extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) == 0) {
                    hasExtRobustness2 = true;
                    break;
                }
            }
        }
    }

    // Query Vulkan 1.2 + 1.3 + robustness2 features
    VkPhysicalDeviceRobustness2FeaturesEXT hasRob2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
    VkPhysicalDeviceVulkan13Features has13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features has12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceFeatures2 has2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    has2.pNext = &has12;
    has12.pNext = &has13;
    if (hasExtRobustness2) has13.pNext = &hasRob2;
    d->vk.GetPhysicalDeviceFeatures2(d->physDev, &has2);

    if (!has13.dynamicRendering || !has13.synchronization2) {
        EpiVk12Log("Vulkan 1.3 required features missing (dynRender=%d sync2=%d)",
                   (int)has13.dynamicRendering, (int)has13.synchronization2);
        return false;
    }

    VkPhysicalDeviceRobustness2FeaturesEXT enRob2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
    enRob2.robustBufferAccess2 = hasRob2.robustBufferAccess2;
    enRob2.robustImageAccess2 = hasRob2.robustImageAccess2;
    enRob2.nullDescriptor = hasRob2.nullDescriptor;

    VkPhysicalDeviceVulkan13Features en13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    if (hasExtRobustness2) en13.pNext = &enRob2;
    en13.dynamicRendering = VK_TRUE;
    en13.synchronization2 = VK_TRUE;
    en13.maintenance4 = has13.maintenance4;
    en13.shaderDemoteToHelperInvocation = has13.shaderDemoteToHelperInvocation;

    VkPhysicalDeviceVulkan12Features en12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    en12.pNext = &en13;
    en12.timelineSemaphore = has12.timelineSemaphore;
    en12.bufferDeviceAddress = has12.bufferDeviceAddress;
    en12.hostQueryReset = has12.hostQueryReset;
    en12.drawIndirectCount = has12.drawIndirectCount;
    en12.samplerFilterMinmax = has12.samplerFilterMinmax;
    en12.scalarBlockLayout = has12.scalarBlockLayout;
    en12.uniformBufferStandardLayout = has12.uniformBufferStandardLayout;
    en12.descriptorIndexing = has12.descriptorIndexing;
    en12.descriptorBindingPartiallyBound = has12.descriptorBindingPartiallyBound;
    en12.runtimeDescriptorArray = has12.runtimeDescriptorArray;
    en12.shaderSampledImageArrayNonUniformIndexing = has12.shaderSampledImageArrayNonUniformIndexing;
    en12.shaderStorageBufferArrayNonUniformIndexing = has12.shaderStorageBufferArrayNonUniformIndexing;
    en12.shaderStorageImageArrayNonUniformIndexing = has12.shaderStorageImageArrayNonUniformIndexing;
    en12.shaderUniformBufferArrayNonUniformIndexing = has12.shaderUniformBufferArrayNonUniformIndexing;
    en12.shaderUniformTexelBufferArrayNonUniformIndexing = has12.shaderUniformTexelBufferArrayNonUniformIndexing;
    en12.shaderStorageTexelBufferArrayNonUniformIndexing = has12.shaderStorageTexelBufferArrayNonUniformIndexing;

    VkPhysicalDeviceFeatures2 en2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    en2.pNext = &en12;
    en2.features.independentBlend = has2.features.independentBlend;
    en2.features.logicOp = has2.features.logicOp;
    en2.features.multiDrawIndirect = has2.features.multiDrawIndirect;
    en2.features.drawIndirectFirstInstance = has2.features.drawIndirectFirstInstance;
    en2.features.occlusionQueryPrecise = has2.features.occlusionQueryPrecise;
    en2.features.pipelineStatisticsQuery = has2.features.pipelineStatisticsQuery;
    en2.features.samplerAnisotropy = has2.features.samplerAnisotropy;
    en2.features.textureCompressionBC = has2.features.textureCompressionBC;
    en2.features.fragmentStoresAndAtomics = has2.features.fragmentStoresAndAtomics;
    en2.features.vertexPipelineStoresAndAtomics = has2.features.vertexPipelineStoresAndAtomics;
    en2.features.fillModeNonSolid = has2.features.fillModeNonSolid;
    en2.features.depthClamp = has2.features.depthClamp;
    en2.features.depthBiasClamp = has2.features.depthBiasClamp;
    en2.features.dualSrcBlend = has2.features.dualSrcBlend;
    en2.features.shaderStorageImageReadWithoutFormat = has2.features.shaderStorageImageReadWithoutFormat;
    en2.features.shaderStorageImageWriteWithoutFormat = has2.features.shaderStorageImageWriteWithoutFormat;
    en2.features.robustBufferAccess = has2.features.robustBufferAccess;
    en2.features.shaderInt64 = has2.features.shaderInt64;
    en2.features.shaderSampledImageArrayDynamicIndexing = has2.features.shaderSampledImageArrayDynamicIndexing;
    en2.features.shaderStorageBufferArrayDynamicIndexing = has2.features.shaderStorageBufferArrayDynamicIndexing;
    en2.features.shaderStorageImageArrayDynamicIndexing = has2.features.shaderStorageImageArrayDynamicIndexing;
    en2.features.shaderUniformBufferArrayDynamicIndexing = has2.features.shaderUniformBufferArrayDynamicIndexing;
    en2.features.sparseBinding = has2.features.sparseBinding;
    en2.features.sparseResidencyBuffer = has2.features.sparseResidencyBuffer;
    en2.features.sparseResidencyImage2D = has2.features.sparseResidencyImage2D;
    en2.features.sparseResidencyAliased = has2.features.sparseResidencyAliased;
    en2.features.shaderResourceResidency = has2.features.shaderResourceResidency;
    en2.features.shaderResourceMinLod = has2.features.shaderResourceMinLod;

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qcis[2] = {};
    uint32_t qciCount = 1u;
    qcis[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qcis[0].queueFamilyIndex = d->queueFamily;
    qcis[0].queueCount = 1;
    qcis[0].pQueuePriorities = &prio;
    if (hasSparseQueue && d->sparseQueueFamily != d->queueFamily) {
        qcis[1].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qcis[1].queueFamilyIndex = d->sparseQueueFamily;
        qcis[1].queueCount = 1;
        qcis[1].pQueuePriorities = &prio;
        qciCount = 2u;
    }

    const char* enabledExts[1] = {};
    uint32_t enabledExtCount = 0u;
    if (hasExtRobustness2) enabledExts[enabledExtCount++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;

    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.pNext = &en2;
    dci.queueCreateInfoCount = qciCount;
    dci.pQueueCreateInfos = qcis;
    dci.enabledExtensionCount = enabledExtCount;
    dci.ppEnabledExtensionNames = enabledExtCount ? enabledExts : nullptr;

    vr = d->vk.CreateDevice(d->physDev, &dci, nullptr, &d->dev);
    if (vr != VK_SUCCESS) {
        d->dev = VK_NULL_HANDLE;
        EpiVk12Log("vkCreateDevice -> %d", (int)vr);
        return false;
    }

    EPI_VK12_DEVICE_FUNCS(LOAD_DEV)
    if (missing) { EpiVk12Log("vk%s missing", missing); return false; }

    d->vk.CmdDrawIndirectCount = reinterpret_cast<PFN_vkCmdDrawIndirectCount>(
        d->vk.GetDeviceProcAddr(d->dev, "vkCmdDrawIndirectCount"));
    d->vk.CmdDrawIndexedIndirectCount = reinterpret_cast<PFN_vkCmdDrawIndexedIndirectCount>(
        d->vk.GetDeviceProcAddr(d->dev, "vkCmdDrawIndexedIndirectCount"));
    d->vk.GetImageSparseMemoryRequirements = reinterpret_cast<PFN_vkGetImageSparseMemoryRequirements>(
        d->vk.GetDeviceProcAddr(d->dev, "vkGetImageSparseMemoryRequirements"));
    d->vk.QueueBindSparse = reinterpret_cast<PFN_vkQueueBindSparse>(
        d->vk.GetDeviceProcAddr(d->dev, "vkQueueBindSparse"));

    d->pipeCache.dev = d->dev;
    d->pipeCache.log = EpiVk12LogVerbose;
    d->pipeCache.vk.Create = reinterpret_cast<PFN_vkCreatePipelineCache>(
        d->vk.GetDeviceProcAddr(d->dev, "vkCreatePipelineCache"));
    d->pipeCache.vk.Destroy = reinterpret_cast<PFN_vkDestroyPipelineCache>(
        d->vk.GetDeviceProcAddr(d->dev, "vkDestroyPipelineCache"));
    d->pipeCache.vk.GetData = reinterpret_cast<PFN_vkGetPipelineCacheData>(
        d->vk.GetDeviceProcAddr(d->dev, "vkGetPipelineCacheData"));
    d->pipeCache.vk.Merge = reinterpret_cast<PFN_vkMergePipelineCaches>(
        d->vk.GetDeviceProcAddr(d->dev, "vkMergePipelineCaches"));
    d->pipeCache.id.vendorID = p2.properties.vendorID;
    d->pipeCache.id.deviceID = p2.properties.deviceID;
    d->pipeCache.id.driverVersion = p2.properties.driverVersion;
    memcpy(d->pipeCache.id.uuid, p2.properties.pipelineCacheUUID, EPI_VK12_CACHE_UUID_SIZE);
    if (d->vk.hMod) {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(d->vk.hMod);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
                reinterpret_cast<const uint8_t*>(d->vk.hMod) + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE) {
                d->pipeCache.id.icdStamp = nt->FileHeader.TimeDateStamp;
                d->pipeCache.id.icdBytes = nt->OptionalHeader.SizeOfImage;
            }
        }
    }

    d->vk.GetDeviceQueue(d->dev, d->queueFamily, 0, &d->queue);
    if (hasSparseQueue) {
        if (d->sparseQueueFamily == d->queueFamily) d->sparseQueue = d->queue;
        else d->vk.GetDeviceQueue(d->dev, d->sparseQueueFamily, 0, &d->sparseQueue);
    }
    d->feats = en2.features;
    d->hasDynRender = true;
    d->hasSync2 = true;
    d->hasTimeline = (en12.timelineSemaphore != VK_FALSE);
    d->hasBda = (en12.bufferDeviceAddress != VK_FALSE);
    d->hasHostQueryReset = (en12.hostQueryReset != VK_FALSE);
    d->hasDrawIndirectCount = (en12.drawIndirectCount != VK_FALSE);
    d->hasMultiDrawIndirect = (en2.features.multiDrawIndirect != VK_FALSE);
    d->hasDrawIndirectFirstInstance = (en2.features.drawIndirectFirstInstance != VK_FALSE);
    d->hasOcclusionQueryPrecise = (en2.features.occlusionQueryPrecise != VK_FALSE);
    d->hasPipelineStatisticsQuery = (en2.features.pipelineStatisticsQuery != VK_FALSE);
    d->hasDescriptorPartiallyBound = (en12.descriptorBindingPartiallyBound != VK_FALSE);
    d->hasNullDescriptor = (hasExtRobustness2 && enRob2.nullDescriptor != VK_FALSE);
    d->hasSamplerFilterMinmax = (en12.samplerFilterMinmax != VK_FALSE);
    d->hasSparseBinding = (en2.features.sparseBinding != VK_FALSE);
    d->hasSparseResidencyBuffer = (en2.features.sparseResidencyBuffer != VK_FALSE);
    d->hasSparseResidencyAliased = (en2.features.sparseResidencyAliased != VK_FALSE);
    d->hasScalarBlockLayout = (en12.scalarBlockLayout != VK_FALSE);
    d->hasDemoteToHelper = (en13.shaderDemoteToHelperInvocation != VK_FALSE);
    d->hasStorageImageReadWithoutFormat = (en2.features.shaderStorageImageReadWithoutFormat != VK_FALSE);

    // Live-probe 2D sparse residency image creation when PRR sparse buffer/aliasing + sparse queue are present
    // but the Vulkan driver conservatively left sparseResidencyImage2D=0 (e.g. Turnip a6xx UBWC mutable gate).
    bool sparseImg2DProbed = false;
    if (d->hasSparseBinding && d->hasSparseResidencyBuffer && d->hasSparseResidencyAliased &&
        hasSparseQueue && d->vk.QueueBindSparse && d->vk.GetImageSparseMemoryRequirements &&
        !en2.features.sparseResidencyImage2D) {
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
        if (d->vk.CreateImage(d->dev, &tci, nullptr, &testImg) == VK_SUCCESS && testImg) {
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
    d->hasSparseResidencyImage2D = (en2.features.sparseResidencyImage2D != VK_FALSE) || sparseImg2DProbed;

    d->vkCaps = {};
    d->vkCaps.gpuUsable = true;
    d->vkCaps.hasLogicOp = (en2.features.logicOp != VK_FALSE);
    d->vkCaps.hasVertexPipelineStoresAndAtomics = (en2.features.vertexPipelineStoresAndAtomics != VK_FALSE);
    d->vkCaps.hasStorageImageReadWithoutFormat = d->hasStorageImageReadWithoutFormat;
    d->vkCaps.hasStorageImageWriteWithoutFormat = (en2.features.shaderStorageImageWriteWithoutFormat != VK_FALSE);
    d->vkCaps.hasDescriptorIndexing = (en12.descriptorIndexing != VK_FALSE);
    d->vkCaps.hasDescriptorPartiallyBound = d->hasDescriptorPartiallyBound;
    d->vkCaps.hasNullDescriptor = d->hasNullDescriptor;
    d->vkCaps.hasRobustBufferAccess = (en2.features.robustBufferAccess != VK_FALSE);
    d->vkCaps.hasSamplerFilterMinmax = d->hasSamplerFilterMinmax;
    d->vkCaps.hasShaderResourceResidency = (en2.features.shaderResourceResidency != VK_FALSE);
    d->vkCaps.hasShaderResourceMinLod = (en2.features.shaderResourceMinLod != VK_FALSE);
    d->vkCaps.hasSparseBinding = d->hasSparseBinding;
    d->vkCaps.hasSparseResidencyBuffer = d->hasSparseResidencyBuffer;
    d->vkCaps.hasSparseResidencyImage2DFeature = (en2.features.sparseResidencyImage2D != VK_FALSE);
    d->vkCaps.hasSparseResidencyImage2DProbed = sparseImg2DProbed;
    d->vkCaps.hasSparseResidencyAliased = d->hasSparseResidencyAliased;
    d->vkCaps.hasSparseQueue = hasSparseQueue && (d->vk.QueueBindSparse != nullptr);
    d->vkCaps.hasInt64 = (en2.features.shaderInt64 != VK_FALSE);
    d->vkCaps.maxPerStageUniformBuffers = d->limits.maxPerStageDescriptorUniformBuffers;
    d->vkCaps.maxPerStageSampledImages = d->limits.maxPerStageDescriptorSampledImages;
    d->vkCaps.maxPerStageStorageBuffers = d->limits.maxPerStageDescriptorStorageBuffers;
    d->vkCaps.maxPerStageStorageImages = d->limits.maxPerStageDescriptorStorageImages;
    d->vkCaps.maxPerStageSamplers = d->limits.maxPerStageDescriptorSamplers;

    d->d3dCaps = EpiVk12ComputeD3d12Caps(d->vkCaps);
    d->hasTiledResourcesTier2 = (d->d3dCaps.tiledResourcesTier >= EPI_VK12_TILED_RESOURCES_TIER_2);
    d->hasResourceBindingTier2 = (d->d3dCaps.resourceBindingTier >= EPI_VK12_RESOURCE_BINDING_TIER_2);

    if (!d->hasNullDescriptor || !d->hasDescriptorPartiallyBound) {
        InitFallbackDummyResources(d);
    }

    EpiVk12LogVerbose("Vulkan 1.3 ready: %s FL=%s bindT=%u tiledT=%u sparse=(b:%d,buf:%d,img2d:%d[f:%d,p:%d],alias:%d,q:%d) nullDesc=%d minmax=%d uavRd=%d maxPush=%u",
                      p2.properties.deviceName,
                      d->d3dCaps.pipelineLevel >= EPI_VK12_3DPIPELINELEVEL_12_0 ? "12_0" : "11_0",
                      d->d3dCaps.resourceBindingTier, d->d3dCaps.tiledResourcesTier,
                      (int)d->hasSparseBinding, (int)d->hasSparseResidencyBuffer,
                      (int)d->hasSparseResidencyImage2D, (int)d->vkCaps.hasSparseResidencyImage2DFeature,
                      (int)d->vkCaps.hasSparseResidencyImage2DProbed, (int)d->hasSparseResidencyAliased,
                      (int)d->vkCaps.hasSparseQueue, (int)d->hasNullDescriptor,
                      (int)d->hasSamplerFilterMinmax, (int)d->hasStorageImageReadWithoutFormat,
                      d->limits.maxPushConstantsSize);
    return true;
}

static bool RunGpuFillBufferProbe(EpiVk12Device* d)
{
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint8_t* map = nullptr;
    if (!CreateVkBufferFor(d, 256, true, true, &buf, &mem, nullptr, &map) || !map) return false;

    const uint32_t magic = (uint32_t)GetTickCount() ^ GetCurrentProcessId() ^ 0xA512BEEFu;
    volatile uint32_t* words = reinterpret_cast<volatile uint32_t*>(map);
    for (int i = 0; i < 16; ++i) words[i] = ~magic;

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool ok = false;

    VkCommandPoolCreateInfo cp = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cp.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    cp.queueFamilyIndex = d->queueFamily;
    if (d->vk.CreateCommandPool(d->dev, &cp, nullptr, &pool) == VK_SUCCESS) {
        VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ca.commandPool = pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        VkFenceCreateInfo fc = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (d->vk.AllocateCommandBuffers(d->dev, &ca, &cmd) == VK_SUCCESS &&
            d->vk.CreateFence(d->dev, &fc, nullptr, &fence) == VK_SUCCESS) {
            VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (d->vk.BeginCommandBuffer(cmd, &bi) == VK_SUCCESS) {
                d->vk.CmdFillBuffer(cmd, buf, 0, 64, magic);
                if (d->vk.EndCommandBuffer(cmd) == VK_SUCCESS) {
                    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
                    si.commandBufferCount = 1;
                    si.pCommandBuffers = &cmd;
                    if (d->vk.QueueSubmit(d->queue, 1, &si, fence) == VK_SUCCESS &&
                        d->vk.WaitForFences(d->dev, 1, &fence, VK_TRUE, 3000000000ULL) == VK_SUCCESS) {
                        ok = true;
                        for (int i = 0; i < 16; ++i) {
                            if (words[i] != magic) {
                                EpiVk12Log("GPU probe mismatch word %d: got 0x%08X expected 0x%08X", i, words[i], magic);
                                ok = false;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    if (fence) d->vk.DestroyFence(d->dev, fence, nullptr);
    if (pool) d->vk.DestroyCommandPool(d->dev, pool, nullptr);
    d->vk.UnmapMemory(d->dev, mem);
    d->vk.DestroyBuffer(d->dev, buf, nullptr);
    d->vk.FreeMemory(d->dev, mem, nullptr);
    return ok;
}

static void DestroyVulkan13Device(EpiVk12Device* d)
{
    if (d->dev) {
        if (!d->deviceLost && d->vk.DeviceWaitIdle) (void)d->vk.DeviceWaitIdle(d->dev);
        DestroyFallbackDummyResources(d);
        if (d->deviceLost) d->pipeCache.OnDeviceLost();
        else d->pipeCache.SaveAndDestroy();
        if (d->vk.DestroyDevice) d->vk.DestroyDevice(d->dev, nullptr);
        d->dev = VK_NULL_HANDLE;
    }
    if (d->instance) {
        if (d->vk.DestroyInstance) d->vk.DestroyInstance(d->instance, nullptr);
        d->instance = VK_NULL_HANDLE;
    }
}

// ---- Device Format & Capability Queries ----

static const VkFormatProperties& GetFormatProps(EpiVk12Device* d, VkFormat f)
{
    AcquireSRWLockExclusive(&d->devLock);
    auto it = d->formatProps.find((uint32_t)f);
    if (it != d->formatProps.end()) {
        const VkFormatProperties& ref = it->second;
        ReleaseSRWLockExclusive(&d->devLock);
        return ref;
    }
    VkFormatProperties p = {};
    if (f != VK_FORMAT_UNDEFINED && d->vk.GetPhysicalDeviceFormatProperties) {
        d->vk.GetPhysicalDeviceFormatProperties(d->physDev, f, &p);
    }
    const VkFormatProperties& ref = d->formatProps.emplace((uint32_t)f, p).first->second;
    ReleaseSRWLockExclusive(&d->devLock);
    return ref;
}

static bool IsPureDsvFormat(DXGI_FORMAT fmt)
{
    return fmt == DXGI_FORMAT_D32_FLOAT_S8X24_UINT || fmt == DXGI_FORMAT_D32_FLOAT ||
           fmt == DXGI_FORMAT_D24_UNORM_S8_UINT || fmt == DXGI_FORMAT_D16_UNORM;
}

static bool IsDepthOrStencilSrvFormat(DXGI_FORMAT fmt)
{
    return fmt == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS || fmt == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT ||
           fmt == DXGI_FORMAT_R24_UNORM_X8_TYPELESS || fmt == DXGI_FORMAT_X24_TYPELESS_G8_UINT;
}

static bool IsLogicOpEligibleFormat(DXGI_FORMAT fmt)
{
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UINT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SINT:
        return true;
    default:
        return false;
    }
}

static void APIENTRY Vk12CheckFormatSupport(D3D12DDI_HDEVICE hDev, DXGI_FORMAT fmt, UINT* pSupport)
{
    if (!pSupport) return;
    *pSupport = 0;
    EpiVk12Device* d = Dev(hDev);
    const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo((uint32_t)fmt);
    if (!d || fi.vkFmt == 0u || fi.isTypeless) {
        if (fmt == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM) *pSupport = D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
        return;
    }

    const VkFormatProperties props = GetFormatProps(d, (VkFormat)fi.vkFmt);
    const VkFormatFeatureFlags img = props.optimalTilingFeatures;
    const VkFormatFeatureFlags buf = props.bufferFeatures;
    const VkSampleCountFlags colorMsaa = d->limits.framebufferColorSampleCounts;
    const VkSampleCountFlags depthMsaa = d->limits.framebufferDepthSampleCounts;
    const bool pureDsv = IsPureDsvFormat(fmt);
    const bool dsSrv = IsDepthOrStencilSrvFormat(fmt);
    UINT s = 0;

    if (pureDsv) {
        if (img & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            if (depthMsaa & VK_SAMPLE_COUNT_4_BIT) {
                s |= D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
            }
            if (d->hasTiledResourcesTier2 && EpiVk12FormatSupportsTiled((uint32_t)fmt)) {
                s |= D3D12DDI_FORMAT_SUPPORT_TILED;
            }
        }
    } else {
        if (img & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) {
            s |= D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
        }
        if ((img & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) &&
            fmt != DXGI_FORMAT_X32_TYPELESS_G8X24_UINT && fmt != DXGI_FORMAT_X24_TYPELESS_G8_UINT) {
            s |= D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER;
        }
        if (dsSrv) {
            if ((img & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && (depthMsaa & VK_SAMPLE_COUNT_4_BIT)) {
                s |= D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
            }
        } else if (!fi.isDepth && !fi.isStencil) {
            if ((img & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && d->hasTiledResourcesTier2 &&
                EpiVk12FormatSupportsTiled((uint32_t)fmt)) {
                s |= D3D12DDI_FORMAT_SUPPORT_TILED;
            }
            if ((img & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && (colorMsaa & VK_SAMPLE_COUNT_4_BIT) && fi.blockW == 1u) {
                s |= D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
            }
            if (img & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) {
                s |= D3D12DDI_FORMAT_SUPPORT_RENDERTARGET;
                if (img & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) s |= D3D12DDI_FORMAT_SUPPORT_BLENDABLE;
                if ((colorMsaa & VK_SAMPLE_COUNT_4_BIT) && fi.blockW == 1u) {
                    s |= D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
                }
                if (d->feats.logicOp && IsLogicOpEligibleFormat(fmt)) {
                    s |= D3D12DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP;
                }
            }
            if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                fmt == DXGI_FORMAT_R8G8B8A8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                fmt == DXGI_FORMAT_R10G10B10A2_UNORM || fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                s |= D3D12DDI_FORMAT_SUPPORT_DISPLAY;
            }
            if (buf & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) s |= D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
            if (buf & VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT) s |= D3D12DDI_FORMAT_SUPPORT_BUFFER;
            if ((img & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || (buf & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT)) {
                s |= D3D12DDI_FORMAT_SUPPORT_UAV_WRITES;
                if (d->hasStorageImageReadWithoutFormat ||
                    fmt == DXGI_FORMAT_R32_FLOAT || fmt == DXGI_FORMAT_R32_UINT || fmt == DXGI_FORMAT_R32_SINT) {
                    s |= D3D12DDI_FORMAT_SUPPORT_UAV_READS;
                }
            }
        }
    }
    *pSupport = s;
}

static void APIENTRY Vk12CheckMultisampleQualityLevels(
    D3D12DDI_HDEVICE hDev, DXGI_FORMAT fmt, UINT samples, D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags, UINT* pNum)
{
    if (!pNum) return;
    EpiVk12Device* d = Dev(hDev);
    const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo((uint32_t)fmt);
    if (!d || fi.vkFmt == 0u || flags != D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE) { *pNum = 0; }
    else if (samples == 1u) { *pNum = 1u; }
    else if (fi.blockW > 1u || IsDepthOrStencilSrvFormat(fmt) || (samples != 2u && samples != 4u && samples != 8u)) { *pNum = 0; }
    else {
        const VkFormatProperties props = GetFormatProps(d, (VkFormat)fi.vkFmt);
        const bool isDs = fi.isDepth || fi.isStencil;
        const VkSampleCountFlags mask = isDs
            ? d->limits.framebufferDepthSampleCounts
            : d->limits.framebufferColorSampleCounts;
        const bool attachOk = isDs
            ? ((props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0)
            : ((props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0);
        *pNum = (attachOk && (mask & (VkSampleCountFlags)samples)) ? 1u : 0u;
    }
}

static void APIENTRY Vk12GetMipPacking(D3D12DDI_HDEVICE, D3D12DDI_HRESOURCE hRes, UINT* pPacked, UINT* pTiles)
{
    auto* r = static_cast<EpiVk12Resource*>(hRes.pDrvPrivate);
    if (r && r->isReserved && !r->isBuffer) {
        if (pPacked) *pPacked = r->tiledLayout.numPackedMips;
        if (pTiles) *pTiles = r->tiledLayout.numTilesForPackedMips;
        return;
    }
    if (pPacked) *pPacked = 0;
    if (pTiles) *pTiles = 0;
}

static UINT APIENTRY Vk12GetImplicitPhysicalAdapterMask(D3D12DDI_HDEVICE)
{
    EpiVk12LogVerbose("GetImplicitPhysicalAdapterMask -> 1");
    return 1u;
}
static UINT APIENTRY Vk12GetPresentPrivateDriverDataSize(D3D12DDI_HDEVICE, const D3D12DDIARG_PRESENT_0001*) { return 0u; }

static void APIENTRY Vk12QueryNodeMap(D3D12DDI_HDEVICE, UINT numPhysicalAdapters, UINT* pMap)
{
    EpiVk12LogVerbose("QueryNodeMap n=%u", numPhysicalAdapters);
    for (UINT i = 0; pMap && i < numPhysicalAdapters; ++i) pMap[i] = i;
}

static HRESULT APIENTRY Vk12RetrieveShaderComment(D3D12DDI_HDEVICE, D3D12DDI_HPIPELINESTATE, WCHAR* pBuf, SIZE_T* pChars)
{
    if (pChars) *pChars = 1;
    if (pBuf) pBuf[0] = L'\0';
    return S_OK;
}

static void APIENTRY Vk12GetDebugAllocationInfo(
    D3D12DDI_HDEVICE, D3D12DDI_HANDLE_AND_TYPE,
    UINT* pNumVa, D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012*,
    UINT* pNumKmt, D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014*)
{
    if (pNumVa) *pNumVa = 0;
    if (pNumKmt) *pNumKmt = 0;
}

static HRESULT APIENTRY Vk12GetSupportedExtendedFeatures(D3D12DDI_HDEVICE, UINT32* puFeatures, D3D12DDI_FEATURE_0020* pFeats)
{
    EpiVk12LogVerbose("GetSupportedExtendedFeatures in=%u pFeats=%p -> 0", puFeatures ? *puFeatures : 0u, pFeats);
    if (puFeatures) *puFeatures = 0;
    return S_OK;
}

static HRESULT APIENTRY Vk12GetSupportedExtendedFeatureVersions(D3D12DDI_HDEVICE, D3D12DDI_FEATURE_0020, UINT32* puVers, UINT32*)
{
    if (puVers) *puVers = 0;
    return S_OK;
}

static HRESULT APIENTRY Vk12EnableExtendedFeature(D3D12DDI_HDEVICE, D3D12DDI_FEATURE_0020, UINT32) { return E_NOTIMPL; }
static HRESULT APIENTRY Vk12SetExtendedFeatureCallbacks(D3D12DDI_HDEVICE, D3D12DDI_TABLE_TYPE, const void*, SIZE_T) { return S_OK; }

// ---- DDI Table Population ----

static HRESULT FillDeviceCore0022(void* pTable, SIZE_T tableSize)
{
    if (!pTable || tableSize < sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0022)) return E_INVALIDARG;
    auto* f = static_cast<D3D12DDI_DEVICE_FUNCS_CORE_0022*>(pTable);
    FillTable(f, &Vk12StubVoid);

    // Format / caps
    f->pfnCheckFormatSupport = Vk12CheckFormatSupport;
    f->pfnCheckMultisampleQualityLevels = Vk12CheckMultisampleQualityLevels;
    f->pfnGetMipPacking = Vk12GetMipPacking;

    // Pipeline state sub-objects & shaders (M5.2)
    f->pfnCalcPrivateElementLayoutSize = Vk12CalcPrivateElementLayoutSize;
    f->pfnCreateElementLayout = Vk12CreateElementLayout;
    f->pfnDestroyElementLayout = Vk12DestroyElementLayout;

    f->pfnCalcPrivateBlendStateSize = Vk12CalcPrivateBlendStateSize;
    f->pfnCreateBlendState = Vk12CreateBlendState;
    f->pfnDestroyBlendState = Vk12DestroyBlendState;

    f->pfnCalcPrivateDepthStencilStateSize = Vk12CalcPrivateDepthStencilStateSize;
    f->pfnCreateDepthStencilState = Vk12CreateDepthStencilState;
    f->pfnDestroyDepthStencilState = Vk12DestroyDepthStencilState;

    f->pfnCalcPrivateRasterizerStateSize = Vk12CalcPrivateRasterizerStateSize;
    f->pfnCreateRasterizerState = Vk12CreateRasterizerState;
    f->pfnDestroyRasterizerState = Vk12DestroyRasterizerState;

    f->pfnCalcPrivateShaderSize = Vk12CalcPrivateShaderSize;
    f->pfnCreateVertexShader = Vk12CreateVertexShader;
    f->pfnCreatePixelShader = Vk12CreatePixelShader;
    f->pfnCreateGeometryShader = Vk12CreateGeometryShader;
    f->pfnCreateComputeShader = Vk12CreateComputeShader;
    f->pfnCalcPrivateGeometryShaderWithStreamOutput = reinterpret_cast<PFND3D12DDI_CALC_PRIVATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0010>(&Vk12StubObjectSize);
    f->pfnCalcPrivateTessellationShaderSize = Vk12CalcPrivateShaderSize;
    f->pfnCreateHullShader = Vk12CreateHullShader;
    f->pfnCreateDomainShader = Vk12CreateDomainShader;
    f->pfnDestroyShader = Vk12DestroyShader;

    // Command queue / allocator / list
    f->pfnCalcPrivateCommandQueueSize = Vk12CalcPrivateCommandQueueSize;
    f->pfnCreateCommandQueue = Vk12CreateCommandQueue;
    f->pfnDestroyCommandQueue = Vk12DestroyCommandQueue;

    f->pfnCalcPrivateCommandAllocatorSize = Vk12CalcPrivateCommandAllocatorSize;
    f->pfnCreateCommandAllocator = Vk12CreateCommandAllocator;
    f->pfnDestroyCommandAllocator = Vk12DestroyCommandAllocator;
    f->pfnResetCommandAllocator = Vk12ResetCommandAllocator;

    f->pfnCalcPrivatePipelineStateSize = Vk12CalcPrivatePipelineStateSize;
    f->pfnCreatePipelineState = Vk12CreatePipelineState;
    f->pfnDestroyPipelineState = Vk12DestroyPipelineState;

    f->pfnCalcPrivateCommandListSize = Vk12CalcPrivateCommandListSize;
    f->pfnCreateCommandList = Vk12CreateCommandList;
    f->pfnDestroyCommandList = Vk12DestroyCommandList;

    // Fences
    f->pfnCalcPrivateFenceSize = Vk12CalcPrivateFenceSize;
    f->pfnCreateFence = Vk12CreateFence;
    f->pfnDestroyFence = Vk12DestroyFence;

    // Descriptors & views
    f->pfnCalcPrivateDescriptorHeapSize = Vk12CalcPrivateDescriptorHeapSize;
    f->pfnCreateDescriptorHeap = Vk12CreateDescriptorHeap;
    f->pfnDestroyDescriptorHeap = Vk12DestroyDescriptorHeap;
    f->pfnGetDescriptorSizeInBytes = Vk12GetDescriptorSizeInBytes;
    f->pfnGetCPUDescriptorHandleForHeapStart = Vk12GetCPUDescriptorHandleForHeapStart;
    f->pfnGetGPUDescriptorHandleForHeapStart = Vk12GetGPUDescriptorHandleForHeapStart;
    f->pfnCreateShaderResourceView = Vk12CreateShaderResourceView;
    f->pfnCreateConstantBufferView = Vk12CreateConstantBufferView;
    f->pfnCreateSampler = Vk12CreateSampler;
    f->pfnCreateUnorderedAccessView = Vk12CreateUnorderedAccessView;
    f->pfnCreateRenderTargetView = Vk12CreateRenderTargetView;
    f->pfnCreateDepthStencilView = Vk12CreateDepthStencilView;

    // Root Signature (M5.2)
    f->pfnCalcPrivateRootSignatureSize = Vk12CalcPrivateRootSignatureSize;
    f->pfnCreateRootSignature = Vk12CreateRootSignature;
    f->pfnDestroyRootSignature = Vk12DestroyRootSignature;

    // Heaps & Resources
    f->pfnMapHeap = Vk12MapHeap;
    f->pfnUnmapHeap = Vk12UnmapHeap;
    f->pfnCalcPrivateHeapAndResourceSizes = Vk12CalcPrivateHeapAndResourceSizes;
    f->pfnCreateHeapAndResource = Vk12CreateHeapAndResource;
    f->pfnDestroyHeapAndResource = Vk12DestroyHeapAndResource;

    f->pfnMakeResident = Vk12MakeResident;
    f->pfnEvict = Vk12Evict;
    f->pfnCalcPrivateOpenedHeapAndResourceSizes = Vk12CalcPrivateOpenedHeapAndResourceSizes;
    f->pfnOpenHeapAndResource = Vk12OpenHeapAndResource;

    f->pfnCopyDescriptors = Vk12CopyDescriptors;
    f->pfnCopyDescriptorsSimple = Vk12CopyDescriptorsSimple;

    // Query heap & command signature (M5.4)
    f->pfnCalcPrivateQueryHeapSize = Vk12CalcPrivateQueryHeapSize;
    f->pfnCreateQueryHeap = Vk12CreateQueryHeap;
    f->pfnDestroyQueryHeap = Vk12DestroyQueryHeap;
    f->pfnCalcPrivateCommandSignatureSize = Vk12CalcPrivateCommandSignatureSize;
    f->pfnCreateCommandSignature = Vk12CreateCommandSignature;
    f->pfnDestroyCommandSignature = Vk12DestroyCommandSignature;

    // Resource info / VA / KMT handle
    f->pfnCheckResourceVirtualAddress = Vk12CheckResourceVirtualAddress;
    f->pfnCheckResourceAllocationInfo = Vk12CheckResourceAllocationInfo;
    f->pfnCheckSubresourceInfo = Vk12CheckSubresourceInfo;
    f->pfnCheckExistingResourceAllocationInfo = Vk12CheckExistingResourceAllocationInfo;

    f->pfnOfferResources = Vk12OfferResources;
    f->pfnReclaimResources = Vk12ReclaimResources;

    f->pfnGetImplicitPhysicalAdapterMask = Vk12GetImplicitPhysicalAdapterMask;
    f->pfnGetPresentPrivateDriverDataSize = Vk12GetPresentPrivateDriverDataSize;
    f->pfnQueryNodeMap = Vk12QueryNodeMap;
    f->pfnRetrieveShaderComment = Vk12RetrieveShaderComment;
    f->pfnCheckResourceAllocationHandle = Vk12CheckResourceAllocationHandle;

    // Pipeline library stubs
    f->pfnCalcPrivatePipelineLibrarySize = reinterpret_cast<PFND3D12DDI_CALC_PRIVATE_PIPELINE_LIBRARY_SIZE_0010>(&Vk12StubObjectSize);
    f->pfnCreatePipelineLibrary = Vk12CreatePipelineLibraryStub;
    f->pfnAddPipelineStateToLibrary = reinterpret_cast<PFND3D12DDI_ADD_PIPELINE_STATE_TO_LIBRARY_0010>(&Vk12StubOk);
    f->pfnCalcSerializedLibrarySize = reinterpret_cast<PFND3D12DDI_CALC_SERIALIZED_LIBRARY_SIZE_0010>(&Vk12StubZeroSize);
    f->pfnSerializeLibrary = reinterpret_cast<PFND3D12DDI_SERIALIZE_LIBRARY_0010>(&Vk12StubNotImpl);
    f->pfnGetDebugAllocationInfo = Vk12GetDebugAllocationInfo;
    return S_OK;
}

static HRESULT FillCommandList3D0022(void* pTable, SIZE_T tableSize)
{
    if (!pTable || tableSize < sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0022)) return E_INVALIDARG;
    auto* f = static_cast<D3D12DDI_COMMAND_LIST_FUNCS_3D_0022*>(pTable);
    FillTable(f, &Vk12StubVoid);

    f->pfnCloseCommandList = Vk12CloseCommandList;
    f->pfnResetCommandList = Vk12ResetCommandList;
    f->pfnDrawInstanced = Vk12DrawInstanced;
    f->pfnDrawIndexedInstanced = Vk12DrawIndexedInstanced;
    f->pfnDispatch = Vk12Dispatch;
    f->pfnClearRenderTargetView = Vk12ClearRenderTargetView;
    f->pfnClearDepthStencilView = Vk12ClearDepthStencilView;
    f->pfnCopyTextureRegion = Vk12CopyTextureRegion;
    f->pfnResourceCopy = Vk12ResourceCopy;
    f->pfnCopyTiles = Vk12CopyTiles;
    f->pfnCopyBufferRegion = Vk12CopyBufferRegion;
    f->pfnAtomicCopyBufferRegion = Vk12CopyBufferRegion;
    f->pfnExecuteIndirect = Vk12ExecuteIndirect;
    f->pfnResourceBarrier = Vk12ResourceBarrier;
    f->pfnBlt = Vk12CmdListBlt;
    f->pfnPresent = Vk12CmdListPresent;
    f->pfnBeginQuery = Vk12BeginQuery;
    f->pfnEndQuery = Vk12EndQuery;
    f->pfnResolveQueryData = Vk12ResolveQueryData;

    f->pfnIaSetTopology = Vk12IASetTopology;
    f->pfnRsSetViewports = Vk12RSSetViewports;
    f->pfnRsSetScissorRects = Vk12RSSetScissorRects;
    f->pfnOmSetBlendFactor = Vk12OMSetBlendFactor;
    f->pfnOmSetStencilRef = Vk12OMSetStencilRef;
    f->pfnSetPipelineState = Vk12SetPipelineState;
    f->pfnSetDescriptorHeaps = Vk12SetDescriptorHeaps;
    f->pfnSetComputeRootSignature = Vk12SetComputeRootSignature;
    f->pfnSetGraphicsRootSignature = Vk12SetGraphicsRootSignature;
    f->pfnSetComputeRootDescriptorTable = Vk12SetComputeRootDescriptorTable;
    f->pfnSetGraphicsRootDescriptorTable = Vk12SetGraphicsRootDescriptorTable;
    f->pfnSetComputeRoot32BitConstant = Vk12SetComputeRoot32BitConstant;
    f->pfnSetGraphicsRoot32BitConstant = Vk12SetGraphicsRoot32BitConstant;
    f->pfnSetComputeRoot32BitConstants = Vk12SetComputeRoot32BitConstants;
    f->pfnSetGraphicsRoot32BitConstants = Vk12SetGraphicsRoot32BitConstants;
    f->pfnSetComputeRootConstantBufferView = Vk12SetComputeRootBufferView;
    f->pfnSetGraphicsRootConstantBufferView = Vk12SetGraphicsRootBufferView;
    f->pfnSetComputeRootShaderResourceView = Vk12SetComputeRootBufferView;
    f->pfnSetGraphicsRootShaderResourceView = Vk12SetGraphicsRootBufferView;
    f->pfnSetComputeRootUnorderedAccessView = Vk12SetComputeRootBufferView;
    f->pfnSetGraphicsRootUnorderedAccessView = Vk12SetGraphicsRootBufferView;
    f->pfnIASetIndexBuffer = Vk12IASetIndexBuffer;
    f->pfnIASetVertexBuffers = Vk12IASetVertexBuffers;
    f->pfnOMSetRenderTargets = Vk12OMSetRenderTargets;
    f->pfnClearRootArguments = Vk12ClearRootArguments;
    return S_OK;
}

static HRESULT FillCommandQueueCore0001(void* pTable, SIZE_T tableSize)
{
    if (!pTable || tableSize < sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001)) return E_INVALIDARG;
    auto* f = static_cast<D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001*>(pTable);
    FillTable(f, &Vk12StubVoid);
    f->pfnExecuteCommandLists = Vk12ExecuteCommandLists;
    f->pfnUnused = nullptr;
    f->pfnUnused2 = nullptr;
    f->pfnUpdateTileMappings = Vk12UpdateTileMappings;
    f->pfnCopyTileMappings = Vk12CopyTileMappings;
    f->pfnSignalFence = Vk12SignalFence;
    f->pfnWaitForFence = Vk12WaitForFence;
    return S_OK;
}

} // namespace

bool EpiVk12ProbeGpu(EpiVk12VkProbeCaps* outCaps)
{
    AcquireSRWLockExclusive(&g_ProbeLock);
    LONG state = InterlockedCompareExchange(&g_ProbeState, 0, 0);
    if (state == 0) {
        bool ok = false;
        EpiVk12VkProbeCaps probed = {};
        if (void* mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(EpiVk12Device))) {
            auto* d = new (mem) EpiVk12Device();
            if (InitVulkan13Device(d)) {
                ok = RunGpuFillBufferProbe(d);
                if (ok) probed = d->vkCaps;
            }
            DestroyVulkan13Device(d);
            d->~EpiVk12Device();
            HeapFree(GetProcessHeap(), 0, mem);
        }
        probed.gpuUsable = ok;
        g_ProbeCaps = probed;
        state = ok ? 1 : 2;
        InterlockedExchange(&g_ProbeState, state);
        EpiVk12LogVerbose("GPU probe: %s", ok ? "OK" : "FAILED");
    }
    if (outCaps) *outCaps = g_ProbeCaps;
    ReleaseSRWLockExclusive(&g_ProbeLock);
    return state == 1;
}

HRESULT EpiVk12CreateDeviceImpl(EpiVk12Adapter* a, const D3D12DDIARG_CREATEDEVICE_0003* p)
{
    if (!a || !p || !p->hDrvDevice.pDrvPrivate) return E_INVALIDARG;

    auto* d = new (p->hDrvDevice.pDrvPrivate) EpiVk12Device();
    d->adapter = a;
    d->hRtDevice = p->hRTDevice;
    d->kt = p->pKTCallbacks;
    d->um22 = p->p12UMCallbacks_0022;

    // Create WDDM 2.0 paging queue for KMD residency & GPU VA mapping.
    if (d->kt && d->kt->pfnCreatePagingQueueCb) {
        D3DDDICB_CREATEPAGINGQUEUE pq = {};
        pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
        const HRESULT hrPq = d->kt->pfnCreatePagingQueueCb(d->hRtDevice.handle, &pq);
        if (SUCCEEDED(hrPq)) {
            d->hPagingQueue = pq.hPagingQueue;
            d->hPagingFence = pq.hSyncObject;
            d->pagingFenceCpu = static_cast<volatile uint64_t*>(pq.FenceValueCPUVirtualAddress);
        } else {
            EpiVk12Log("CreateDevice: CreatePagingQueueCb -> 0x%08X", (UINT)hrPq);
        }
    }

    if (!InitVulkan13Device(d)) {
        EpiVk12Log("CreateDevice: InitVulkan13Device failed");
        EpiVk12DestroyDeviceImpl(p->hDrvDevice);
        return E_FAIL;
    }

    WCHAR exePath[MAX_PATH] = {};
    (void)GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    d->pipeCache.Open(exePath, EpiVk12CacheEnabled());

    d->ready = true;
    EpiVk12LogVerbose("CreateDevice S_OK (Interface=0x%08X Version=0x%08X pq=0x%X)", p->Interface, p->Version, d->hPagingQueue);
    return S_OK;
}

void EpiVk12DestroyDeviceImpl(D3D12DDI_HDEVICE hDev)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d) return;
    if (d->ready) {
        EpiVk12LogVerbose("DestroyDevice exec=%ld clears=%ld copies=%ld barriers=%ld presents=%ld draws=%ld disp=%ld ind=%ld qry=%ld psos=%ld rs=%ld tileUpd=%ld tileCp=%ld lost=%d",
                          d->cntExecutes, d->cntClears, d->cntCopies, d->cntBarriers,
                          d->cntPresents, d->cntDraws, d->cntDispatches, d->cntIndirect, d->cntQueries,
                          d->cntPsos, d->cntRootSigs, d->cntTileUpdates, d->cntTileCopies, (int)d->deviceLost);
    }
    DestroyVulkan13Device(d);
    if (d->hPagingQueue && d->kt && d->kt->pfnDestroyPagingQueueCb) {
        D3DDDI_DESTROYPAGINGQUEUE pq = { d->hPagingQueue };
        (void)d->kt->pfnDestroyPagingQueueCb(d->hRtDevice.handle, &pq);
    }
    d->~EpiVk12Device();
}

HRESULT EpiVk12FillDDITableImpl(
    EpiVk12Adapter* a,
    D3D12DDI_TABLE_TYPE tableType,
    void* pTable,
    SIZE_T tableSize,
    UINT ddiVersion,
    D3D12DDI_HRTTABLE hRTTable)
{
    EpiVk12LogVerbose("FillDDITable type=%u size=%zu ver=0x%08X", (UINT)tableType, (size_t)tableSize, ddiVersion);
    switch (tableType) {
    case D3D12DDI_TABLE_TYPE_DEVICE_CORE:
        return FillDeviceCore0022(pTable, tableSize);
    case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D:
        if (a) a->hCmdList3DTable = hRTTable;
        return FillCommandList3D0022(pTable, tableSize);
    case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D:
        return FillCommandQueueCore0001(pTable, tableSize);
    case D3D12DDI_TABLE_TYPE_DXGI:
        return FillDxgiDDITable(pTable, tableSize);
    case D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES: {
        if (!pTable || tableSize < sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0020)) return E_INVALIDARG;
        auto* ef = static_cast<D3D12DDI_EXTENDED_FEATURES_FUNCS_0020*>(pTable);
        ef->pfnGetSupportedExtendedFeatures = Vk12GetSupportedExtendedFeatures;
        ef->pfnGetSupportedExtendedFeatureVersions = Vk12GetSupportedExtendedFeatureVersions;
        ef->pfnEnableExtendedFeature = Vk12EnableExtendedFeature;
        if (tableSize >= sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0021)) {
            static_cast<D3D12DDI_EXTENDED_FEATURES_FUNCS_0021*>(pTable)->pfnSetExtendedFeatureCallbacks = Vk12SetExtendedFeatureCallbacks;
        }
        return S_OK;
    }
    default:
        return E_NOTIMPL;
    }
}
