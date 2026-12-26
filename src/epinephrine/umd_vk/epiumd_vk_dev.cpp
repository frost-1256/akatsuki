// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - WDDM 2.0 device implementation.

#include "epiumd_vk_dev.h"

#include <new>
#include <stdio.h>
#include <algorithm>

namespace {

static const uint64_t EPI_VK_RING_SIZE = 8ULL * 1024ULL * 1024ULL; // 8 MB dynamic/staging ring (Turnip BOs live in 256 MB Aperture)
static const ULONG EPI_VK_SHADER_MAGIC = 0x534B5645u;               // 'EVKS'

// Safe fallback stubs for any infrequent DDI slot not explicitly implemented.
static SIZE_T APIENTRY EpiVkStubSize() { return 64; }
static void APIENTRY EpiVkStubVoid() {}
static HRESULT APIENTRY EpiVkStubOk() { return S_OK; }
static HRESULT APIENTRY EpiVkStubNotImpl() { return E_NOTIMPL; }

static HRESULT EpiVkMakeResident(EpiVkDevice* d, D3DKMT_HANDLE hAlloc)
{
    if (!d->hPagingQueue || !d->kt->pfnMakeResidentCb || !hAlloc) return S_FALSE;
    D3DDDI_MAKERESIDENT mr = {};
    mr.hPagingQueue = d->hPagingQueue;
    mr.NumAllocations = 1;
    mr.AllocationList = &hAlloc;
    mr.Flags.MustSucceed = 1;
    HRESULT hr = d->kt->pfnMakeResidentCb(d->hRtDevice.handle, &mr);
    if (hr == E_PENDING) {
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
        w.ObjectCount = 1;
        w.ObjectHandleArray = &d->hPagingFence;
        w.FenceValueArray = &mr.PagingFenceValue;
        hr = d->kt->pfnWaitForSynchronizationObjectFromCpuCb(d->hRtDevice.handle, &w);
        if (SUCCEEDED(hr)) hr = S_OK;
    }
    return hr;
}

static HRESULT EpiVkMapGpuVa(EpiVkDevice* d, D3DKMT_HANDLE hAlloc, ULONG sizeBytes, BOOL writable,
                             D3DGPU_VIRTUAL_ADDRESS* pVa)
{
    *pVa = 0;
    if (!d->hPagingQueue || !d->kt->pfnMapGpuVirtualAddressCb || !hAlloc || !sizeBytes) return S_FALSE;
    D3DDDI_MAPGPUVIRTUALADDRESS m = {};
    m.hPagingQueue = d->hPagingQueue;
    m.hAllocation = hAlloc;
    m.SizeInPages = (sizeBytes + 0xFFFu) / 0x1000u;
    m.Protection.Write = writable ? 1u : 0u;
    HRESULT hr = d->kt->pfnMapGpuVirtualAddressCb(d->hRtDevice.handle, &m);
    if (hr == E_PENDING) {
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {};
        w.ObjectCount = 1;
        w.ObjectHandleArray = &d->hPagingFence;
        w.FenceValueArray = &m.PagingFenceValue;
        hr = d->kt->pfnWaitForSynchronizationObjectFromCpuCb(d->hRtDevice.handle, &w);
        if (SUCCEEDED(hr)) hr = S_OK;
    }
    if (SUCCEEDED(hr)) *pVa = m.VirtualAddress;
    return hr;
}

static uint32_t FindMemType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t typeBits, VkMemoryPropertyFlags req)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & req) == req) return i;
    }
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if (typeBits & (1u << i)) return i;
    }
    return 0;
}

static uint32_t MipDim(uint32_t v, uint32_t m) { v >>= m; return v ? v : 1u; }

static UINT CalcRowPitch(const EpiVkResource* r, UINT mip)
{
    if (r->isBuffer) return r->width;
    const UINT w = MipDim(r->width, mip);
    return ((w + r->fmtInfo.blockW - 1u) / r->fmtInfo.blockW) * r->fmtInfo.blockBytes;
}

static UINT CalcRows(const EpiVkResource* r, UINT mip)
{
    if (r->isBuffer || r->dim == D3D10DDIRESOURCE_TEXTURE1D) return 1u;
    const UINT h = MipDim(r->height, mip);
    return (h + r->fmtInfo.blockH - 1u) / r->fmtInfo.blockH;
}

static UINT CalcDepth(const EpiVkResource* r, UINT mip)
{
    return (r->dim == D3D10DDIRESOURCE_TEXTURE3D) ? MipDim(r->depth, mip) : 1u;
}

// Row pitch for copies through our own ring/staging memory. A6xx can only copy a linear surface in one go when its
// pitch is 64-byte aligned; otherwise Turnip needs several passes or even one blit per row.
static UINT StagingRowPitch(const EpiVkResource* r, UINT rowBytes)
{
    const UINT bb = r->fmtInfo.blockBytes;
    return (bb != 0 && 64u % bb == 0) ? ((rowBytes + 63u) & ~63u) : rowBytes;
}

static UINT PitchToTexels(const EpiVkResource* r, UINT pitch)
{
    return pitch / r->fmtInfo.blockBytes * r->fmtInfo.blockW;
}

static HMODULE g_IcdMod = nullptr;

static bool LoadVulkanFuncs(EpiVkFuncs& f)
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

#define LOAD_INST(name) d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.pfnGipa(d->instance, "vk" #name))
#define LOAD_DEV(name)  d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.GetDeviceProcAddr(d->dev, "vk" #name))

static void EnsureCmd(EpiVkDevice* d);
static void EndRendering(EpiVkDevice* d);
static void SubmitAndWait(EpiVkDevice* d, bool markOpenedDirty);

static const uint64_t EPI_VK_WAIT_NS = 5000000000ULL;

// What EpiVkGpuUsable found out in this process: 0 not known, 1 the GPU works, 2 it does not.
static SRWLOCK g_ProbeLock = SRWLOCK_INIT;
static volatile LONG g_ProbeState = 0;

static uint64_t NowUs()
{
    static LARGE_INTEGER s_Freq = {};
    if (s_Freq.QuadPart == 0) QueryPerformanceFrequency(&s_Freq);
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    return (uint64_t)(now.QuadPart / s_Freq.QuadPart) * 1000000ULL +
           (uint64_t)(now.QuadPart % s_Freq.QuadPart) * 1000000ULL / (uint64_t)s_Freq.QuadPart;
}

// Upper edge of the bucket that holds the given share of the submits, in microseconds
static uint32_t LatencyPercentile(const EpiVkLatency& l, uint32_t perMille)
{
    const uint64_t want = ((uint64_t)l.count * perMille + 999u) / 1000u;
    uint64_t seen = 0;
    for (uint32_t i = 0; i + 1u < EpiVkLatency::c_Buckets; ++i) {
        seen += l.bucket[i];
        if (seen >= want) return EpiVkLatency::c_EdgeUs[i];
    }
    return l.maxUs;
}

static void LogLatency(EpiVkDevice* d)
{
    const EpiVkLatency& l = d->latency;
    if (l.count == 0) return;
    EpiVkLog("submit latency n=%u p50<%u p95<%u p99<%u p999<%u max=%u us, >50ms=%u", l.count, LatencyPercentile(l, 500),
             LatencyPercentile(l, 950), LatencyPercentile(l, 990), LatencyPercentile(l, 999), l.maxUs, l.over50Ms);
}

static void CountLatency(EpiVkDevice* d, uint64_t us)
{
    EpiVkLatency& l = d->latency;
    uint32_t i = 0;
    while (i + 1u < EpiVkLatency::c_Buckets && us >= EpiVkLatency::c_EdgeUs[i]) ++i;
    ++l.bucket[i];
    ++l.count;
    l.maxUs = std::max(l.maxUs, (uint32_t)std::min<uint64_t>(us, 0xFFFFFFFFu));
    if (us >= 50000u) {
        ++l.over50Ms;
        EpiVkLog("SlowSubmit #%ld %llums draws=%ld clears=%ld copies=%ld",
                 d->cntSubmits, (unsigned long long)(us / 1000u), d->cntDraws, d->cntClears, d->cntCopies);
    }
    const ULONGLONG tick = GetTickCount64();
    if (tick - d->latencyLogged >= 60000u) {
        d->latencyLogged = tick;
        LogLatency(d);
    }
}

template <typename Fn> struct EpiVkNop;
template <typename R, typename... A> struct EpiVkNop<R(VKAPI_PTR*)(A...)> {
    static R VKAPI_CALL Call(A...) { return R(); }
};
#define STUB_DEV(name) d->vk.name = &EpiVkNop<PFN_vk##name>::Call

static void LoseDevice(EpiVkDevice* d, const char* where, VkResult vr, uint64_t us, bool gpuPending)
{
    EpiVkLog("%s failed: %d after %llums, GPU %s -> DEVICE_REMOVED", where, (int)vr, (unsigned long long)(us / 1000u),
             gpuPending ? "may still be busy (nothing is freed until its fence completes)" : "idle");
    d->deviceLost = true;
    if (gpuPending) {
        d->gpuPending = true;
        d->vkLive = d->vk;
        STUB_DEV(DestroyDevice);
        STUB_DEV(DestroyCommandPool);
        STUB_DEV(ResetCommandPool);
        STUB_DEV(DestroyFence);
        STUB_DEV(FreeMemory);
        STUB_DEV(UnmapMemory);
        STUB_DEV(DestroyBuffer);
        STUB_DEV(DestroyBufferView);
        STUB_DEV(DestroyImage);
        STUB_DEV(DestroyImageView);
        STUB_DEV(DestroySampler);
        STUB_DEV(DestroyShaderModule);
        STUB_DEV(DestroyDescriptorSetLayout);
        STUB_DEV(DestroyPipelineLayout);
        STUB_DEV(DestroyPipeline);
        STUB_DEV(DestroyDescriptorPool);
        STUB_DEV(ResetDescriptorPool);
        d->vk.DestroyInstance = &EpiVkNop<PFN_vkDestroyInstance>::Call;
    }
    InterlockedCompareExchange(&g_ProbeState, 0, 1);   // the next adapter tests the GPU again
    if (d->ready) d->um->pfnSetErrorCb(d->hRtCoreLayer, D3DDDIERR_DEVICEREMOVED);
}

// True when no GPU work can refer to the device's objects any more. A fence that completes late makes the rest
// of the teardown normal again.
static bool GpuIdle(EpiVkDevice* d, uint64_t timeoutNs)
{
    if (!d->gpuPending) return true;
    if (d->vk.WaitForFences(d->dev, 1, &d->fence, VK_TRUE, timeoutNs) != VK_SUCCESS) return false;
    EpiVkLog("lost device: the GPU has finished, objects are freed again");
    d->vk = d->vkLive;
    d->gpuPending = false;
    return true;
}

// Ends, submits and waits for the current command buffer.
static bool SubmitCmd(EpiVkDevice* d, const char* where)
{
    VkResult vr = d->vk.EndCommandBuffer(d->cmd);
    d->cmdRecording = false;
    if (vr != VK_SUCCESS) { LoseDevice(d, where, vr, 0, false); return false; }
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &d->cmd;
    d->vk.ResetFences(d->dev, 1, &d->fence);
    const uint64_t t0 = NowUs();
    vr = d->vk.QueueSubmit(d->queue, 1, &si, d->fence);
    // A failed submit may have queued a part of the command buffer, without a fence.
    if (vr != VK_SUCCESS) { LoseDevice(d, where, vr, NowUs() - t0, true); return false; }
    vr = d->vk.WaitForFences(d->dev, 1, &d->fence, VK_TRUE, EPI_VK_WAIT_NS);
    const uint64_t us = NowUs() - t0;
    if (vr != VK_SUCCESS) {
        // Any non-VK_SUCCESS wait (including a fast VK_ERROR_DEVICE_LOST before GPU completion) leaves
        // completion unconfirmed, so retain objects until GpuIdle() confirms the fence or teardown exits.
        LoseDevice(d, where, vr, us, true);
        return false;
    }
    ++d->completedSubmit;
    ++d->cntSubmits;
    CountLatency(d, us);
    return true;
}

static bool InitVulkanDevice(EpiVkDevice* d)
{
    if (!LoadVulkanFuncs(d->vk)) return false;

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "epiumd_vk";
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &app;
    VkResult vr = d->vk.CreateInstance(&ici, nullptr, &d->instance);
    if (vr != VK_SUCCESS) { EpiVkLog("vkCreateInstance -> %d", (int)vr); return false; }

    LOAD_INST(DestroyInstance);
    LOAD_INST(EnumeratePhysicalDevices);
    LOAD_INST(GetPhysicalDeviceProperties);
    LOAD_INST(GetPhysicalDeviceFeatures);
    LOAD_INST(GetPhysicalDeviceMemoryProperties);
    LOAD_INST(GetPhysicalDeviceQueueFamilyProperties);
    LOAD_INST(CreateDevice);
    LOAD_INST(GetDeviceProcAddr);

    uint32_t pdCount = 4;
    VkPhysicalDevice pds[4] = {};
    vr = d->vk.EnumeratePhysicalDevices(d->instance, &pdCount, pds);
    if ((vr != VK_SUCCESS && vr != VK_INCOMPLETE) || pdCount == 0) {
        EpiVkLog("vkEnumeratePhysicalDevices -> %d count=%u", (int)vr, pdCount);
        return false;
    }
    d->physDev = pds[0];
    d->vk.GetPhysicalDeviceProperties(d->physDev, &d->physProps);
    d->vk.GetPhysicalDeviceFeatures(d->physDev, &d->physFeats);
    d->vk.GetPhysicalDeviceMemoryProperties(d->physDev, &d->memProps);

    uint32_t qfCount = 8;
    VkQueueFamilyProperties qfp[8] = {};
    d->vk.GetPhysicalDeviceQueueFamilyProperties(d->physDev, &qfCount, qfp);
    d->queueFamily = 0;
    for (uint32_t i = 0; i < qfCount; ++i) {
        if (qfp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { d->queueFamily = i; break; }
    }

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = d->queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    f13.dynamicRendering = VK_TRUE;

    VkPhysicalDeviceFeatures enFeats = {};
    enFeats.independentBlend = d->physFeats.independentBlend;
    enFeats.dualSrcBlend = d->physFeats.dualSrcBlend;
    enFeats.samplerAnisotropy = d->physFeats.samplerAnisotropy;
    enFeats.depthClamp = d->physFeats.depthClamp;
    enFeats.fillModeNonSolid = d->physFeats.fillModeNonSolid;
    enFeats.imageCubeArray = d->physFeats.imageCubeArray;
    enFeats.logicOp = d->physFeats.logicOp;
    enFeats.fragmentStoresAndAtomics = d->physFeats.fragmentStoresAndAtomics;
    enFeats.vertexPipelineStoresAndAtomics = d->physFeats.vertexPipelineStoresAndAtomics;
    enFeats.shaderClipDistance = d->physFeats.shaderClipDistance;
    enFeats.shaderCullDistance = d->physFeats.shaderCullDistance;

    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.pNext = &f13;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.pEnabledFeatures = &enFeats;

    vr = d->vk.CreateDevice(d->physDev, &dci, nullptr, &d->dev);
    if (vr != VK_SUCCESS) { EpiVkLog("vkCreateDevice -> %d", (int)vr); return false; }

    LOAD_DEV(DestroyDevice);
    LOAD_DEV(GetDeviceQueue);
    LOAD_DEV(DeviceWaitIdle);
    LOAD_DEV(QueueSubmit);
    LOAD_DEV(QueueWaitIdle);
    LOAD_DEV(CreateCommandPool);
    LOAD_DEV(DestroyCommandPool);
    LOAD_DEV(ResetCommandPool);
    LOAD_DEV(AllocateCommandBuffers);
    LOAD_DEV(BeginCommandBuffer);
    LOAD_DEV(EndCommandBuffer);
    LOAD_DEV(CreateFence);
    LOAD_DEV(DestroyFence);
    LOAD_DEV(WaitForFences);
    LOAD_DEV(ResetFences);
    LOAD_DEV(GetFenceStatus);
    LOAD_DEV(AllocateMemory);
    LOAD_DEV(FreeMemory);
    LOAD_DEV(MapMemory);
    LOAD_DEV(UnmapMemory);
    LOAD_DEV(CreateBuffer);
    LOAD_DEV(DestroyBuffer);
    LOAD_DEV(GetBufferMemoryRequirements);
    LOAD_DEV(BindBufferMemory);
    LOAD_DEV(CreateBufferView);
    LOAD_DEV(DestroyBufferView);
    LOAD_DEV(CreateImage);
    LOAD_DEV(DestroyImage);
    LOAD_DEV(GetImageMemoryRequirements);
    LOAD_DEV(BindImageMemory);
    LOAD_DEV(CreateImageView);
    LOAD_DEV(DestroyImageView);
    LOAD_DEV(CreateSampler);
    LOAD_DEV(DestroySampler);
    LOAD_DEV(CreateShaderModule);
    LOAD_DEV(DestroyShaderModule);
    LOAD_DEV(CreateDescriptorSetLayout);
    LOAD_DEV(DestroyDescriptorSetLayout);
    LOAD_DEV(CreatePipelineLayout);
    LOAD_DEV(DestroyPipelineLayout);
    LOAD_DEV(CreateGraphicsPipelines);
    LOAD_DEV(DestroyPipeline);
    LOAD_DEV(CreateDescriptorPool);
    LOAD_DEV(DestroyDescriptorPool);
    LOAD_DEV(ResetDescriptorPool);
    LOAD_DEV(AllocateDescriptorSets);
    LOAD_DEV(UpdateDescriptorSets);
    LOAD_DEV(CmdPipelineBarrier);
    LOAD_DEV(CmdClearColorImage);
    LOAD_DEV(CmdClearDepthStencilImage);
    LOAD_DEV(CmdClearAttachments);
    LOAD_DEV(CmdCopyBuffer);
    LOAD_DEV(CmdCopyImage);
    LOAD_DEV(CmdCopyBufferToImage);
    LOAD_DEV(CmdCopyImageToBuffer);
    LOAD_DEV(CmdFillBuffer);
    LOAD_DEV(CmdBlitImage);
    LOAD_DEV(CmdBeginRendering);
    LOAD_DEV(CmdEndRendering);
    LOAD_DEV(CmdBindPipeline);
    LOAD_DEV(CmdBindDescriptorSets);
    LOAD_DEV(CmdBindVertexBuffers);
    LOAD_DEV(CmdBindIndexBuffer);
    LOAD_DEV(CmdSetViewport);
    LOAD_DEV(CmdSetScissor);
    LOAD_DEV(CmdSetBlendConstants);
    LOAD_DEV(CmdSetStencilReference);
    LOAD_DEV(CmdDraw);
    LOAD_DEV(CmdDrawIndexed);

    d->vk.GetDeviceQueue(d->dev, d->queueFamily, 0, &d->queue);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    cpci.queueFamilyIndex = d->queueFamily;
    if (d->vk.CreateCommandPool(d->dev, &cpci, nullptr, &d->cmdPool) != VK_SUCCESS) return false;

    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbai.commandPool = d->cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (d->vk.AllocateCommandBuffers(d->dev, &cbai, &d->cmd) != VK_SUCCESS) return false;

    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (d->vk.CreateFence(d->dev, &fci, nullptr, &d->fence) != VK_SUCCESS) return false;

    VkDescriptorPoolSize poolSizes[] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096 },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4096 },
        { VK_DESCRIPTOR_TYPE_SAMPLER, 4096 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1024 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1024 },
    };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dpci.maxSets = 2048;
    dpci.poolSizeCount = (uint32_t)(sizeof(poolSizes) / sizeof(poolSizes[0]));
    dpci.pPoolSizes = poolSizes;
    if (d->vk.CreateDescriptorPool(d->dev, &dpci, nullptr, &d->descPool) != VK_SUCCESS) return false;

    // Allocate persistently mapped 16 MB ring buffer for dynamic constants/vertices/staging
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = EPI_VK_RING_SIZE;
    bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (d->vk.CreateBuffer(d->dev, &bci, nullptr, &d->ringBuf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr = {};
    d->vk.GetBufferMemoryRequirements(d->dev, d->ringBuf, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (d->vk.AllocateMemory(d->dev, &mai, nullptr, &d->ringMem) != VK_SUCCESS) return false;
    if (d->vk.BindBufferMemory(d->dev, d->ringBuf, d->ringMem, 0) != VK_SUCCESS) return false;
    void* mapped = nullptr;
    if (d->vk.MapMemory(d->dev, d->ringMem, 0, EPI_VK_RING_SIZE, 0, &mapped) != VK_SUCCESS || !mapped) return false;
    d->ringMapped = static_cast<uint8_t*>(mapped);
    d->ringSize = EPI_VK_RING_SIZE;
    d->ringPos = 0;

    // Dummy 256-byte zeroed buffer + texel buffer view
    VkBufferCreateInfo dbci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    dbci.size = 256;
    dbci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    if (d->vk.CreateBuffer(d->dev, &dbci, nullptr, &d->dummyBuf) != VK_SUCCESS) return false;
    d->vk.GetBufferMemoryRequirements(d->dev, d->dummyBuf, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (d->vk.AllocateMemory(d->dev, &mai, nullptr, &d->dummyBufMem) != VK_SUCCESS) return false;
    if (d->vk.BindBufferMemory(d->dev, d->dummyBuf, d->dummyBufMem, 0) != VK_SUCCESS) return false;
    mapped = nullptr;
    if (d->vk.MapMemory(d->dev, d->dummyBufMem, 0, 256, 0, &mapped) == VK_SUCCESS && mapped) {
        memset(mapped, 0, 256);
        d->vk.UnmapMemory(d->dev, d->dummyBufMem);
    }
    VkBufferViewCreateInfo dbvci = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
    dbvci.buffer = d->dummyBuf;
    dbvci.format = VK_FORMAT_R32G32B32A32_SFLOAT;
    dbvci.offset = 0;
    dbvci.range = 256;
    if (d->vk.CreateBufferView(d->dev, &dbvci, nullptr, &d->dummyBufView) != VK_SUCCESS) return false;

    // Dummy 1x1 RGBA image (initialized to 0 and transitioned to SHADER_READ_ONLY_OPTIMAL!)
    VkImageCreateInfo dici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    dici.imageType = VK_IMAGE_TYPE_2D;
    dici.format = VK_FORMAT_R8G8B8A8_UNORM;
    dici.extent = { 1, 1, 1 };
    dici.mipLevels = 1;
    dici.arrayLayers = 1;
    dici.samples = VK_SAMPLE_COUNT_1_BIT;
    dici.tiling = VK_IMAGE_TILING_OPTIMAL;
    dici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    dici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (d->vk.CreateImage(d->dev, &dici, nullptr, &d->dummyImg) != VK_SUCCESS) return false;
    d->vk.GetImageMemoryRequirements(d->dev, d->dummyImg, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (d->vk.AllocateMemory(d->dev, &mai, nullptr, &d->dummyImgMem) != VK_SUCCESS) return false;
    if (d->vk.BindImageMemory(d->dev, d->dummyImg, d->dummyImgMem, 0) != VK_SUCCESS) return false;

    VkImageViewCreateInfo dvci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    dvci.image = d->dummyImg;
    dvci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    dvci.format = VK_FORMAT_R8G8B8A8_UNORM;
    dvci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (d->vk.CreateImageView(d->dev, &dvci, nullptr, &d->dummyImgView) != VK_SUCCESS) return false;

    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (d->vk.CreateSampler(d->dev, &sci, nullptr, &d->dummySampler) != VK_SUCCESS) return false;

    // Clear dummyImg and transition it to SHADER_READ_ONLY_OPTIMAL once at startup
    EnsureCmd(d);
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b1.image = d->dummyImg;
    b1.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    d->vk.CmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b1);
    VkClearColorValue zc = {};
    VkImageSubresourceRange zrng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    d->vk.CmdClearColorImage(d->cmd, d->dummyImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zc, 1, &zrng);
    VkImageMemoryBarrier b2 = b1;
    b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    d->vk.CmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b2);

    // Let the GPU write a value that is new for this device. The KMD completes fences even when it cannot run anything
    // (GMU not started yet, or stopped after an error), so a completed fence alone does not prove that the GPU works.
    LARGE_INTEGER qpc = {};
    QueryPerformanceCounter(&qpc);
    const uint32_t magic = (uint32_t)qpc.QuadPart ^ GetCurrentProcessId();
    volatile uint32_t* probe = reinterpret_cast<volatile uint32_t*>(d->ringMapped);
    for (int i = 0; i < 16; ++i) probe[i] = ~magic;
    d->vk.CmdFillBuffer(d->cmd, d->ringBuf, 0, 64, magic);
    VkMemoryBarrier hb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    d->vk.CmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &hb, 0, nullptr, 0, nullptr);
    SubmitAndWait(d, false);
    if (d->deviceLost) return false;
    for (int i = 0; i < 16; ++i) {
        const uint32_t got = probe[i];
        if (got == magic) continue;
        EpiVkLog("GPU self-test failed: word %d is 0x%08X, not 0x%08X", i, got, magic);
        return false;
    }

    EpiVkLog("Vulkan ready: %s api=0x%X dualSrc=%u", d->physProps.deviceName, d->physProps.apiVersion,
             d->physFeats.dualSrcBlend);
    return true;
}

static void EnsureCmd(EpiVkDevice* d)
{
    if (d->cmdRecording || d->deviceLost) return;
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (d->vk.BeginCommandBuffer(d->cmd, &bi) == VK_SUCCESS) {
        d->cmdRecording = true;
    }
}

static void EndRendering(EpiVkDevice* d)
{
    if (!d->inRendering) return;
    d->vk.CmdEndRendering(d->cmd);
    d->inRendering = false;
}

static void EmitMemoryBarrier(EpiVkDevice* d)
{
    EndRendering(d);
    EnsureCmd(d);
    if (!d->cmdRecording) return;
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    d->vk.CmdPipelineBarrier(d->cmd,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0, 1, &mb, 0, nullptr, 0, nullptr);
}

static void TransitionImage(EpiVkDevice* d, EpiVkResource* r, VkImageLayout newLayout)
{
    // P0 fix: ALWAYS exit active dynamic rendering before any layout transition or transfer/clear!
    EndRendering(d);
    if (!r || r->b.img == VK_NULL_HANDLE || d->deviceLost) return;
    EnsureCmd(d);
    if (!d->cmdRecording) return;

    // Even when layout is unchanged, emit a memory barrier so back-to-back writes/transfers serialize properly.
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.oldLayout = r->b.layout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = r->b.img;
    b.subresourceRange.aspectMask = r->fmtInfo.aspect;
    b.subresourceRange.baseMipLevel = 0;
    b.subresourceRange.levelCount = r->mipLevels;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = r->arraySize;
    b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    d->vk.CmdPipelineBarrier(d->cmd,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0, 0, nullptr, 0, nullptr, 1, &b);
    r->b.layout = newLayout;
}

static void FlushRingBuffersToPersistent(EpiVkDevice* d)
{
    for (EpiVkResource* r : d->ringBackedBuffers) {
        if (!r) continue;
        if (r->b.inRing && r->b.activeBuf == d->ringBuf && r->b.bufMapped && d->ringMapped &&
            r->b.activeOffset + r->b.bufSize <= d->ringSize) {
            memcpy(r->b.bufMapped, d->ringMapped + r->b.activeOffset, (size_t)r->b.bufSize);
        }
        r->b.activeBuf = r->b.buf;
        r->b.activeOffset = 0;
        r->b.inRing = false;
    }
    d->ringBackedBuffers.clear();
}

static void DestroyRingBufViews(EpiVkDevice* d)
{
    for (VkBufferView bv : d->ringBufViews) d->vk.DestroyBufferView(d->dev, bv, nullptr);
    d->ringBufViews.clear();
}

// A buffer written with MAP_WRITE_DISCARD or a full UpdateSubresource lives in the ring until the next submit. A typed
// buffer SRV has to read it from there, like vertex, index and constant buffers do; v->bufView covers the persistent
// buffer and still shows the previous contents. Direct2D passes its glyph bitmaps this way, once per glyph run.
static VkBufferView ActiveTexelBufferView(EpiVkDevice* d, const EpiVkView* v)
{
    if (!v || !v->res) return VK_NULL_HANDLE;
    const EpiVkResBody& b = v->res->b;
    if (v->bufView == VK_NULL_HANDLE || !b.inRing || b.activeBuf != d->ringBuf) return v->bufView;
    const uint64_t off = (uint64_t)v->bufFirstElem * v->fmtInfo.blockBytes;
    const uint64_t len = (uint64_t)v->bufNumElems * v->fmtInfo.blockBytes;
    VkBufferViewCreateInfo bvci = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
    bvci.buffer = d->ringBuf;
    bvci.format = v->fmtInfo.vkFmt;
    bvci.offset = b.activeOffset + off;
    bvci.range = std::min<uint64_t>(len, b.bufSize - off);
    VkBufferView bv = VK_NULL_HANDLE;
    if (d->vk.CreateBufferView(d->dev, &bvci, nullptr, &bv) != VK_SUCCESS) return VK_NULL_HANDLE;
    d->ringBufViews.push_back(bv);
    return bv;
}

static void MarkBufferInRing(EpiVkDevice* d, EpiVkResource* r, uint64_t off)
{
    r->b.activeBuf = d->ringBuf;
    r->b.activeOffset = off;
    if (!r->b.inRing) {
        r->b.inRing = true;
        d->ringBackedBuffers.push_back(r);
    }
}

static uint64_t RingAlloc(EpiVkDevice* d, uint64_t bytes, uint64_t align, uint8_t** outPtr)
{
    *outPtr = nullptr;
    if (d->deviceLost || !d->ringMapped || bytes == 0 || bytes > d->ringSize) return 0;
    const uint64_t a = std::max<uint64_t>(align, 256ULL);
    uint64_t off = (d->ringPos + a - 1ULL) & ~(a - 1ULL);
    if (off + bytes > d->ringSize) {
        SubmitAndWait(d, false);
        if (d->deviceLost) return 0;
        off = 0;
        if (bytes > d->ringSize) return 0;
    }
    d->ringPos = off + bytes;
    *outPtr = d->ringMapped + off;
    return off;
}

// Syncs KMD linear buffer (primary/shared/GDI) -> internal OPTIMAL VkImage before reading.
static void SyncKmdToImage(EpiVkDevice* d, EpiVkResource* r)
{
    EndRendering(d);
    if (!r || !r->b.kmdDirtyToImg || r->b.img == VK_NULL_HANDLE || !r->b.hAlloc || d->deviceLost) return;

    const UINT bb = r->fmtInfo.blockBytes;
    const UINT bh = r->fmtInfo.blockH;
    const UINT rows = CalcRows(r, 0);
    const UINT rowBytes = CalcRowPitch(r, 0);
    if (bb == 0 || r->b.kmdPitch < rowBytes) return;
    const uint64_t bytes = (uint64_t)r->b.kmdPitch * (uint64_t)rows;
    if (bytes == 0 || bytes > r->b.kmdBytes) return;
    const UINT rowTexels = PitchToTexels(r, r->b.kmdPitch);

    if (!r->b.kmdCached && r->b.kmdBuf != VK_NULL_HANDLE) {
        // Zero-copy GPU read directly from Epinephrine process GpuMmu VA!
        TransitionImage(d, r, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if (!d->cmdRecording) return;
        VkBufferImageCopy reg = {};
        reg.bufferOffset = 0;
        reg.bufferRowLength = rowTexels;
        reg.bufferImageHeight = rows * bh;
        reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        reg.imageExtent = { r->width, r->height, 1 };
        d->vk.CmdCopyBufferToImage(d->cmd, r->b.kmdBuf, r->b.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        r->b.kmdDirtyToImg = false;
        return;
    }

    // Cached KMD surface (e.g. GDI window bitmap or WARP shared surface): read via CPU Lock2 -> WC ring in <=1 MB strips!
    D3DDDICB_LOCK2 lk = {};
    lk.hAllocation = r->b.hAlloc;
    void* srcPtr = r->b.kmdLockPtr;
    bool tempLock = false;
    if (!srcPtr) {
        if (SUCCEEDED(d->kt->pfnLock2Cb(d->hRtDevice.handle, &lk)) && lk.pData) {
            srcPtr = lk.pData;
            tempLock = true;
        }
    }
    if (srcPtr) {
        const UINT ringPitch = StagingRowPitch(r, rowBytes);
        const UINT maxStripBytes = 4u * 1024u * 1024u;
        const UINT stripBlockRows = std::max<UINT>(1u, maxStripBytes / ringPitch);
        const uint8_t* srcBytes = static_cast<const uint8_t*>(srcPtr);
        bool allOk = true;
        for (UINT yRow = 0; yRow < rows; yRow += stripBlockRows) {
            const UINT curBlockRows = std::min<UINT>(stripBlockRows, rows - yRow);
            const uint64_t stripBytes = (uint64_t)ringPitch * (uint64_t)curBlockRows;
            uint8_t* dstPtr = nullptr;
            const uint64_t off = RingAlloc(d, stripBytes, 256, &dstPtr);
            if (!dstPtr) { allOk = false; break; }
            for (UINT y = 0; y < curBlockRows; ++y) {
                memcpy(dstPtr + (uint64_t)y * ringPitch, srcBytes + (uint64_t)(yRow + y) * r->b.kmdPitch, rowBytes);
            }
            TransitionImage(d, r, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            if (!d->cmdRecording) { allOk = false; break; }
            const UINT yPx = yRow * bh;
            const UINT hPx = std::min<UINT>(curBlockRows * bh, r->height - yPx);
            VkBufferImageCopy reg = {};
            reg.bufferOffset = off;
            reg.bufferRowLength = PitchToTexels(r, ringPitch);
            reg.bufferImageHeight = curBlockRows * bh;
            reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            reg.imageOffset = { 0, (int32_t)yPx, 0 };
            reg.imageExtent = { r->width, hPx, 1 };
            d->vk.CmdCopyBufferToImage(d->cmd, d->ringBuf, r->b.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        }
        if (allOk) r->b.kmdDirtyToImg = false;
        if (tempLock) {
            D3DDDICB_UNLOCK2 ul = {};
            ul.hAllocation = r->b.hAlloc;
            (void)d->kt->pfnUnlock2Cb(d->hRtDevice.handle, &ul);
        }
    }
}

// Syncs internal OPTIMAL VkImage -> KMD linear buffer (primary/shared) before Present/Flush/Resolve.
static void SyncImageToKmd(EpiVkDevice* d, EpiVkResource* r)
{
    EndRendering(d);
    if (!r || !r->b.imgDirtyToKmd || r->b.img == VK_NULL_HANDLE || !r->b.hAlloc || d->deviceLost) return;

    const UINT bb = r->fmtInfo.blockBytes;
    const UINT bh = r->fmtInfo.blockH;
    const UINT rows = CalcRows(r, 0);
    const UINT rowBytes = CalcRowPitch(r, 0);
    if (bb == 0 || r->b.kmdPitch < rowBytes) return;
    const uint64_t bytes = (uint64_t)r->b.kmdPitch * (uint64_t)rows;
    if (bytes == 0 || bytes > r->b.kmdBytes) return;
    const UINT rowTexels = PitchToTexels(r, r->b.kmdPitch);

    if (!r->b.kmdCached && r->b.kmdBuf != VK_NULL_HANDLE) {
        // Zero-copy GPU write directly to Epinephrine VidMem / Aperture GpuMmu VA!
        TransitionImage(d, r, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (!d->cmdRecording) return;
        VkBufferImageCopy reg = {};
        reg.bufferOffset = 0;
        reg.bufferRowLength = rowTexels;
        reg.bufferImageHeight = rows * bh;
        reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        reg.imageExtent = { r->width, r->height, 1 };
        d->vk.CmdCopyImageToBuffer(d->cmd, r->b.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, r->b.kmdBuf, 1, &reg);
        r->b.imgDirtyToKmd = false;
        return;
    }

    // Cached KMD surface (or fallback when kmdBuf import unavailable): copy to ring in <=4 MB strips -> wait -> memcpy to Lock2
    const UINT ringPitch = StagingRowPitch(r, rowBytes);
    const UINT maxStripBytes = 4u * 1024u * 1024u;
    const UINT stripBlockRows = std::max<UINT>(1u, maxStripBytes / ringPitch);
    D3DDDICB_LOCK2 lk = {};
    lk.hAllocation = r->b.hAlloc;
    if (FAILED(d->kt->pfnLock2Cb(d->hRtDevice.handle, &lk)) || !lk.pData) return;
    uint8_t* kmdDst = static_cast<uint8_t*>(lk.pData);
    bool allOk = true;
    for (UINT yRow = 0; yRow < rows; yRow += stripBlockRows) {
        const UINT curBlockRows = std::min<UINT>(stripBlockRows, rows - yRow);
        const uint64_t stripBytes = (uint64_t)ringPitch * (uint64_t)curBlockRows;
        uint8_t* dstPtr = nullptr;
        const uint64_t off = RingAlloc(d, stripBytes, 256, &dstPtr);
        if (!dstPtr) { allOk = false; break; }
        TransitionImage(d, r, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (!d->cmdRecording) { allOk = false; break; }
        const UINT yPx = yRow * bh;
        const UINT hPx = std::min<UINT>(curBlockRows * bh, r->height - yPx);
        VkBufferImageCopy reg = {};
        reg.bufferOffset = off;
        reg.bufferRowLength = PitchToTexels(r, ringPitch);
        reg.bufferImageHeight = curBlockRows * bh;
        reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        reg.imageOffset = { 0, (int32_t)yPx, 0 };
        reg.imageExtent = { r->width, hPx, 1 };
        d->vk.CmdCopyImageToBuffer(d->cmd, r->b.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->ringBuf, 1, &reg);

        EndRendering(d);
        if (!SubmitCmd(d, "SyncImageToKmd")) { allOk = false; break; }
        for (UINT y = 0; y < curBlockRows; ++y) {
            memcpy(kmdDst + (uint64_t)(yRow + y) * r->b.kmdPitch, dstPtr + (uint64_t)y * ringPitch, rowBytes);
        }
        FlushRingBuffersToPersistent(d);
        DestroyRingBufViews(d);
        d->vk.ResetCommandPool(d->dev, d->cmdPool, 0);
        d->vk.ResetDescriptorPool(d->dev, d->descPool, 0);
        d->ringPos = 0;
    }
    D3DDDICB_UNLOCK2 ul = {};
    ul.hAllocation = r->b.hAlloc;
    (void)d->kt->pfnUnlock2Cb(d->hRtDevice.handle, &ul);
    if (allOk) r->b.imgDirtyToKmd = false;
}

static void SubmitAndWait(EpiVkDevice* d, bool markOpenedDirty)
{
    EndRendering(d);
    if (d->deviceLost) {
        // Every DDI that destroys an object calls this first.
        (void)GpuIdle(d, 0);
        return;
    }
    if (d->cmdRecording) {
        if (!SubmitCmd(d, "SubmitAndWait")) return;

        // Preserve any ring-backed buffer slices into their persistent buffers BEFORE recycling the ring!
        FlushRingBuffersToPersistent(d);
        DestroyRingBufViews(d);
        d->vk.ResetCommandPool(d->dev, d->cmdPool, 0);
        d->vk.ResetDescriptorPool(d->dev, d->descPool, 0);
        d->ringPos = 0;
    }
    if (markOpenedDirty) {
        // Another process (GDI/app) may update opened shared surfaces between frames; preserve local dirty writes.
        for (EpiVkResource* r : d->kmdResources) {
            if (r && r->b.kmdOpened && !r->b.imgDirtyToKmd) r->b.kmdDirtyToImg = true;
        }
    }
}

static bool CreateInternalImage(EpiVkDevice* d, EpiVkResource* r)
{
    if (r->fmtInfo.vkFmt == VK_FORMAT_UNDEFINED) {
        EpiVkLog("Unsupported DXGI_FORMAT %u for %ux%u", (UINT)r->format, r->width, r->height);
        return false;
    }
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = (r->dim == D3D10DDIRESOURCE_TEXTURE1D) ? VK_IMAGE_TYPE_1D
                  : (r->dim == D3D10DDIRESOURCE_TEXTURE3D) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    if (r->dim == D3D10DDIRESOURCE_TEXTURECUBE) ici.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ici.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ici.format = r->fmtInfo.vkFmt;
    ici.extent = { r->width, r->height, r->depth };
    ici.mipLevels = r->mipLevels;
    ici.arrayLayers = r->arraySize;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (r->fmtInfo.aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
        ici.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (r->fmtInfo.blockW == 1)
        ici.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkResult vr = d->vk.CreateImage(d->dev, &ici, nullptr, &r->b.img);
    if (vr != VK_SUCCESS) {
        ici.flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (r->bindFlags & D3D10_DDI_BIND_RENDER_TARGET) ici.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (r->bindFlags & D3D10_DDI_BIND_DEPTH_STENCIL) ici.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        vr = d->vk.CreateImage(d->dev, &ici, nullptr, &r->b.img);
        if (vr != VK_SUCCESS) {
            EpiVkLog("vkCreateImage %ux%u fmt=%u(vk=%u) -> %d", r->width, r->height, (UINT)r->format,
                     (UINT)r->fmtInfo.vkFmt, (int)vr);
            return false;
        }
    }
    VkMemoryRequirements mr = {};
    d->vk.GetImageMemoryRequirements(d->dev, r->b.img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vr = d->vk.AllocateMemory(d->dev, &mai, nullptr, &r->b.imgMem);
    if (vr != VK_SUCCESS) {
        d->vk.DestroyImage(d->dev, r->b.img, nullptr);
        r->b.img = VK_NULL_HANDLE;
        return false;
    }
    if (d->vk.BindImageMemory(d->dev, r->b.img, r->b.imgMem, 0) != VK_SUCCESS) {
        d->vk.DestroyImage(d->dev, r->b.img, nullptr);
        d->vk.FreeMemory(d->dev, r->b.imgMem, nullptr);
        r->b.img = VK_NULL_HANDLE;
        r->b.imgMem = VK_NULL_HANDLE;
        return false;
    }
    r->b.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

static bool CreateImportedKmdBuffer(EpiVkDevice* d, EpiVkResource* r)
{
    if (!r->b.kmdGpuVa || !r->b.kmdBytes || r->b.kmdCached) return false;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = r->b.kmdBytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (d->vk.CreateBuffer(d->dev, &bci, nullptr, &r->b.kmdBuf) != VK_SUCCESS) return false;

    VkMemoryRequirements mr = {};
    d->vk.GetBufferMemoryRequirements(d->dev, r->b.kmdBuf, &mr);

    VkImportEpinephrineGpuVaInfoEPI imp = {};
    imp.sType = VK_STRUCTURE_TYPE_IMPORT_EPINEPHRINE_GPUVA_INFO_EPI;
    imp.gpu_va = r->b.kmdGpuVa;
    imp.size_bytes = r->b.kmdBytes;
    imp.cpu_ptr = nullptr;

    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.pNext = &imp;
    mai.allocationSize = std::max<uint64_t>(mr.size, r->b.kmdBytes);
    mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkResult vr = d->vk.AllocateMemory(d->dev, &mai, nullptr, &r->b.kmdMem);
    if (vr == VK_SUCCESS) vr = d->vk.BindBufferMemory(d->dev, r->b.kmdBuf, r->b.kmdMem, 0);
    if (vr != VK_SUCCESS) {
        EpiVkLog("ImportGpuVa va=0x%llX bytes=0x%X -> %d", (unsigned long long)r->b.kmdGpuVa, r->b.kmdBytes, (int)vr);
        if (r->b.kmdBuf) { d->vk.DestroyBuffer(d->dev, r->b.kmdBuf, nullptr); r->b.kmdBuf = VK_NULL_HANDLE; }
        if (r->b.kmdMem) { d->vk.FreeMemory(d->dev, r->b.kmdMem, nullptr); r->b.kmdMem = VK_NULL_HANDLE; }
        return false;
    }
    return true;
}

static bool CreateNativeBuffer(EpiVkDevice* d, EpiVkResource* r, uint64_t sizeBytes)
{
    const uint64_t allocSz = std::max<uint64_t>((sizeBytes + 255ULL) & ~255ULL, 256ULL);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = allocSz;
    bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (d->vk.CreateBuffer(d->dev, &bci, nullptr, &r->b.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr = {};
    d->vk.GetBufferMemoryRequirements(d->dev, r->b.buf, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (d->vk.AllocateMemory(d->dev, &mai, nullptr, &r->b.bufMem) != VK_SUCCESS) {
        d->vk.DestroyBuffer(d->dev, r->b.buf, nullptr);
        r->b.buf = VK_NULL_HANDLE;
        return false;
    }
    if (d->vk.BindBufferMemory(d->dev, r->b.buf, r->b.bufMem, 0) != VK_SUCCESS ||
        d->vk.MapMemory(d->dev, r->b.bufMem, 0, allocSz, 0, &r->b.bufMapped) != VK_SUCCESS || !r->b.bufMapped) {
        d->vk.DestroyBuffer(d->dev, r->b.buf, nullptr);
        d->vk.FreeMemory(d->dev, r->b.bufMem, nullptr);
        r->b.buf = VK_NULL_HANDLE;
        r->b.bufMem = VK_NULL_HANDLE;
        r->b.bufMapped = nullptr;
        return false;
    }
    memset(r->b.bufMapped, 0, (size_t)allocSz);
    r->b.bufSize = sizeBytes;
    r->b.activeBuf = r->b.buf;
    r->b.activeOffset = 0;
    r->b.inRing = false;
    return true;
}

static VkImageView RefreshImageView(EpiVkDevice* d, EpiVkView* v, bool forSrv)
{
    if (!v || !v->res || v->res->b.img == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    if (v->imgView != VK_NULL_HANDLE && v->cachedImg == v->res->b.img) return v->imgView;
    if (v->imgView != VK_NULL_HANDLE) {
        d->vk.DestroyImageView(d->dev, v->imgView, nullptr);
        v->imgView = VK_NULL_HANDLE;
    }
    VkImageViewCreateInfo ivci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    ivci.image = v->res->b.img;
    switch (v->dim) {
    case D3D10DDIRESOURCE_TEXTURE1D:   ivci.viewType = (v->layerCount > 1) ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D; break;
    case D3D10DDIRESOURCE_TEXTURE3D:   ivci.viewType = VK_IMAGE_VIEW_TYPE_3D; break;
    case D3D10DDIRESOURCE_TEXTURECUBE: ivci.viewType = (v->layerCount > 6) ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE; break;
    default:                           ivci.viewType = (v->layerCount > 1) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D; break;
    }
    ivci.format = (v->fmtInfo.vkFmt != VK_FORMAT_UNDEFINED) ? v->fmtInfo.vkFmt : v->res->fmtInfo.vkFmt;
    if (forSrv) {
        ivci.components = v->fmtInfo.swizzle;
    } else {
        ivci.components = { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY };
    }
    ivci.subresourceRange.aspectMask = (v->fmtInfo.aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
        ? (forSrv ? VK_IMAGE_ASPECT_DEPTH_BIT : v->fmtInfo.aspect)
        : VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.baseMipLevel = v->baseMip;
    ivci.subresourceRange.levelCount = v->mipCount;
    ivci.subresourceRange.baseArrayLayer = v->baseLayer;
    ivci.subresourceRange.layerCount = v->layerCount;

    if (d->vk.CreateImageView(d->dev, &ivci, nullptr, &v->imgView) != VK_SUCCESS) {
        EpiVkLog("vkCreateImageView failed fmt=%u vk=%u", (UINT)v->format, (UINT)ivci.format);
        return VK_NULL_HANDLE;
    }
    v->cachedImg = v->res->b.img;
    return v->imgView;
}

static VkShaderModule GetOrBuildShaderVariant(EpiVkDevice* d, EpiVkShader* sh, bool dualSrc, bool a8Rtv0,
                                              const std::vector<EpiVkShaderBinding>** outBindings)
{
    if (!sh || sh->magic != EPI_VK_SHADER_MAGIC) return VK_NULL_HANDLE;
    const uint32_t idx = sh->isPixel ? ((dualSrc ? 1u : 0u) | (a8Rtv0 ? 2u : 0u)) : 0u;
    if (sh->variantMods[idx] != VK_NULL_HANDLE) {
        if (outBindings) *outBindings = &sh->variants[idx].bindings;
        return sh->variantMods[idx];
    }
    if (idx == 0u) return VK_NULL_HANDLE;

    D3D11_1DDIARG_STAGE_IO_SIGNATURES sig = {};
    sig.pInputSignature = sh->inSig.empty() ? nullptr : sh->inSig.data();
    sig.NumInputSignatureEntries = (UINT)sh->inSig.size();
    sig.pOutputSignature = sh->outSig.empty() ? nullptr : sh->outSig.data();
    sig.NumOutputSignatureEntries = (UINT)sh->outSig.size();
    char err[128] = {};
    if (EpiVkCompileDxbcToSpirv(sh->rawCode.data(), &sig, true, dualSrc, a8Rtv0, &sh->variants[idx], err, sizeof(err))) {
        VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        smci.codeSize = sh->variants[idx].spirv.size() * sizeof(uint32_t);
        smci.pCode = sh->variants[idx].spirv.data();
        if (d->vk.CreateShaderModule(d->dev, &smci, nullptr, &sh->variantMods[idx]) == VK_SUCCESS) {
            if (outBindings) *outBindings = &sh->variants[idx].bindings;
            return sh->variantMods[idx];
        }
    } else {
        EpiVkLog("Variant PS compile failed (dual=%d a8=%d): %s", (int)dualSrc, (int)a8Rtv0, err);
    }
    if (outBindings) *outBindings = &sh->variants[0].bindings;
    return sh->variantMods[0];
}

// The A8 blend uses the D3D alpha equation in Vulkan's colour channel 0, where source .r equals the shader's alpha.
static VkBlendFactor RemapA8BlendFactor(D3D10_DDI_BLEND b)
{
    switch (b) {
    case D3D10_DDI_BLEND_SRC_ALPHA:       return VK_BLEND_FACTOR_SRC_COLOR;
    case D3D10_DDI_BLEND_INV_SRC_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D10_DDI_BLEND_SRC_ALPHASAT:    return VK_BLEND_FACTOR_ONE;
    case D3D10_DDI_BLEND_BLEND_FACTOR:    return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case D3D10_DDI_BLEND_INVBLEND_FACTOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    case D3D10_DDI_BLEND_DEST_ALPHA:     return VK_BLEND_FACTOR_DST_COLOR;
    case D3D10_DDI_BLEND_INV_DEST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    default:                             return EpiVkBlendFactor(b);
    }
}

static EpiVkPipeEntry* GetOrCreatePipeline(EpiVkDevice* d)
{
    if (!d->vs || d->vs->magic != EPI_VK_SHADER_MAGIC || d->vs->variantMods[0] == VK_NULL_HANDLE) return nullptr;

    EpiVkPipeKey key = {};
    key.vs = d->vs;
    key.ps = (d->ps && d->ps->magic == EPI_VK_SHADER_MAGIC) ? d->ps : nullptr;
    key.il = d->il;
    key.blend = d->blend;
    key.dss = d->dss;
    key.rast = d->rast;
    key.topo = EpiVkTopology(d->topology);
    key.rtvCount = d->rtvCount;
    for (UINT i = 0; i < d->rtvCount && i < 8; ++i) {
        key.rtvFmt[i] = d->rtvs[i] ? d->rtvs[i]->fmtInfo.vkFmt : VK_FORMAT_UNDEFINED;
    }
    key.dsvFmt = d->dsv ? d->dsv->fmtInfo.vkFmt : VK_FORMAT_UNDEFINED;
    key.dualSrc = (d->blend && d->blend->usesDualSource && d->physFeats.dualSrcBlend);
    key.a8Rtv0 = (d->rtvCount > 0 && d->rtvs[0] && d->rtvs[0]->fmtInfo.isA8);
    if (d->il) {
        for (const auto& e : d->il->elems) {
            if (e.InputSlot < 16) {
                key.vbMask |= (uint16_t)(1u << e.InputSlot);
                key.vbStrides[e.InputSlot] = d->vbs[e.InputSlot] ? d->vbStrides[e.InputSlot] : 0u;
            }
        }
    }

    auto it = d->pipeCache.find(key);
    if (it != d->pipeCache.end()) return &it->second;

    const std::vector<EpiVkShaderBinding>* vsBinds = nullptr;
    const std::vector<EpiVkShaderBinding>* psBinds = nullptr;
    VkShaderModule vsMod = GetOrBuildShaderVariant(d, d->vs, false, false, &vsBinds);
    VkShaderModule psMod = key.ps ? GetOrBuildShaderVariant(d, key.ps, key.dualSrc, key.a8Rtv0, &psBinds) : VK_NULL_HANDLE;

    EpiVkPipeEntry entry = {};
    std::vector<VkDescriptorSetLayoutBinding> dslBinds;
    auto addBinds = [&](const std::vector<EpiVkShaderBinding>* list) {
        if (!list) return;
        for (const auto& b : *list) {
            entry.bindings.push_back(b);
            VkDescriptorSetLayoutBinding lb = {};
            lb.binding = b.binding;
            lb.descriptorCount = 1;
            lb.stageFlags = b.stage;
            switch (b.kind) {
            case EpiVkBindingKind::Cbv:              lb.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; break;
            case EpiVkBindingKind::SrvImage:         lb.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; break;
            case EpiVkBindingKind::SrvTexelBuffer:   lb.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; break;
            case EpiVkBindingKind::SrvStorageBuffer: lb.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; break;
            case EpiVkBindingKind::Sampler:          lb.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; break;
            }
            dslBinds.push_back(lb);
        }
    };
    addBinds(vsBinds);
    addBinds(psBinds);

    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dslci.bindingCount = (uint32_t)dslBinds.size();
    dslci.pBindings = dslBinds.data();
    if (d->vk.CreateDescriptorSetLayout(d->dev, &dslci, nullptr, &entry.dsl) != VK_SUCCESS) return nullptr;

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &entry.dsl;
    if (d->vk.CreatePipelineLayout(d->dev, &plci, nullptr, &entry.layout) != VK_SUCCESS) {
        d->vk.DestroyDescriptorSetLayout(d->dev, entry.dsl, nullptr);
        return nullptr;
    }

    VkPipelineShaderStageCreateInfo stages[2] = {};
    uint32_t stageCount = 0;
    stages[stageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[stageCount].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[stageCount].module = vsMod;
    stages[stageCount].pName = "main";
    ++stageCount;
    if (psMod != VK_NULL_HANDLE) {
        stages[stageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[stageCount].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[stageCount].module = psMod;
        stages[stageCount].pName = "main";
        ++stageCount;
    }

    // Vertex input
    std::vector<VkVertexInputBindingDescription> vBindings;
    std::vector<VkVertexInputAttributeDescription> vAttrs;
    if (d->il) {
        bool slotUsed[16] = {};
        VkVertexInputRate slotRate[16] = {};
        for (const auto& e : d->il->elems) {
            if (e.InputSlot >= 16) continue;
            slotUsed[e.InputSlot] = true;
            slotRate[e.InputSlot] = (e.InputSlotClass == D3D10_DDI_INPUT_PER_INSTANCE_DATA)
                ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            VkVertexInputAttributeDescription a = {};
            a.location = e.InputRegister;
            a.binding = e.InputSlot;
            a.format = EpiVkGetFormatInfo(e.Format).vkFmt;
            a.offset = e.AlignedByteOffset;
            vAttrs.push_back(a);
        }
        for (UINT s = 0; s < 16; ++s) {
            if (slotUsed[s]) {
                VkVertexInputBindingDescription b = {};
                b.binding = s;
                b.stride = key.vbStrides[s];
                b.inputRate = slotRate[s];
                vBindings.push_back(b);
            }
        }
    }

    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    vi.vertexBindingDescriptionCount = (uint32_t)vBindings.size();
    vi.pVertexBindingDescriptions = vBindings.data();
    vi.vertexAttributeDescriptionCount = (uint32_t)vAttrs.size();
    vi.pVertexAttributeDescriptions = vAttrs.data();

    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = key.topo;

    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_BACK_BIT;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    if (d->rast) {
        const auto& rd = d->rast->desc;
        rs.polygonMode = (rd.FillMode == D3D10_DDI_FILL_WIREFRAME && d->physFeats.fillModeNonSolid)
            ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
        rs.cullMode = (rd.CullMode == D3D10_DDI_CULL_NONE) ? VK_CULL_MODE_NONE
                    : (rd.CullMode == D3D10_DDI_CULL_FRONT) ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
        rs.frontFace = rd.FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
        rs.depthClampEnable = (!rd.DepthClipEnable && d->physFeats.depthClamp) ? VK_TRUE : VK_FALSE;
        rs.depthBiasEnable = (rd.DepthBias != 0 || rd.SlopeScaledDepthBias != 0.0f) ? VK_TRUE : VK_FALSE;
        rs.depthBiasConstantFactor = (float)rd.DepthBias;
        rs.depthBiasClamp = rd.DepthBiasClamp;
        rs.depthBiasSlopeFactor = rd.SlopeScaledDepthBias;
    }

    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    if (d->dss) {
        const auto& dd = d->dss->desc;
        ds.depthTestEnable = dd.DepthEnable ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = (dd.DepthWriteMask != D3D10_DDI_DEPTH_WRITE_MASK_ZERO) ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = EpiVkCompareOp(dd.DepthFunc);
        ds.stencilTestEnable = dd.StencilEnable ? VK_TRUE : VK_FALSE;
        ds.front.failOp = EpiVkStencilOp(dd.FrontFace.StencilFailOp);
        ds.front.passOp = EpiVkStencilOp(dd.FrontFace.StencilPassOp);
        ds.front.depthFailOp = EpiVkStencilOp(dd.FrontFace.StencilDepthFailOp);
        ds.front.compareOp = EpiVkCompareOp(dd.FrontFace.StencilFunc);
        ds.front.compareMask = dd.StencilReadMask;
        ds.front.writeMask = dd.StencilWriteMask;
        ds.back.failOp = EpiVkStencilOp(dd.BackFace.StencilFailOp);
        ds.back.passOp = EpiVkStencilOp(dd.BackFace.StencilPassOp);
        ds.back.depthFailOp = EpiVkStencilOp(dd.BackFace.StencilDepthFailOp);
        ds.back.compareOp = EpiVkCompareOp(dd.BackFace.StencilFunc);
        ds.back.compareMask = dd.StencilReadMask;
        ds.back.writeMask = dd.StencilWriteMask;
    }

    VkPipelineColorBlendAttachmentState cbAtts[8] = {};
    for (UINT i = 0; i < key.rtvCount && i < 8; ++i) {
        cbAtts[i].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                   VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (d->blend) {
            const UINT idx = d->blend->desc.IndependentBlendEnable ? i : 0u;
            const auto& rt = d->blend->desc.RenderTarget[idx];
            cbAtts[i].blendEnable = rt.BlendEnable ? VK_TRUE : VK_FALSE;
            cbAtts[i].srcColorBlendFactor = EpiVkBlendFactor(rt.SrcBlend);
            cbAtts[i].dstColorBlendFactor = EpiVkBlendFactor(rt.DestBlend);
            cbAtts[i].colorBlendOp = EpiVkBlendOp(rt.BlendOp);
            cbAtts[i].srcAlphaBlendFactor = EpiVkBlendFactor(rt.SrcBlendAlpha);
            cbAtts[i].dstAlphaBlendFactor = EpiVkBlendFactor(rt.DestBlendAlpha);
            cbAtts[i].alphaBlendOp = EpiVkBlendOp(rt.BlendOpAlpha);
            cbAtts[i].colorWriteMask = (VkColorComponentFlags)(rt.RenderTargetWriteMask & 0xFu);
            if (i == 0 && key.a8Rtv0) {
                cbAtts[i].colorWriteMask = (rt.RenderTargetWriteMask & 0x8u) ? VK_COLOR_COMPONENT_R_BIT : 0u;
                cbAtts[i].srcColorBlendFactor = RemapA8BlendFactor(rt.SrcBlendAlpha);
                cbAtts[i].dstColorBlendFactor = RemapA8BlendFactor(rt.DestBlendAlpha);
                cbAtts[i].colorBlendOp = EpiVkBlendOp(rt.BlendOpAlpha);
            }
        }
    }
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = key.rtvCount;
    cb.pAttachments = cbAtts;

    const VkDynamicState dynStates[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dyn.dynamicStateCount = (uint32_t)(sizeof(dynStates) / sizeof(dynStates[0]));
    dyn.pDynamicStates = dynStates;

    VkPipelineRenderingCreateInfo prci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    prci.colorAttachmentCount = key.rtvCount;
    prci.pColorAttachmentFormats = key.rtvFmt;
    prci.depthAttachmentFormat = key.dsvFmt;
    if (d->dsv && (d->dsv->fmtInfo.aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) {
        prci.stencilAttachmentFormat = key.dsvFmt;
    }

    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gpci.pNext = &prci;
    gpci.stageCount = stageCount;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pDepthStencilState = &ds;
    gpci.pColorBlendState = &cb;
    gpci.pDynamicState = &dyn;
    gpci.layout = entry.layout;

    const VkResult vr = d->vk.CreateGraphicsPipelines(d->dev, VK_NULL_HANDLE, 1, &gpci, nullptr, &entry.pipeline);
    if (vr != VK_SUCCESS) {
        EpiVkLog("vkCreateGraphicsPipelines failed: %d (rtv=%u dsv=%u)", (int)vr, key.rtvCount, (UINT)key.dsvFmt);
        d->vk.DestroyPipelineLayout(d->dev, entry.layout, nullptr);
        d->vk.DestroyDescriptorSetLayout(d->dev, entry.dsl, nullptr);
        return nullptr;
    }
    ++d->cntPipelines;
    auto res = d->pipeCache.emplace(key, std::move(entry));
    return &res.first->second;
}

static void BeginRenderingIfNeeded(EpiVkDevice* d)
{
    if (d->inRendering || d->deviceLost) return;

    UINT width = 0, height = 0;
    for (UINT i = 0; i < d->rtvCount && i < 8; ++i) {
        if (d->rtvs[i] && d->rtvs[i]->res) {
            SyncKmdToImage(d, d->rtvs[i]->res);
            TransitionImage(d, d->rtvs[i]->res, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            const UINT w = MipDim(d->rtvs[i]->res->width, d->rtvs[i]->baseMip);
            const UINT h = MipDim(d->rtvs[i]->res->height, d->rtvs[i]->baseMip);
            width = width ? std::min(width, w) : w;
            height = height ? std::min(height, h) : h;
        }
    }
    if (d->dsv && d->dsv->res) {
        TransitionImage(d, d->dsv->res, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        const UINT w = MipDim(d->dsv->res->width, d->dsv->baseMip);
        const UINT h = MipDim(d->dsv->res->height, d->dsv->baseMip);
        width = width ? std::min(width, w) : w;
        height = height ? std::min(height, h) : h;
    }
    if (width == 0) width = 1;
    if (height == 0) height = 1;

    EnsureCmd(d);
    if (!d->cmdRecording) return;

    VkRenderingAttachmentInfo colorAtts[8] = {};
    for (UINT i = 0; i < d->rtvCount && i < 8; ++i) {
        colorAtts[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        colorAtts[i].imageView = d->rtvs[i] ? RefreshImageView(d, d->rtvs[i], false) : VK_NULL_HANDLE;
        colorAtts[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorAtts[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        colorAtts[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }

    VkRenderingAttachmentInfo depthAtt = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    VkRenderingAttachmentInfo stencilAtt = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { width, height } };
    ri.layerCount = 1;
    ri.colorAttachmentCount = d->rtvCount;
    ri.pColorAttachments = colorAtts;

    if (d->dsv && d->dsv->res) {
        VkImageView dv = RefreshImageView(d, d->dsv, false);
        depthAtt.imageView = dv;
        depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        ri.pDepthAttachment = &depthAtt;
        if (d->dsv->fmtInfo.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
            stencilAtt = depthAtt;
            ri.pStencilAttachment = &stencilAtt;
        }
    }

    d->vk.CmdBeginRendering(d->cmd, &ri);
    d->inRendering = true;
}

static void BindVertexBuffers(EpiVkDevice* d)
{
    if (!d->il) return;
    bool slotUsed[16] = {};
    for (const auto& e : d->il->elems) {
        if (e.InputSlot < 16) slotUsed[e.InputSlot] = true;
    }
    for (UINT s = 0; s < 16; ++s) {
        if (!slotUsed[s]) continue;
        if (d->vbs[s]) {
            VkBuffer vb = d->vbs[s]->b.activeBuf ? d->vbs[s]->b.activeBuf : d->vbs[s]->b.buf;
            if (vb != VK_NULL_HANDLE) {
                const VkDeviceSize off = d->vbs[s]->b.activeOffset + d->vbOffsets[s];
                d->vk.CmdBindVertexBuffers(d->cmd, s, 1, &vb, &off);
                continue;
            }
        }
        const VkDeviceSize z = 0;
        d->vk.CmdBindVertexBuffers(d->cmd, s, 1, &d->dummyBuf, &z);
    }
}

static bool PrepareDraw(EpiVkDevice* d, EpiVkPipeEntry** outPipe)
{
    if (d->deviceLost) return false;
    EpiVkPipeEntry* pipe = GetOrCreatePipeline(d);
    if (!pipe) return false;

    // Sync any KMD-backed SRVs & transition SRVs to SHADER_READ_ONLY_OPTIMAL BEFORE beginning rendering!
    for (const auto& b : pipe->bindings) {
        if (b.kind != EpiVkBindingKind::SrvImage || b.d3dSlot >= 32u) continue;
        EpiVkView* v = (b.stage == VK_SHADER_STAGE_FRAGMENT_BIT) ? d->psSrv[b.d3dSlot] : d->vsSrv[b.d3dSlot];
        if (v && v->res && v->res->b.img != VK_NULL_HANDLE) {
            bool isBoundRt = false;
            for (UINT i = 0; i < d->rtvCount; ++i) {
                if (d->rtvs[i] && d->rtvs[i]->res == v->res) { isBoundRt = true; break; }
            }
            if (!isBoundRt) {
                if (v->res->b.kmdDirtyToImg) SyncKmdToImage(d, v->res);
                if (v->res->b.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                    TransitionImage(d, v->res, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                }
            }
        }
    }

    BeginRenderingIfNeeded(d);
    if (!d->inRendering || d->deviceLost) return false;

    for (UINT i = 0; i < d->rtvCount && i < 8; ++i) {
        if (d->rtvs[i] && d->rtvs[i]->res && d->rtvs[i]->res->b.hAlloc) {
            d->rtvs[i]->res->b.imgDirtyToKmd = true;
        }
    }

    d->vk.CmdBindPipeline(d->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->pipeline);

    // Dynamic viewport (with negative height to flip Y cleanly from D3D11 NDC -> Vulkan FB)
    VkViewport vp = {};
    if (d->vpCount > 0) {
        const auto& v0 = d->viewports[0];
        vp.x = v0.TopLeftX;
        vp.y = v0.TopLeftY + v0.Height;
        vp.width = v0.Width;
        vp.height = -v0.Height;
        vp.minDepth = v0.MinDepth;
        vp.maxDepth = v0.MaxDepth;
    } else if (d->rtvCount > 0 && d->rtvs[0] && d->rtvs[0]->res) {
        vp.x = 0.0f;
        vp.y = (float)d->rtvs[0]->res->height;
        vp.width = (float)d->rtvs[0]->res->width;
        vp.height = -(float)d->rtvs[0]->res->height;
        vp.minDepth = 0.0f;
        vp.maxDepth = 1.0f;
    } else {
        vp = { 0.0f, 1.0f, 1.0f, -1.0f, 0.0f, 1.0f };
    }
    d->vk.CmdSetViewport(d->cmd, 0, 1, &vp);

    VkRect2D sc = { { 0, 0 }, { 16384, 16384 } };
    if (d->rast && d->rast->desc.ScissorEnable && d->scCount > 0) {
        const LONG l = std::max<LONG>(0, d->scissors[0].left);
        const LONG t = std::max<LONG>(0, d->scissors[0].top);
        const LONG r = std::max<LONG>(l, d->scissors[0].right);
        const LONG b = std::max<LONG>(t, d->scissors[0].bottom);
        sc = { { (int32_t)l, (int32_t)t }, { (uint32_t)(r - l), (uint32_t)(b - t) } };
    }
    d->vk.CmdSetScissor(d->cmd, 0, 1, &sc);
    d->vk.CmdSetBlendConstants(d->cmd, d->blendFactor);
    d->vk.CmdSetStencilReference(d->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, d->stencilRef);

    BindVertexBuffers(d);

    // Allocate & update descriptors
    if (!pipe->bindings.empty()) {
        VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        dsai.descriptorPool = d->descPool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &pipe->dsl;
        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkResult vr = d->vk.AllocateDescriptorSets(d->dev, &dsai, &ds);
        if (vr != VK_SUCCESS) {
            SubmitAndWait(d, false);
            if (d->deviceLost) return false;
            BeginRenderingIfNeeded(d);
            if (!d->inRendering) return false;
            d->vk.CmdBindPipeline(d->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->pipeline);
            d->vk.CmdSetViewport(d->cmd, 0, 1, &vp);
            d->vk.CmdSetScissor(d->cmd, 0, 1, &sc);
            d->vk.CmdSetBlendConstants(d->cmd, d->blendFactor);
            d->vk.CmdSetStencilReference(d->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, d->stencilRef);
            BindVertexBuffers(d);
            if (d->vk.AllocateDescriptorSets(d->dev, &dsai, &ds) != VK_SUCCESS) return false;
        }

        const size_t nb = pipe->bindings.size();
        std::vector<VkWriteDescriptorSet> writes(nb);
        std::vector<VkDescriptorBufferInfo> bufInfos(nb);
        std::vector<VkDescriptorImageInfo> imgInfos(nb);
        std::vector<VkBufferView> bvInfos(nb);
        uint32_t wCount = 0;

        for (size_t i = 0; i < nb; ++i) {
            const auto& b = pipe->bindings[i];
            const bool isPs = (b.stage == VK_SHADER_STAGE_FRAGMENT_BIT);
            VkWriteDescriptorSet& w = writes[wCount];
            w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            w.dstSet = ds;
            w.dstBinding = b.binding;
            w.descriptorCount = 1;

            if (b.kind == EpiVkBindingKind::Cbv) {
                EpiVkResource* cb = (b.d3dSlot < 16u) ? (isPs ? d->psCb[b.d3dSlot] : d->vsCb[b.d3dSlot]) : nullptr;
                const UINT firstC = (b.d3dSlot < 16u) ? (isPs ? d->psCbFirst[b.d3dSlot] : d->vsCbFirst[b.d3dSlot]) : 0u;
                const UINT numC = (b.d3dSlot < 16u) ? (isPs ? d->psCbCount[b.d3dSlot] : d->vsCbCount[b.d3dSlot]) : 0u;
                w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                const uint64_t byteOff = (uint64_t)firstC * 16ULL;
                if (cb && (cb->b.activeBuf || cb->b.buf) && byteOff < cb->b.bufSize) {
                    const uint64_t allocSz = std::max<uint64_t>((cb->b.bufSize + 255ULL) & ~255ULL, 256ULL);
                    const uint64_t rem = allocSz - byteOff;
                    bufInfos[i].buffer = cb->b.activeBuf ? cb->b.activeBuf : cb->b.buf;
                    bufInfos[i].offset = cb->b.activeOffset + byteOff;
                    bufInfos[i].range = (numC > 0) ? std::min<uint64_t>((uint64_t)numC * 16ULL, rem) : rem;
                    if (bufInfos[i].range == 0) bufInfos[i].range = 256ULL;
                } else {
                    bufInfos[i] = { d->dummyBuf, 0, 256 };
                }
                w.pBufferInfo = &bufInfos[i];
                ++wCount;
            } else if (b.kind == EpiVkBindingKind::SrvImage) {
                EpiVkView* v = (b.d3dSlot < 32u) ? (isPs ? d->psSrv[b.d3dSlot] : d->vsSrv[b.d3dSlot]) : nullptr;
                VkImageView iv = v ? RefreshImageView(d, v, true) : VK_NULL_HANDLE;
                w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                imgInfos[i].imageView = (iv != VK_NULL_HANDLE) ? iv : d->dummyImgView;
                imgInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                w.pImageInfo = &imgInfos[i];
                ++wCount;
            } else if (b.kind == EpiVkBindingKind::Sampler) {
                EpiVkSampler* smp = (b.d3dSlot < 16u) ? (isPs ? d->psSmp[b.d3dSlot] : d->vsSmp[b.d3dSlot]) : nullptr;
                w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                imgInfos[i].sampler = (smp && smp->sampler) ? smp->sampler : d->dummySampler;
                w.pImageInfo = &imgInfos[i];
                ++wCount;
            } else if (b.kind == EpiVkBindingKind::SrvStorageBuffer) {
                EpiVkView* v = (b.d3dSlot < 32u) ? (isPs ? d->psSrv[b.d3dSlot] : d->vsSrv[b.d3dSlot]) : nullptr;
                w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                if (v && v->res && (v->res->b.activeBuf || v->res->b.buf)) {
                    const uint64_t elemSz = std::max<uint64_t>(v->fmtInfo.blockBytes, 4ULL);
                    const uint64_t off = (uint64_t)v->bufFirstElem * elemSz;
                    const uint64_t total = v->res->b.bufSize;
                    if (off < total) {
                        bufInfos[i].buffer = v->res->b.activeBuf ? v->res->b.activeBuf : v->res->b.buf;
                        bufInfos[i].offset = v->res->b.activeOffset + off;
                        const uint64_t req = v->bufNumElems ? ((uint64_t)v->bufNumElems * elemSz) : (total - off);
                        bufInfos[i].range = std::min<uint64_t>(req, total - off);
                    } else {
                        bufInfos[i] = { d->dummyBuf, 0, 256 };
                    }
                } else {
                    bufInfos[i] = { d->dummyBuf, 0, 256 };
                }
                w.pBufferInfo = &bufInfos[i];
                ++wCount;
            } else if (b.kind == EpiVkBindingKind::SrvTexelBuffer) {
                EpiVkView* v = (b.d3dSlot < 32u) ? (isPs ? d->psSrv[b.d3dSlot] : d->vsSrv[b.d3dSlot]) : nullptr;
                const VkBufferView bv = ActiveTexelBufferView(d, v);
                bvInfos[i] = (bv != VK_NULL_HANDLE) ? bv : d->dummyBufView;
                w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
                w.pTexelBufferView = &bvInfos[i];
                ++wCount;
            }
        }
        if (wCount > 0) d->vk.UpdateDescriptorSets(d->dev, wCount, writes.data(), 0, nullptr);
        d->vk.CmdBindDescriptorSets(d->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->layout, 0, 1, &ds, 0, nullptr);
    }

    *outPipe = pipe;
    return true;
}

static inline EpiVkDevice* Dev(D3D10DDI_HDEVICE h) { return static_cast<EpiVkDevice*>(h.pDrvPrivate); }
static inline EpiVkDevice* DevX(DXGI_DDI_HDEVICE h) { return reinterpret_cast<EpiVkDevice*>(h); }
static inline EpiVkResource* Res(D3D10DDI_HRESOURCE h) { return static_cast<EpiVkResource*>(h.pDrvPrivate); }
static inline EpiVkResource* ResX(DXGI_DDI_HRESOURCE h) { return reinterpret_cast<EpiVkResource*>(h); }

// ---- D3D11 WDDM 2.0 Device DDIs ----

static void APIENTRY VkCheckFormatSupport(D3D10DDI_HDEVICE, DXGI_FORMAT fmt, UINT* pSupport)
{
    const auto fi = EpiVkGetFormatInfo(fmt);
    if (fi.vkFmt == VK_FORMAT_UNDEFINED) {
        *pSupport = 0;
        return;
    }
    UINT s = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
    if (!(fi.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && fi.blockW == 1) {
        s |= D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE |
             D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER;
    }
    *pSupport = s;
}

static void APIENTRY VkCheckMultisampleQualityLevels(D3D10DDI_HDEVICE, DXGI_FORMAT, UINT samples, UINT, UINT* pNum)
{
    *pNum = (samples <= 1) ? 1u : 0u;
}

static void APIENTRY VkCheckCounterInfo(D3D10DDI_HDEVICE, D3D10DDI_COUNTER_INFO* pInfo)
{
    // Advertise 0 device-dependent counters so CheckCounter is never called.
    static const D3D10DDI_COUNTER_INFO c_None = { (D3D10DDI_QUERY)0, 0, 0 };
    *pInfo = c_None;
}

static void APIENTRY VkCheckDirectFlipSupport(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, D3D10DDI_HRESOURCE, UINT, BOOL* pSup)
{
    *pSup = FALSE;
}

static SIZE_T APIENTRY VkCalcPrivateResourceSize(D3D10DDI_HDEVICE, const D3D11DDIARG_CREATERESOURCE*)
{
    return sizeof(EpiVkResource);
}

static SIZE_T APIENTRY VkCalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE*)
{
    return sizeof(EpiVkResource);
}

static void UploadSubresourceData(EpiVkDevice* d, EpiVkResource* r, UINT sub, const void* data, UINT srcRowPitch,
                                  const D3D10_DDI_BOX* box)
{
    EndRendering(d);
    if (!data || !r || d->deviceLost) return;
    if (r->isBuffer) {
        const uint64_t off = box ? box->left : 0ULL;
        const uint64_t len = box ? (uint64_t)(box->right - box->left) : r->b.bufSize;
        if (len == 0 || off + len > r->b.bufSize) return;
        if (off == 0 && len == r->b.bufSize && len <= (d->ringSize / 4ULL)) {
            uint8_t* dst = nullptr;
            const uint64_t roff = RingAlloc(d, len, 256, &dst);
            if (dst) {
                memcpy(dst, data, (size_t)len);
                MarkBufferInRing(d, r, roff);
                return;
            }
        }
        uint8_t* dst = nullptr;
        const uint64_t roff = RingAlloc(d, len, 256, &dst);
        if (dst && r->b.buf) {
            memcpy(dst, data, (size_t)len);
            // If buffer currently had live ring contents on another range, flush first!
            if (r->b.inRing && r->b.activeBuf == d->ringBuf && r->b.bufMapped) {
                memcpy(r->b.bufMapped, d->ringMapped + r->b.activeOffset, (size_t)r->b.bufSize);
                r->b.activeBuf = r->b.buf;
                r->b.activeOffset = 0;
                r->b.inRing = false;
            }
            EnsureCmd(d);
            if (d->cmdRecording) {
                VkBufferCopy bc = { roff, off, len };
                d->vk.CmdCopyBuffer(d->cmd, d->ringBuf, r->b.buf, 1, &bc);
                EmitMemoryBarrier(d);
            }
            r->b.activeBuf = r->b.buf;
            r->b.activeOffset = 0;
        }
        return;
    }

    if (r->b.img == VK_NULL_HANDLE) return;
    const UINT mip = sub % r->mipLevels;
    const UINT slice = sub / r->mipLevels;
    if (slice >= r->arraySize) return;

    const UINT x0 = box ? box->left : 0u;
    const UINT y0 = box ? box->top : 0u;
    const UINT z0 = box ? box->front : 0u;
    const UINT w = box ? (box->right - box->left) : MipDim(r->width, mip);
    const UINT h = box ? (box->bottom - box->top) : MipDim(r->height, mip);
    const UINT dep = box ? (box->back - box->front) : CalcDepth(r, mip);
    if (w == 0 || h == 0 || dep == 0) return;

    const UINT bw = r->fmtInfo.blockW;
    const UINT bh = r->fmtInfo.blockH;
    const UINT bb = r->fmtInfo.blockBytes;
    const UINT rowBytes = ((w + bw - 1u) / bw) * bb;
    const UINT rows = (h + bh - 1u) / bh;
    const UINT sp = srcRowPitch ? srcRowPitch : rowBytes;
    const uint8_t* src = static_cast<const uint8_t*>(data);

    if (r->b.kmdDirtyToImg && (x0 != 0 || y0 != 0 || w != r->width || h != r->height)) {
        SyncKmdToImage(d, r);
    } else {
        r->b.kmdDirtyToImg = false;
    }

    const UINT maxStripBytes = 4u * 1024u * 1024u;
    const UINT ringPitch = StagingRowPitch(r, rowBytes);
    const UINT stripBlockRows = std::max<UINT>(1u, maxStripBytes / std::max<UINT>(ringPitch, 1u));
    for (UINT z = 0; z < dep; ++z) {
        for (UINT yRow = 0; yRow < rows; yRow += stripBlockRows) {
            const UINT curBlockRows = std::min<UINT>(stripBlockRows, rows - yRow);
            const uint64_t stripBytes = (uint64_t)ringPitch * (uint64_t)curBlockRows;
            uint8_t* dst = nullptr;
            const uint64_t roff = RingAlloc(d, stripBytes, 256, &dst);
            if (!dst) return;
            for (UINT y = 0; y < curBlockRows; ++y) {
                memcpy(dst + (uint64_t)y * ringPitch, src + ((uint64_t)z * rows + yRow + y) * sp, rowBytes);
            }
            TransitionImage(d, r, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            if (!d->cmdRecording) return;
            const UINT yPx = yRow * bh;
            const UINT hPx = std::min<UINT>(curBlockRows * bh, h - yPx);
            VkBufferImageCopy reg = {};
            reg.bufferOffset = roff;
            reg.bufferRowLength = PitchToTexels(r, ringPitch);
            reg.bufferImageHeight = curBlockRows * bh;
            reg.imageSubresource = { static_cast<VkImageAspectFlags>((r->fmtInfo.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), mip, slice, 1 };
            reg.imageOffset = { (int32_t)x0, (int32_t)(y0 + yPx), (int32_t)(z0 + z) };
            reg.imageExtent = { w, hPx, 1 };
            d->vk.CmdCopyBufferToImage(d->cmd, d->ringBuf, r->b.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        }
    }

    if (r->b.hAlloc) r->b.imgDirtyToKmd = true;
}

static void APIENTRY VkCreateResource(D3D10DDI_HDEVICE hDev, const D3D11DDIARG_CREATERESOURCE* c,
                                      D3D10DDI_HRESOURCE hRes, D3D10DDI_HRTRESOURCE hRt)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = new (hRes.pDrvPrivate) EpiVkResource();
    r->hRt = hRt;
    r->dim = c->ResourceDimension;
    r->format = c->Format;
    // Promote depth-bound TYPELESS formats to their Vulkan depth format so DSV creation succeeds!
    DXGI_FORMAT effFmt = c->Format;
    if (c->BindFlags & D3D10_DDI_BIND_DEPTH_STENCIL) {
        if (effFmt == DXGI_FORMAT_R32_TYPELESS) effFmt = DXGI_FORMAT_D32_FLOAT;
        else if (effFmt == DXGI_FORMAT_R16_TYPELESS) effFmt = DXGI_FORMAT_D16_UNORM;
        else if (effFmt == DXGI_FORMAT_R24G8_TYPELESS) effFmt = DXGI_FORMAT_D24_UNORM_S8_UINT;
        else if (effFmt == DXGI_FORMAT_R32G8X24_TYPELESS) effFmt = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    }
    r->fmtInfo = EpiVkGetFormatInfo(effFmt);
    r->mipLevels = c->MipLevels ? c->MipLevels : 1u;
    r->arraySize = c->ArraySize ? c->ArraySize : 1u;
    r->bindFlags = c->BindFlags;
    r->miscFlags = c->MiscFlags;
    r->usage = c->Usage;
    r->mapFlags = c->MapFlags;
    r->isBuffer = (c->ResourceDimension == D3D10DDIRESOURCE_BUFFER);
    r->isStaging = (c->Usage == D3D10_DDI_USAGE_STAGING);

    if (c->pMipInfoList) {
        r->width = c->pMipInfoList[0].TexelWidth ? c->pMipInfoList[0].TexelWidth : 1u;
        r->height = c->pMipInfoList[0].TexelHeight ? c->pMipInfoList[0].TexelHeight : 1u;
        r->depth = c->pMipInfoList[0].TexelDepth ? c->pMipInfoList[0].TexelDepth : 1u;
    }

    if (r->isBuffer) {
        if (!CreateNativeBuffer(d, r, r->width)) {
            d->um->pfnSetErrorCb(d->hRtCoreLayer, E_OUTOFMEMORY);
            return;
        }
        if (c->pInitialDataUP && c->pInitialDataUP[0].pSysMem && r->b.bufMapped) {
            memcpy(r->b.bufMapped, c->pInitialDataUP[0].pSysMem, r->width);
        }
        return;
    }

    if (!CreateInternalImage(d, r)) {
        d->um->pfnSetErrorCb(d->hRtCoreLayer, E_OUTOFMEMORY);
        return;
    }

    const bool isPrimary = (c->pPrimaryDesc != nullptr);
    const bool isShared = (c->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0;
    const bool isPresent = (c->BindFlags & D3D10_DDI_BIND_PRESENT) != 0;

    if (isPrimary || isShared || isPresent) {
        const UINT pitch = (r->fmtInfo.blockW == 1 && r->fmtInfo.blockBytes == 4)
            ? EpiSurfacePitch32(r->width) : CalcRowPitch(r, 0);
        const UINT rows = (r->fmtInfo.blockW == 1 && r->fmtInfo.blockBytes == 4)
            ? EpiSurfaceRows(r->height) : CalcRows(r, 0);
        const ULONG rawBytes = pitch * rows;
        const ULONG alignedBytes = (rawBytes + 0xFFFu) & ~0xFFFu;

        EPI_VK_ALLOC_DESC ad = {};
        ad.Magic = EPI_VK_ALLOC_MAGIC;
        // Primaries MUST live in physically contiguous VidMem (not Aperture) for zero-copy W-4b 60 Hz MDP flip
        // and non-cacheable GPU coherency; non-primary shared surfaces stay CPUVIS (uncached Aperture).
        ad.Flags = (isPrimary ? EPI_VK_ALLOC_PRIMARY : EPI_VK_ALLOC_CPUVIS) | (isShared ? EPI_VK_ALLOC_SHARED : 0u);
        ad.Width = r->width;
        ad.Height = r->height;
        ad.Pitch = pitch;
        ad.Format = EpiVkDdiFormat(r->format);
        ad.SourceId = isPrimary ? c->pPrimaryDesc->VidPnSourceId : 0u;
        if (isPrimary) {
            ad.RefreshRate.Numerator = c->pPrimaryDesc->ModeDesc.RefreshRate.Numerator;
            ad.RefreshRate.Denominator = c->pPrimaryDesc->ModeDesc.RefreshRate.Denominator;
        }
        ad.SizeBytes = alignedBytes;

        EPI_VK_WARP_RES_DESC rd = {};
        rd.Magic = EPI_VK_WARP_MAGIC;
        rd.Bytes = sizeof(rd);
        rd.Blob.Dim = (UINT)r->dim;
        rd.Blob.Width = r->width;
        rd.Blob.Height = r->height;
        rd.Blob.Depth = r->depth;
        rd.Blob.Format = (UINT)r->format;
        rd.Blob.Pitch = pitch;
        rd.Blob.Bytes = rawBytes;
        rd.Blob.ArraySize = r->arraySize;
        rd.Blob.MipLevels = r->mipLevels;
        rd.Blob.Usage = r->usage;
        rd.Blob.BindFlags = r->bindFlags;
        rd.Blob.Samples = 1;
        rd.Blob.Rest[10] = 0x00280080u;

        D3DDDI_ALLOCATIONINFO2 ai = {};
        ai.pPrivateDriverData = &ad;
        ai.PrivateDriverDataSize = sizeof(ad);
        ai.VidPnSourceId = ad.SourceId;
        ai.Flags.Primary = isPrimary ? 1u : 0u;

        D3DDDICB_ALLOCATE al = {};
        al.pPrivateDriverData = &rd;
        al.PrivateDriverDataSize = sizeof(rd);
        al.hResource = hRt.handle;
        al.NumAllocations = 1;
        al.pAllocationInfo2 = &ai;

        const HRESULT hr = d->kt->pfnAllocateCb(d->hRtDevice.handle, &al);
        if (FAILED(hr)) {
            EpiVkLog("AllocateCb %ux%u fmt=%u prim=%d sh=%d -> 0x%08X", r->width, r->height, (UINT)r->format,
                     (int)isPrimary, (int)isShared, (UINT)hr);
            d->um->pfnSetErrorCb(d->hRtCoreLayer, hr);
            return;
        }
        r->b.hAlloc = ai.hAllocation;
        r->b.hKMResource = al.hKMResource;
        r->b.kmdBytes = alignedBytes;
        r->b.kmdPitch = pitch;
        r->b.kmdPrimary = isPrimary;
        r->b.kmdShared = isShared;
        r->b.kmdCached = false;

        const HRESULT hrRes = EpiVkMakeResident(d, r->b.hAlloc);
        const HRESULT hrVa = SUCCEEDED(hrRes) ? EpiVkMapGpuVa(d, r->b.hAlloc, alignedBytes, TRUE, &r->b.kmdGpuVa) : hrRes;
        const bool impOk = (SUCCEEDED(hrVa) && r->b.kmdGpuVa != 0) ? CreateImportedKmdBuffer(d, r) : false;
        d->kmdResources.push_back(r);

        static volatile LONG s_LogAlloc;
        if (InterlockedIncrement(&s_LogAlloc) <= 16 || !impOk) {
            EpiVkLog("CreateKmdRes %ux%u fmt=%u pitch=%u prim=%d sh=%d hAlloc=0x%X va=0x%llX imp=%d",
                     r->width, r->height, (UINT)r->format, pitch, (int)isPrimary, (int)isShared,
                     r->b.hAlloc, (unsigned long long)r->b.kmdGpuVa, (int)impOk);
        }
    }

    if (c->pInitialDataUP) {
        const UINT totalSubs = r->mipLevels * r->arraySize;
        for (UINT s = 0; s < totalSubs; ++s) {
            if (c->pInitialDataUP[s].pSysMem) {
                UploadSubresourceData(d, r, s, c->pInitialDataUP[s].pSysMem, c->pInitialDataUP[s].SysMemPitch, nullptr);
            }
        }
    }
}

static void APIENTRY VkOpenResource(D3D10DDI_HDEVICE hDev, const D3D10DDIARG_OPENRESOURCE* o,
                                    D3D10DDI_HRESOURCE hRes, D3D10DDI_HRTRESOURCE hRt)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = new (hRes.pDrvPrivate) EpiVkResource();
    r->hRt = hRt;
    if (o->NumAllocations != 1 || !o->pOpenAllocationInfo2) {
        d->um->pfnSetErrorCb(d->hRtCoreLayer, E_INVALIDARG);
        return;
    }
    const D3DDDI_OPENALLOCATIONINFO2& oi = o->pOpenAllocationInfo2[0];
    const EPI_VK_WARP_RES_DESC* rd = static_cast<const EPI_VK_WARP_RES_DESC*>(o->pPrivateDriverData);
    const EPI_VK_ALLOC_DESC* ad = static_cast<const EPI_VK_ALLOC_DESC*>(oi.pPrivateDriverData);
    const bool hasAd = (ad && oi.PrivateDriverDataSize == sizeof(*ad) && ad->Magic == EPI_VK_ALLOC_MAGIC);

    r->dim = D3D10DDIRESOURCE_TEXTURE2D;
    r->mipLevels = 1;
    r->arraySize = 1;
    r->depth = 1;
    if (rd && o->PrivateDriverDataSize == sizeof(*rd) && rd->Magic == EPI_VK_WARP_MAGIC) {
        r->dim = (D3D10DDIRESOURCE_TYPE)rd->Blob.Dim;
        r->width = rd->Blob.Width;
        r->height = rd->Blob.Height;
        r->depth = rd->Blob.Depth ? rd->Blob.Depth : 1u;
        r->format = (DXGI_FORMAT)rd->Blob.Format;
        r->b.kmdPitch = rd->Blob.Pitch;
        r->b.kmdBytes = (rd->Blob.Bytes + 0xFFFu) & ~0xFFFu;
        r->bindFlags = rd->Blob.BindFlags;
        if (hasAd) {
            r->b.kmdCached = (ad->Flags & EPI_VK_ALLOC_CACHED) != 0;
            r->b.kmdPrimary = (ad->Flags & EPI_VK_ALLOC_PRIMARY) != 0;
            if (ad->SizeBytes > 0) r->b.kmdBytes = std::min<ULONG>(r->b.kmdBytes, (ad->SizeBytes + 0xFFFu) & ~0xFFFu);
        }
    } else if (hasAd) {
        r->width = ad->Width;
        r->height = ad->Height;
        r->format = (ad->Format == D3DDDIFMT_X8R8G8B8) ? DXGI_FORMAT_B8G8R8X8_UNORM
                  : (ad->Format == D3DDDIFMT_A8B8G8R8) ? DXGI_FORMAT_R8G8B8A8_UNORM
                  : DXGI_FORMAT_B8G8R8A8_UNORM;
        r->b.kmdPitch = ad->Pitch;
        r->b.kmdBytes = (ad->SizeBytes + 0xFFFu) & ~0xFFFu;
        r->b.kmdCached = (ad->Flags & EPI_VK_ALLOC_CACHED) != 0;
        r->b.kmdPrimary = (ad->Flags & EPI_VK_ALLOC_PRIMARY) != 0;
        r->bindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    } else {
        EpiVkLog("OpenResource unknown priv (%u, %u)", o->PrivateDriverDataSize, oi.PrivateDriverDataSize);
        d->um->pfnSetErrorCb(d->hRtCoreLayer, E_INVALIDARG);
        return;
    }

    r->fmtInfo = EpiVkGetFormatInfo(r->format);
    // Validate extents & pitch against actual KMD allocation size (P0 bounds check!)
    const UINT minPitch = CalcRowPitch(r, 0);
    const uint64_t reqBytes = (uint64_t)r->b.kmdPitch * (uint64_t)CalcRows(r, 0);
    if (r->width == 0 || r->height == 0 || r->width > 16384 || r->height > 16384 ||
        r->b.kmdPitch < minPitch || reqBytes == 0 || reqBytes > r->b.kmdBytes) {
        EpiVkLog("OpenResource invalid bounds %ux%u pitch=%u req=0x%llX alloc=0x%X",
                 r->width, r->height, r->b.kmdPitch, (unsigned long long)reqBytes, r->b.kmdBytes);
        d->um->pfnSetErrorCb(d->hRtCoreLayer, E_INVALIDARG);
        return;
    }

    r->b.hAlloc = oi.hAllocation;
    r->b.kmdShared = true;
    r->b.kmdOpened = true;
    r->b.kmdDirtyToImg = true;

    if (!CreateInternalImage(d, r)) {
        d->um->pfnSetErrorCb(d->hRtCoreLayer, E_OUTOFMEMORY);
        return;
    }
    const HRESULT hrRes = EpiVkMakeResident(d, r->b.hAlloc);
    bool impOk = false;
    if (!r->b.kmdCached && SUCCEEDED(hrRes)) {
        const HRESULT hrVa = EpiVkMapGpuVa(d, r->b.hAlloc, r->b.kmdBytes, TRUE, &r->b.kmdGpuVa);
        if (SUCCEEDED(hrVa) && r->b.kmdGpuVa) impOk = CreateImportedKmdBuffer(d, r);
    }
    d->kmdResources.push_back(r);

    static volatile LONG s_LogOpen;
    if (InterlockedIncrement(&s_LogOpen) <= 16) {
        EpiVkLog("OpenKmdRes %ux%u fmt=%u pitch=%u cached=%d hAlloc=0x%X va=0x%llX imp=%d",
                 r->width, r->height, (UINT)r->format, r->b.kmdPitch, (int)r->b.kmdCached,
                 r->b.hAlloc, (unsigned long long)r->b.kmdGpuVa, (int)impOk);
    }
}

static void APIENTRY VkDestroyResource(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hRes)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hRes);
    if (!r) return;

    SubmitAndWait(d, false);

    // Clear any dangling bindings referencing this resource
    for (UINT i = 0; i < 16; ++i) {
        if (d->vbs[i] == r) d->vbs[i] = nullptr;
        if (d->vsCb[i] == r) d->vsCb[i] = nullptr;
        if (d->psCb[i] == r) d->psCb[i] = nullptr;
    }
    if (d->ib == r) d->ib = nullptr;

    {
        auto it = std::find(d->ringBackedBuffers.begin(), d->ringBackedBuffers.end(), r);
        if (it != d->ringBackedBuffers.end()) d->ringBackedBuffers.erase(it);
    }
    {
        auto it = std::find(d->kmdResources.begin(), d->kmdResources.end(), r);
        if (it != d->kmdResources.end()) d->kmdResources.erase(it);
    }

    if (r->b.kmdBuf) { d->vk.DestroyBuffer(d->dev, r->b.kmdBuf, nullptr); r->b.kmdBuf = VK_NULL_HANDLE; }
    if (r->b.kmdMem) { d->vk.FreeMemory(d->dev, r->b.kmdMem, nullptr); r->b.kmdMem = VK_NULL_HANDLE; }
    if (r->b.hAlloc) {
        if (r->b.kmdLockPtr) {
            D3DDDICB_UNLOCK2 ul = { r->b.hAlloc };
            (void)d->kt->pfnUnlock2Cb(d->hRtDevice.handle, &ul);
            r->b.kmdLockPtr = nullptr;
        }
        // Release outer KMD allocation after retiring all GPU references & Turnip imports. While a lost device may still
        // be drawing, leave it to the runtime, which destroys the kernel device after DestroyDevice.
        if (d->kt->pfnDeallocate2Cb && r->hRt.handle && !d->gpuPending) {
            D3DDDICB_DEALLOCATE2 da = {};
            da.hResource = r->hRt.handle;
            (void)d->kt->pfnDeallocate2Cb(d->hRtDevice.handle, &da);
        }
    }
    if (r->b.buf) d->vk.DestroyBuffer(d->dev, r->b.buf, nullptr);
    if (r->b.bufMem) d->vk.FreeMemory(d->dev, r->b.bufMem, nullptr);
    if (r->b.img) d->vk.DestroyImage(d->dev, r->b.img, nullptr);
    if (r->b.imgMem) d->vk.FreeMemory(d->dev, r->b.imgMem, nullptr);
    if (r->stageBuf) d->vk.DestroyBuffer(d->dev, r->stageBuf, nullptr);
    if (r->stageMem) d->vk.FreeMemory(d->dev, r->stageMem, nullptr);
    r->~EpiVkResource();
}

// ---- Map / Unmap ----

static void APIENTRY VkResourceMap(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hRes, UINT sub, D3D10_DDI_MAP mapType,
                                   UINT /*flags*/, D3D10DDI_MAPPED_SUBRESOURCE* pMap)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hRes);
    if (!r || !pMap) return;
    r->mappedType = mapType;

    if (r->isBuffer) {
        if (mapType == D3D10_DDI_MAP_WRITE_DISCARD && r->b.bufSize > 0 && r->b.bufSize <= (d->ringSize / 4ULL)) {
            uint8_t* ptr = nullptr;
            const uint64_t off = RingAlloc(d, r->b.bufSize, 256, &ptr);
            if (ptr) {
                MarkBufferInRing(d, r, off);
                pMap->pData = ptr;
                pMap->RowPitch = (UINT)r->b.bufSize;
                pMap->DepthPitch = (UINT)r->b.bufSize;
                r->isMapped = true;
                return;
            }
        }
        // P0 fix: NO_OVERWRITE on a ring-redirected buffer MUST return the live ring slice!
        if (mapType == D3D10_DDI_MAP_WRITE_NOOVERWRITE && r->b.inRing && r->b.activeBuf == d->ringBuf && d->ringMapped) {
            pMap->pData = d->ringMapped + r->b.activeOffset;
            pMap->RowPitch = (UINT)r->b.bufSize;
            pMap->DepthPitch = (UINT)r->b.bufSize;
            r->isMapped = true;
            return;
        }
        if (mapType != D3D10_DDI_MAP_WRITE_NOOVERWRITE) {
            SubmitAndWait(d, false);
        }
        r->b.activeBuf = r->b.buf;
        r->b.activeOffset = 0;
        r->b.inRing = false;
        pMap->pData = r->b.bufMapped;
        pMap->RowPitch = (UINT)r->b.bufSize;
        pMap->DepthPitch = (UINT)r->b.bufSize;
        r->isMapped = true;
        return;
    }

    // Texture map (staging or dynamic texture)
    EndRendering(d);
    const UINT mip = sub % r->mipLevels;
    const UINT slice = sub / r->mipLevels;
    const UINT rowPitch = StagingRowPitch(r, CalcRowPitch(r, mip));
    const UINT rows = CalcRows(r, mip);
    const UINT dep = CalcDepth(r, mip);
    const uint64_t bytes = (uint64_t)rowPitch * (uint64_t)rows * (uint64_t)dep;

    if (!r->stageBuf || r->stageSize < bytes) {
        SubmitAndWait(d, false);
        if (r->stageBuf) { d->vk.DestroyBuffer(d->dev, r->stageBuf, nullptr); r->stageBuf = VK_NULL_HANDLE; }
        if (r->stageMem) { d->vk.FreeMemory(d->dev, r->stageMem, nullptr); r->stageMem = VK_NULL_HANDLE; }
        r->stageMapped = nullptr;
        r->stageSize = 0;

        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bci.size = std::max<uint64_t>(bytes, 256ULL);
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (d->vk.CreateBuffer(d->dev, &bci, nullptr, &r->stageBuf) != VK_SUCCESS) {
            pMap->pData = nullptr;
            d->um->pfnSetErrorCb(d->hRtCoreLayer, E_OUTOFMEMORY);
            return;
        }
        VkMemoryRequirements mr = {};
        d->vk.GetBufferMemoryRequirements(d->dev, r->stageBuf, &mr);
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = FindMemType(d->memProps, mr.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (d->vk.AllocateMemory(d->dev, &mai, nullptr, &r->stageMem) != VK_SUCCESS ||
            d->vk.BindBufferMemory(d->dev, r->stageBuf, r->stageMem, 0) != VK_SUCCESS ||
            d->vk.MapMemory(d->dev, r->stageMem, 0, bci.size, 0, &r->stageMapped) != VK_SUCCESS || !r->stageMapped) {
            if (r->stageBuf) { d->vk.DestroyBuffer(d->dev, r->stageBuf, nullptr); r->stageBuf = VK_NULL_HANDLE; }
            if (r->stageMem) { d->vk.FreeMemory(d->dev, r->stageMem, nullptr); r->stageMem = VK_NULL_HANDLE; }
            r->stageMapped = nullptr;
            pMap->pData = nullptr;
            d->um->pfnSetErrorCb(d->hRtCoreLayer, E_OUTOFMEMORY);
            return;
        }
        r->stageSize = bci.size;
    }

    if (mapType == D3D10_DDI_MAP_READ || mapType == D3D10_DDI_MAP_READWRITE) {
        if (r->b.kmdDirtyToImg) SyncKmdToImage(d, r);
        TransitionImage(d, r, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (d->cmdRecording) {
            VkBufferImageCopy reg = {};
            reg.bufferRowLength = PitchToTexels(r, rowPitch);
            reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, slice, 1 };
            reg.imageExtent = { MipDim(r->width, mip), MipDim(r->height, mip), dep };
            d->vk.CmdCopyImageToBuffer(d->cmd, r->b.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, r->stageBuf, 1, &reg);
        }
        SubmitAndWait(d, false);
    } else {
        SubmitAndWait(d, false);
    }

    r->mappedSubresource = sub;
    r->isMapped = true;
    pMap->pData = r->stageMapped;
    pMap->RowPitch = rowPitch;
    pMap->DepthPitch = rowPitch * rows;
}

static void APIENTRY VkResourceUnmap(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hRes, UINT sub)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* r = Res(hRes);
    if (!r || !r->isMapped) return;
    r->isMapped = false;
    if (r->isBuffer) return;
    // Skip re-upload on READ-only maps!
    if (r->mappedType == D3D10_DDI_MAP_READ) return;

    if (r->stageBuf && r->b.img) {
        const UINT mip = sub % r->mipLevels;
        const UINT slice = sub / r->mipLevels;
        const UINT dep = CalcDepth(r, mip);
        TransitionImage(d, r, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if (d->cmdRecording) {
            VkBufferImageCopy reg = {};
            reg.bufferRowLength = PitchToTexels(r, StagingRowPitch(r, CalcRowPitch(r, mip)));
            reg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, slice, 1 };
            reg.imageExtent = { MipDim(r->width, mip), MipDim(r->height, mip), dep };
            d->vk.CmdCopyBufferToImage(d->cmd, r->stageBuf, r->b.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
            if (r->b.hAlloc) r->b.imgDirtyToKmd = true;
        }
    }
}

static BOOL APIENTRY VkResourceIsStagingBusy(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE) { return FALSE; }

// ---- Copies & Updates ----

static void APIENTRY VkResourceUpdateSubresourceUP(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hDst, UINT dstSub,
                                                   const D3D10_DDI_BOX* pBox, const VOID* pSysMem, UINT rowPitch,
                                                   UINT /*depthPitch*/, UINT /*copyFlags*/)
{
    UploadSubresourceData(Dev(hDev), Res(hDst), dstSub, pSysMem, rowPitch, pBox);
}

static void APIENTRY VkResourceCopyRegion(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hDst, UINT dstSub,
                                          UINT dstX, UINT dstY, UINT dstZ,
                                          D3D10DDI_HRESOURCE hSrc, UINT srcSub,
                                          const D3D10_DDI_BOX* pSrcBox, UINT /*copyFlags*/)
{
    EpiVkDevice* d = Dev(hDev);
    EndRendering(d);
    EpiVkResource* dst = Res(hDst);
    EpiVkResource* src = Res(hSrc);
    if (!dst || !src || d->deviceLost) return;
    ++d->cntCopies;

    if (dst->isBuffer && src->isBuffer) {
        const uint64_t sx = pSrcBox ? pSrcBox->left : 0ULL;
        const uint64_t sz = pSrcBox ? (uint64_t)(pSrcBox->right - pSrcBox->left) : src->b.bufSize;
        if (sz == 0) return;
        VkBuffer sb = src->b.activeBuf ? src->b.activeBuf : src->b.buf;
        VkBuffer db = dst->b.buf;
        if (sb && db) {
            if (dst->b.inRing && dst->b.activeBuf == d->ringBuf && dst->b.bufMapped) {
                memcpy(dst->b.bufMapped, d->ringMapped + dst->b.activeOffset, (size_t)dst->b.bufSize);
                dst->b.activeBuf = db;
                dst->b.activeOffset = 0;
                dst->b.inRing = false;
            }
            EnsureCmd(d);
            if (d->cmdRecording) {
                VkBufferCopy bc = { src->b.activeOffset + sx, dstX, sz };
                d->vk.CmdCopyBuffer(d->cmd, sb, db, 1, &bc);
                EmitMemoryBarrier(d);
            }
            dst->b.activeBuf = db;
            dst->b.activeOffset = 0;
        }
        return;
    }

    if (!dst->b.img || !src->b.img) return;
    if (src->b.kmdDirtyToImg) SyncKmdToImage(d, src);
    const UINT dm = dstSub % dst->mipLevels, ds = dstSub / dst->mipLevels;
    const UINT sm = srcSub % src->mipLevels, ss = srcSub / src->mipLevels;
    const UINT sx = pSrcBox ? pSrcBox->left : 0u;
    const UINT sy = pSrcBox ? pSrcBox->top : 0u;
    const UINT sz = pSrcBox ? pSrcBox->front : 0u;
    const UINT w = pSrcBox ? (pSrcBox->right - pSrcBox->left) : MipDim(src->width, sm);
    const UINT h = pSrcBox ? (pSrcBox->bottom - pSrcBox->top) : MipDim(src->height, sm);
    const UINT dep = pSrcBox ? (pSrcBox->back - pSrcBox->front) : CalcDepth(src, sm);
    if (w == 0 || h == 0 || dep == 0) return;

    if (dst != src) {
        if (dst->b.kmdDirtyToImg && (dstX != 0 || dstY != 0 || w != dst->width || h != dst->height)) {
            SyncKmdToImage(d, dst);
        } else {
            dst->b.kmdDirtyToImg = false;
        }
        TransitionImage(d, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        TransitionImage(d, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    } else {
        TransitionImage(d, dst, VK_IMAGE_LAYOUT_GENERAL);
    }
    if (!d->cmdRecording) return;

    const VkImageLayout srcLay = (dst == src) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkImageLayout dstLay = (dst == src) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    VkImageCopy ic = {};
    ic.srcSubresource = { src->fmtInfo.aspect, sm, ss, 1 };
    ic.srcOffset = { (int32_t)sx, (int32_t)sy, (int32_t)sz };
    ic.dstSubresource = { dst->fmtInfo.aspect, dm, ds, 1 };
    ic.dstOffset = { (int32_t)dstX, (int32_t)dstY, (int32_t)dstZ };
    ic.extent = { w, h, dep };
    d->vk.CmdCopyImage(d->cmd, src->b.img, srcLay, dst->b.img, dstLay, 1, &ic);

    if (dst->b.hAlloc) dst->b.imgDirtyToKmd = true;
}

static void APIENTRY VkResourceCopy(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc)
{
    EpiVkResource* dst = Res(hDst);
    EpiVkResource* src = Res(hSrc);
    if (!dst || !src) return;
    if (dst->isBuffer) {
        VkResourceCopyRegion(hDev, hDst, 0, 0, 0, 0, hSrc, 0, nullptr, 0);
        return;
    }
    const UINT subs = std::min(dst->mipLevels * dst->arraySize, src->mipLevels * src->arraySize);
    for (UINT i = 0; i < subs; ++i) {
        VkResourceCopyRegion(hDev, hDst, i, 0, 0, 0, hSrc, i, nullptr, 0);
    }
}

// ---- Views ----

static SIZE_T APIENTRY VkCalcPrivateSrvSize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW*) { return sizeof(EpiVkView); }
static SIZE_T APIENTRY VkCalcPrivateRtvSize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW*) { return sizeof(EpiVkView); }
static SIZE_T APIENTRY VkCalcPrivateDsvSize(D3D10DDI_HDEVICE, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW*) { return sizeof(EpiVkView); }

static void APIENTRY VkCreateSrv(D3D10DDI_HDEVICE hDev, const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW* c,
                                 D3D10DDI_HSHADERRESOURCEVIEW hView, D3D10DDI_HRTSHADERRESOURCEVIEW)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = new (hView.pDrvPrivate) EpiVkView();
    v->res = Res(c->hDrvResource);
    v->format = (c->Format != DXGI_FORMAT_UNKNOWN) ? c->Format : (v->res ? v->res->format : DXGI_FORMAT_UNKNOWN);
    v->fmtInfo = EpiVkGetFormatInfo(v->format);
    v->dim = c->ResourceDimension;

    if (c->ResourceDimension == D3D10DDIRESOURCE_BUFFER || c->ResourceDimension == D3D11DDIRESOURCE_BUFFEREX) {
        v->bufFirstElem = c->Buffer.FirstElement;
        v->bufNumElems = c->Buffer.NumElements;
        if (v->res && v->res->b.buf && v->fmtInfo.vkFmt != VK_FORMAT_UNDEFINED) {
            const uint64_t off = (uint64_t)v->bufFirstElem * v->fmtInfo.blockBytes;
            const uint64_t len = (uint64_t)v->bufNumElems * v->fmtInfo.blockBytes;
            if (off < v->res->b.bufSize && len > 0) {
                VkBufferViewCreateInfo bvci = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
                bvci.buffer = v->res->b.buf;
                bvci.format = v->fmtInfo.vkFmt;
                bvci.offset = off;
                bvci.range = std::min<uint64_t>(len, v->res->b.bufSize - off);
                d->vk.CreateBufferView(d->dev, &bvci, nullptr, &v->bufView);
            }
        }
        return;
    }
    if (!v->res) return;

    switch (c->ResourceDimension) {
    case D3D10DDIRESOURCE_TEXTURE1D:
        v->baseMip = c->Tex1D.MostDetailedMip;
        v->mipCount = (c->Tex1D.MipLevels == (UINT)-1) ? (v->res->mipLevels - v->baseMip) : c->Tex1D.MipLevels;
        v->baseLayer = c->Tex1D.FirstArraySlice;
        v->layerCount = c->Tex1D.ArraySize ? c->Tex1D.ArraySize : 1u;
        break;
    case D3D10DDIRESOURCE_TEXTURE3D:
        v->baseMip = c->Tex3D.MostDetailedMip;
        v->mipCount = (c->Tex3D.MipLevels == (UINT)-1) ? (v->res->mipLevels - v->baseMip) : c->Tex3D.MipLevels;
        v->baseLayer = 0;
        v->layerCount = 1;
        break;
    case D3D10DDIRESOURCE_TEXTURECUBE:
        v->baseMip = c->TexCube.MostDetailedMip;
        v->mipCount = (c->TexCube.MipLevels == (UINT)-1) ? (v->res->mipLevels - v->baseMip) : c->TexCube.MipLevels;
        v->baseLayer = c->TexCube.First2DArrayFace;
        v->layerCount = (c->TexCube.NumCubes ? c->TexCube.NumCubes : 1u) * 6u;
        break;
    default:
        v->baseMip = c->Tex2D.MostDetailedMip;
        v->mipCount = (c->Tex2D.MipLevels == (UINT)-1) ? (v->res->mipLevels - v->baseMip) : c->Tex2D.MipLevels;
        v->baseLayer = c->Tex2D.FirstArraySlice;
        v->layerCount = c->Tex2D.ArraySize ? c->Tex2D.ArraySize : 1u;
        break;
    }
    if (v->mipCount == 0) v->mipCount = 1;
    RefreshImageView(d, v, true);
}

static void APIENTRY VkCreateRtv(D3D10DDI_HDEVICE hDev, const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW* c,
                                 D3D10DDI_HRENDERTARGETVIEW hView, D3D10DDI_HRTRENDERTARGETVIEW)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = new (hView.pDrvPrivate) EpiVkView();
    v->res = Res(c->hDrvResource);
    v->format = (c->Format != DXGI_FORMAT_UNKNOWN) ? c->Format : (v->res ? v->res->format : DXGI_FORMAT_UNKNOWN);
    v->fmtInfo = EpiVkGetFormatInfo(v->format);
    v->dim = c->ResourceDimension;
    v->mipCount = 1;
    switch (c->ResourceDimension) {
    case D3D10DDIRESOURCE_TEXTURE1D:
        v->baseMip = c->Tex1D.MipSlice; v->baseLayer = c->Tex1D.FirstArraySlice; v->layerCount = c->Tex1D.ArraySize ? c->Tex1D.ArraySize : 1u; break;
    case D3D10DDIRESOURCE_TEXTURE3D:
        v->baseMip = c->Tex3D.MipSlice; v->baseLayer = c->Tex3D.FirstW; v->layerCount = 1; break;
    default:
        v->baseMip = c->Tex2D.MipSlice; v->baseLayer = c->Tex2D.FirstArraySlice; v->layerCount = c->Tex2D.ArraySize ? c->Tex2D.ArraySize : 1u; break;
    }
    RefreshImageView(d, v, false);
}

static void APIENTRY VkCreateDsv(D3D10DDI_HDEVICE hDev, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW* c,
                                 D3D10DDI_HDEPTHSTENCILVIEW hView, D3D10DDI_HRTDEPTHSTENCILVIEW)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkView* v = new (hView.pDrvPrivate) EpiVkView();
    v->res = Res(c->hDrvResource);
    v->format = (c->Format != DXGI_FORMAT_UNKNOWN) ? c->Format : (v->res ? v->res->format : DXGI_FORMAT_D32_FLOAT);
    v->fmtInfo = EpiVkGetFormatInfo(v->format);
    v->dim = c->ResourceDimension;
    v->mipCount = 1;
    v->baseMip = c->Tex2D.MipSlice;
    v->baseLayer = c->Tex2D.FirstArraySlice;
    v->layerCount = c->Tex2D.ArraySize ? c->Tex2D.ArraySize : 1u;
    RefreshImageView(d, v, false);
}

static void DestroyViewCommon(EpiVkDevice* d, EpiVkView* v)
{
    if (!v) return;
    SubmitAndWait(d, false);
    for (UINT i = 0; i < 32; ++i) {
        if (d->vsSrv[i] == v) d->vsSrv[i] = nullptr;
        if (d->psSrv[i] == v) d->psSrv[i] = nullptr;
    }
    for (UINT i = 0; i < 8; ++i) {
        if (d->rtvs[i] == v) d->rtvs[i] = nullptr;
    }
    if (d->dsv == v) d->dsv = nullptr;
    if (v->imgView) d->vk.DestroyImageView(d->dev, v->imgView, nullptr);
    if (v->bufView) d->vk.DestroyBufferView(d->dev, v->bufView, nullptr);
    v->~EpiVkView();
}
static void APIENTRY VkDestroySrv(D3D10DDI_HDEVICE hDev, D3D10DDI_HSHADERRESOURCEVIEW h) { DestroyViewCommon(Dev(hDev), static_cast<EpiVkView*>(h.pDrvPrivate)); }
static void APIENTRY VkDestroyRtv(D3D10DDI_HDEVICE hDev, D3D10DDI_HRENDERTARGETVIEW h)   { DestroyViewCommon(Dev(hDev), static_cast<EpiVkView*>(h.pDrvPrivate)); }
static void APIENTRY VkDestroyDsv(D3D10DDI_HDEVICE hDev, D3D10DDI_HDEPTHSTENCILVIEW h)   { DestroyViewCommon(Dev(hDev), static_cast<EpiVkView*>(h.pDrvPrivate)); }

// ---- Shaders ----

static SIZE_T APIENTRY VkCalcPrivateShaderSize(D3D10DDI_HDEVICE, const UINT*, const D3D11_1DDIARG_STAGE_IO_SIGNATURES*)
{
    return sizeof(EpiVkShader);
}
static SIZE_T APIENTRY VkCalcPrivateGsSoSize(D3D10DDI_HDEVICE, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT*, const D3D11_1DDIARG_STAGE_IO_SIGNATURES*)
{
    return sizeof(EpiVkShader);
}
static SIZE_T APIENTRY VkCalcPrivateTessShaderSize(D3D10DDI_HDEVICE, const UINT*, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES*)
{
    return sizeof(EpiVkShader);
}

static void CreateShaderCommon(EpiVkDevice* d, const UINT* pCode, D3D10DDI_HSHADER hSh,
                               const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSig, bool isPixel)
{
    EpiVkShader* sh = new (hSh.pDrvPrivate) EpiVkShader();
    sh->magic = EPI_VK_SHADER_MAGIC;
    sh->isPixel = isPixel;
    if (!pCode || pCode[1] < 2u || pCode[1] > 1048576u) {
        d->um->pfnSetErrorCb(d->hRtCoreLayer, E_INVALIDARG);
        return;
    }
    sh->rawCode.assign(pCode, pCode + pCode[1]);
    if (pSig) {
        if (pSig->pInputSignature && pSig->NumInputSignatureEntries > 0)
            sh->inSig.assign(pSig->pInputSignature, pSig->pInputSignature + pSig->NumInputSignatureEntries);
        if (pSig->pOutputSignature && pSig->NumOutputSignatureEntries > 0)
            sh->outSig.assign(pSig->pOutputSignature, pSig->pOutputSignature + pSig->NumOutputSignatureEntries);
    }

    char err[128] = {};
    if (!EpiVkCompileDxbcToSpirv(pCode, pSig, isPixel, false, false, &sh->variants[0], err, sizeof(err))) {
        EpiVkLog("Create%sShader compile failed: %s", isPixel ? "Pixel" : "Vertex", err);
        d->um->pfnSetErrorCb(d->hRtCoreLayer, E_FAIL);
        return;
    }
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smci.codeSize = sh->variants[0].spirv.size() * sizeof(uint32_t);
    smci.pCode = sh->variants[0].spirv.data();
    const VkResult vr = d->vk.CreateShaderModule(d->dev, &smci, nullptr, &sh->variantMods[0]);
    if (vr != VK_SUCCESS) {
        EpiVkLog("vkCreateShaderModule (%s) -> %d", isPixel ? "PS" : "VS", (int)vr);
        d->um->pfnSetErrorCb(d->hRtCoreLayer, E_FAIL);
    }
}

static void APIENTRY VkCreateVs(D3D10DDI_HDEVICE hDev, const UINT* pCode, D3D10DDI_HSHADER hSh,
                                D3D10DDI_HRTSHADER, const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSig)
{
    CreateShaderCommon(Dev(hDev), pCode, hSh, pSig, false);
}

static void APIENTRY VkCreatePs(D3D10DDI_HDEVICE hDev, const UINT* pCode, D3D10DDI_HSHADER hSh,
                                D3D10DDI_HRTSHADER, const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSig)
{
    CreateShaderCommon(Dev(hDev), pCode, hSh, pSig, true);
}

// P0 fix: explicitly construct EpiVkShader and reject unsupported stages cleanly so DestroyShader never crashes!
static void RejectUnsupportedShader(EpiVkDevice* d, D3D10DDI_HSHADER hSh, const char* stage)
{
    EpiVkShader* sh = new (hSh.pDrvPrivate) EpiVkShader();
    sh->magic = EPI_VK_SHADER_MAGIC;
    EpiVkLog("Unsupported shader stage %s -> E_NOTIMPL", stage);
    d->um->pfnSetErrorCb(d->hRtCoreLayer, E_NOTIMPL);
}
static void APIENTRY VkCreateGs(D3D10DDI_HDEVICE hDev, const UINT*, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER, const D3D11_1DDIARG_STAGE_IO_SIGNATURES*)
{ RejectUnsupportedShader(Dev(hDev), hSh, "GS"); }
static void APIENTRY VkCreateGsSo(D3D10DDI_HDEVICE hDev, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT*, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER, const D3D11_1DDIARG_STAGE_IO_SIGNATURES*)
{ RejectUnsupportedShader(Dev(hDev), hSh, "GS_SO"); }
static void APIENTRY VkCreateHs(D3D10DDI_HDEVICE hDev, const UINT*, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES*)
{ RejectUnsupportedShader(Dev(hDev), hSh, "HS"); }
static void APIENTRY VkCreateDs(D3D10DDI_HDEVICE hDev, const UINT*, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES*)
{ RejectUnsupportedShader(Dev(hDev), hSh, "DS"); }
static void APIENTRY VkCreateCs(D3D10DDI_HDEVICE hDev, const UINT*, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER)
{ RejectUnsupportedShader(Dev(hDev), hSh, "CS"); }

static void APIENTRY VkDestroyShader(D3D10DDI_HDEVICE hDev, D3D10DDI_HSHADER hSh)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkShader* sh = static_cast<EpiVkShader*>(hSh.pDrvPrivate);
    if (!sh || sh->magic != EPI_VK_SHADER_MAGIC) return;
    SubmitAndWait(d, false);
    if (d->vs == sh) d->vs = nullptr;
    if (d->ps == sh) d->ps = nullptr;
    for (auto it = d->pipeCache.begin(); it != d->pipeCache.end(); ) {
        if (it->first.vs == sh || it->first.ps == sh) {
            d->vk.DestroyPipeline(d->dev, it->second.pipeline, nullptr);
            d->vk.DestroyPipelineLayout(d->dev, it->second.layout, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->dev, it->second.dsl, nullptr);
            it = d->pipeCache.erase(it);
        } else {
            ++it;
        }
    }
    for (int i = 0; i < 4; ++i) {
        if (sh->variantMods[i]) d->vk.DestroyShaderModule(d->dev, sh->variantMods[i], nullptr);
    }
    sh->magic = 0;
    sh->~EpiVkShader();
}

// ---- Pipeline State Objects ----

static SIZE_T APIENTRY VkCalcPrivateIlSize(D3D10DDI_HDEVICE, const D3D10DDIARG_CREATEELEMENTLAYOUT*) { return sizeof(EpiVkInputLayout); }
static void APIENTRY VkCreateIl(D3D10DDI_HDEVICE, const D3D10DDIARG_CREATEELEMENTLAYOUT* c,
                                D3D10DDI_HELEMENTLAYOUT h, D3D10DDI_HRTELEMENTLAYOUT)
{
    EpiVkInputLayout* il = new (h.pDrvPrivate) EpiVkInputLayout();
    if (c->pVertexElements && c->NumElements > 0)
        il->elems.assign(c->pVertexElements, c->pVertexElements + c->NumElements);
}
static void APIENTRY VkDestroyIl(D3D10DDI_HDEVICE hDev, D3D10DDI_HELEMENTLAYOUT h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkInputLayout* il = static_cast<EpiVkInputLayout*>(h.pDrvPrivate);
    if (!il) return;
    SubmitAndWait(d, false);
    if (d->il == il) d->il = nullptr;
    for (auto it = d->pipeCache.begin(); it != d->pipeCache.end(); ) {
        if (it->first.il == il) {
            d->vk.DestroyPipeline(d->dev, it->second.pipeline, nullptr);
            d->vk.DestroyPipelineLayout(d->dev, it->second.layout, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->dev, it->second.dsl, nullptr);
            it = d->pipeCache.erase(it);
        } else ++it;
    }
    il->~EpiVkInputLayout();
}

static SIZE_T APIENTRY VkCalcPrivateBlendSize(D3D10DDI_HDEVICE, const D3D11_1_DDI_BLEND_DESC*) { return sizeof(EpiVkBlendState); }
static void APIENTRY VkCreateBlend(D3D10DDI_HDEVICE, const D3D11_1_DDI_BLEND_DESC* c,
                                   D3D10DDI_HBLENDSTATE h, D3D10DDI_HRTBLENDSTATE)
{
    EpiVkBlendState* bs = new (h.pDrvPrivate) EpiVkBlendState();
    bs->desc = *c;
    const auto& rt0 = c->RenderTarget[0];
    bs->usesDualSource = rt0.BlendEnable && (
        EpiVkBlendUsesSrc1(rt0.SrcBlend) || EpiVkBlendUsesSrc1(rt0.DestBlend) ||
        EpiVkBlendUsesSrc1(rt0.SrcBlendAlpha) || EpiVkBlendUsesSrc1(rt0.DestBlendAlpha));
}
static void APIENTRY VkDestroyBlend(D3D10DDI_HDEVICE hDev, D3D10DDI_HBLENDSTATE h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkBlendState* bs = static_cast<EpiVkBlendState*>(h.pDrvPrivate);
    if (!bs) return;
    SubmitAndWait(d, false);
    if (d->blend == bs) d->blend = nullptr;
    for (auto it = d->pipeCache.begin(); it != d->pipeCache.end(); ) {
        if (it->first.blend == bs) {
            d->vk.DestroyPipeline(d->dev, it->second.pipeline, nullptr);
            d->vk.DestroyPipelineLayout(d->dev, it->second.layout, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->dev, it->second.dsl, nullptr);
            it = d->pipeCache.erase(it);
        } else ++it;
    }
    bs->~EpiVkBlendState();
}

static SIZE_T APIENTRY VkCalcPrivateDssSize(D3D10DDI_HDEVICE, const D3D10_DDI_DEPTH_STENCIL_DESC*) { return sizeof(EpiVkDepthStencilState); }
static void APIENTRY VkCreateDss(D3D10DDI_HDEVICE, const D3D10_DDI_DEPTH_STENCIL_DESC* c,
                                 D3D10DDI_HDEPTHSTENCILSTATE h, D3D10DDI_HRTDEPTHSTENCILSTATE)
{
    EpiVkDepthStencilState* s = new (h.pDrvPrivate) EpiVkDepthStencilState();
    s->desc = *c;
}
static void APIENTRY VkDestroyDss(D3D10DDI_HDEVICE hDev, D3D10DDI_HDEPTHSTENCILSTATE h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkDepthStencilState* s = static_cast<EpiVkDepthStencilState*>(h.pDrvPrivate);
    if (!s) return;
    SubmitAndWait(d, false);
    if (d->dss == s) d->dss = nullptr;
    for (auto it = d->pipeCache.begin(); it != d->pipeCache.end(); ) {
        if (it->first.dss == s) {
            d->vk.DestroyPipeline(d->dev, it->second.pipeline, nullptr);
            d->vk.DestroyPipelineLayout(d->dev, it->second.layout, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->dev, it->second.dsl, nullptr);
            it = d->pipeCache.erase(it);
        } else ++it;
    }
    s->~EpiVkDepthStencilState();
}

static SIZE_T APIENTRY VkCalcPrivateRastSize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDI_RASTERIZER_DESC*) { return sizeof(EpiVkRasterizerState); }
static void APIENTRY VkCreateRast(D3D10DDI_HDEVICE, const D3DWDDM2_0DDI_RASTERIZER_DESC* c,
                                  D3D10DDI_HRASTERIZERSTATE h, D3D10DDI_HRTRASTERIZERSTATE)
{
    EpiVkRasterizerState* r = new (h.pDrvPrivate) EpiVkRasterizerState();
    r->desc = *c;
}
static void APIENTRY VkDestroyRast(D3D10DDI_HDEVICE hDev, D3D10DDI_HRASTERIZERSTATE h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkRasterizerState* r = static_cast<EpiVkRasterizerState*>(h.pDrvPrivate);
    if (!r) return;
    SubmitAndWait(d, false);
    if (d->rast == r) d->rast = nullptr;
    for (auto it = d->pipeCache.begin(); it != d->pipeCache.end(); ) {
        if (it->first.rast == r) {
            d->vk.DestroyPipeline(d->dev, it->second.pipeline, nullptr);
            d->vk.DestroyPipelineLayout(d->dev, it->second.layout, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->dev, it->second.dsl, nullptr);
            it = d->pipeCache.erase(it);
        } else ++it;
    }
    r->~EpiVkRasterizerState();
}

static SIZE_T APIENTRY VkCalcPrivateSamplerSize(D3D10DDI_HDEVICE, const D3D10_DDI_SAMPLER_DESC*) { return sizeof(EpiVkSampler); }
static void APIENTRY VkCreateSampler(D3D10DDI_HDEVICE hDev, const D3D10_DDI_SAMPLER_DESC* c,
                                     D3D10DDI_HSAMPLER h, D3D10DDI_HRTSAMPLER)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkSampler* s = new (h.pDrvPrivate) EpiVkSampler();
    const UINT flt = (UINT)c->Filter;
    const bool aniso = (flt & 0x40u) != 0;
    const bool cmp = (flt & 0x80u) != 0;
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.minFilter = (aniso || (flt & 0x10u)) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.magFilter = (aniso || (flt & 0x04u)) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.mipmapMode = (aniso || (flt & 0x01u)) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = EpiVkAddressMode(c->AddressU);
    sci.addressModeV = EpiVkAddressMode(c->AddressV);
    sci.addressModeW = EpiVkAddressMode(c->AddressW);
    sci.mipLodBias = c->MipLODBias;
    sci.anisotropyEnable = (aniso && d->physFeats.samplerAnisotropy && c->MaxAnisotropy > 1) ? VK_TRUE : VK_FALSE;
    sci.maxAnisotropy = (float)std::max<UINT>(1u, std::min<UINT>(c->MaxAnisotropy, 16u));
    sci.compareEnable = cmp ? VK_TRUE : VK_FALSE;
    sci.compareOp = EpiVkCompareOp(c->ComparisonFunc);
    sci.minLod = c->MinLOD;
    sci.maxLod = c->MaxLOD;
    sci.borderColor = (c->BorderColor[0] > 0.5f && c->BorderColor[1] > 0.5f && c->BorderColor[2] > 0.5f)
        ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
        : (c->BorderColor[3] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK);
    d->vk.CreateSampler(d->dev, &sci, nullptr, &s->sampler);
}
static void APIENTRY VkDestroySampler(D3D10DDI_HDEVICE hDev, D3D10DDI_HSAMPLER h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkSampler* s = static_cast<EpiVkSampler*>(h.pDrvPrivate);
    if (!s) return;
    SubmitAndWait(d, false);
    for (UINT i = 0; i < 16; ++i) {
        if (d->vsSmp[i] == s) d->vsSmp[i] = nullptr;
        if (d->psSmp[i] == s) d->psSmp[i] = nullptr;
    }
    if (s->sampler) d->vk.DestroySampler(d->dev, s->sampler, nullptr);
    s->~EpiVkSampler();
}

// ---- Queries ----

static SIZE_T APIENTRY VkCalcPrivateQuerySize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATEQUERY*) { return sizeof(EpiVkQuery); }
static void APIENTRY VkCreateQuery(D3D10DDI_HDEVICE, const D3DWDDM2_0DDIARG_CREATEQUERY* c, D3D10DDI_HQUERY h, D3D10DDI_HRTQUERY)
{
    EpiVkQuery* q = new (h.pDrvPrivate) EpiVkQuery();
    q->type = c->Query;
}
static void APIENTRY VkDestroyQuery(D3D10DDI_HDEVICE, D3D10DDI_HQUERY h)
{
    EpiVkQuery* q = static_cast<EpiVkQuery*>(h.pDrvPrivate);
    if (q) q->~EpiVkQuery();
}
static void APIENTRY VkQueryBegin(D3D10DDI_HDEVICE, D3D10DDI_HQUERY) {}
static void APIENTRY VkQueryEnd(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkQuery* q = static_cast<EpiVkQuery*>(h.pDrvPrivate);
    if (q) q->targetSubmit = d->completedSubmit + (d->cmdRecording ? 1ULL : 0ULL);
}
static void APIENTRY VkQueryGetData(D3D10DDI_HDEVICE hDev, D3D10DDI_HQUERY h, VOID* pData, UINT dataSize, UINT flags)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkQuery* q = static_cast<EpiVkQuery*>(h.pDrvPrivate);
    if (!q) return;
    if (q->targetSubmit > d->completedSubmit) {
        if (flags & D3D10_DDI_GET_DATA_DO_NOT_FLUSH) {
            d->um->pfnSetErrorCb(d->hRtCoreLayer, DXGI_DDI_ERR_WASSTILLDRAWING);
            return;
        }
        SubmitAndWait(d, false);
    }
    if (pData && dataSize > 0) {
        memset(pData, 0, dataSize);
        if (q->type == D3D10DDI_QUERY_EVENT && dataSize >= sizeof(BOOL)) {
            *static_cast<BOOL*>(pData) = TRUE;
        }
    }
}

// ---- State Binding DDIs ----

static void APIENTRY VkVsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { Dev(h)->vs = static_cast<EpiVkShader*>(s.pDrvPrivate); }
static void APIENTRY VkPsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s) { Dev(h)->ps = static_cast<EpiVkShader*>(s.pDrvPrivate); }
static void APIENTRY VkVsSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT, const UINT*, const D3D11DDIARG_POINTERDATA*) { VkVsSetShader(h, s); }
static void APIENTRY VkPsSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT, const UINT*, const D3D11DDIARG_POINTERDATA*) { VkPsSetShader(h, s); }
static void APIENTRY VkIaSetInputLayout(D3D10DDI_HDEVICE h, D3D10DDI_HELEMENTLAYOUT l) { Dev(h)->il = static_cast<EpiVkInputLayout*>(l.pDrvPrivate); }
static void APIENTRY VkIaSetTopology(D3D10DDI_HDEVICE h, D3D10_DDI_PRIMITIVE_TOPOLOGY t) { Dev(h)->topology = t; }

static void APIENTRY VkIaSetVertexBuffers(D3D10DDI_HDEVICE h, UINT start, UINT num,
                                          const D3D10DDI_HRESOURCE* pBufs, const UINT* pStrides, const UINT* pOffsets)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && (start + i) < 16; ++i) {
        d->vbs[start + i] = pBufs ? Res(pBufs[i]) : nullptr;
        d->vbStrides[start + i] = pStrides ? pStrides[i] : 0u;
        d->vbOffsets[start + i] = pOffsets ? pOffsets[i] : 0u;
    }
}

static void APIENTRY VkIaSetIndexBuffer(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hBuf, DXGI_FORMAT fmt, UINT off)
{
    EpiVkDevice* d = Dev(h);
    d->ib = Res(hBuf);
    d->ibFormat = fmt;
    d->ibOffset = off;
}

static void APIENTRY VkVsSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT num,
                                            const D3D10DDI_HRESOURCE* pBufs, const UINT* pFirst, const UINT* pCount)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && (start + i) < 16; ++i) {
        d->vsCb[start + i] = pBufs ? Res(pBufs[i]) : nullptr;
        d->vsCbFirst[start + i] = pFirst ? pFirst[i] : 0u;
        d->vsCbCount[start + i] = pCount ? pCount[i] : 0u;
    }
}

static void APIENTRY VkPsSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT num,
                                            const D3D10DDI_HRESOURCE* pBufs, const UINT* pFirst, const UINT* pCount)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && (start + i) < 16; ++i) {
        d->psCb[start + i] = pBufs ? Res(pBufs[i]) : nullptr;
        d->psCbFirst[start + i] = pFirst ? pFirst[i] : 0u;
        d->psCbCount[start + i] = pCount ? pCount[i] : 0u;
    }
}

static void APIENTRY VkVsSetShaderResources(D3D10DDI_HDEVICE h, UINT offset, UINT num, const D3D10DDI_HSHADERRESOURCEVIEW* pViews)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && (offset + i) < 32; ++i)
        d->vsSrv[offset + i] = pViews ? static_cast<EpiVkView*>(pViews[i].pDrvPrivate) : nullptr;
}

static void APIENTRY VkPsSetShaderResources(D3D10DDI_HDEVICE h, UINT offset, UINT num, const D3D10DDI_HSHADERRESOURCEVIEW* pViews)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && (offset + i) < 32; ++i)
        d->psSrv[offset + i] = pViews ? static_cast<EpiVkView*>(pViews[i].pDrvPrivate) : nullptr;
}

static void APIENTRY VkVsSetSamplers(D3D10DDI_HDEVICE h, UINT offset, UINT num, const D3D10DDI_HSAMPLER* pSmps)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && (offset + i) < 16; ++i)
        d->vsSmp[offset + i] = pSmps ? static_cast<EpiVkSampler*>(pSmps[i].pDrvPrivate) : nullptr;
}

static void APIENTRY VkPsSetSamplers(D3D10DDI_HDEVICE h, UINT offset, UINT num, const D3D10DDI_HSAMPLER* pSmps)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && (offset + i) < 16; ++i)
        d->psSmp[offset + i] = pSmps ? static_cast<EpiVkSampler*>(pSmps[i].pDrvPrivate) : nullptr;
}

static void APIENTRY VkSetBlendState(D3D10DDI_HDEVICE h, D3D10DDI_HBLENDSTATE s, const FLOAT factor[4], UINT mask)
{
    EpiVkDevice* d = Dev(h);
    d->blend = static_cast<EpiVkBlendState*>(s.pDrvPrivate);
    if (factor) memcpy(d->blendFactor, factor, sizeof(d->blendFactor));
    d->sampleMask = mask;
}

static void APIENTRY VkSetDepthStencilState(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILSTATE s, UINT ref)
{
    EpiVkDevice* d = Dev(h);
    d->dss = static_cast<EpiVkDepthStencilState*>(s.pDrvPrivate);
    d->stencilRef = ref;
}

static void APIENTRY VkSetRasterizerState(D3D10DDI_HDEVICE h, D3D10DDI_HRASTERIZERSTATE s)
{
    Dev(h)->rast = static_cast<EpiVkRasterizerState*>(s.pDrvPrivate);
}

static void APIENTRY VkSetRenderTargets(D3D10DDI_HDEVICE h, const D3D10DDI_HRENDERTARGETVIEW* pRtvs, UINT numRtvs,
                                        UINT /*clearSlots*/, D3D10DDI_HDEPTHSTENCILVIEW hDsv,
                                        const D3D11DDI_HUNORDEREDACCESSVIEW*, const UINT*, UINT, UINT, UINT, UINT)
{
    EpiVkDevice* d = Dev(h);
    EndRendering(d);
    d->rtvCount = std::min<UINT>(numRtvs, 8u);
    for (UINT i = 0; i < d->rtvCount; ++i)
        d->rtvs[i] = pRtvs ? static_cast<EpiVkView*>(pRtvs[i].pDrvPrivate) : nullptr;
    for (UINT i = d->rtvCount; i < 8u; ++i) d->rtvs[i] = nullptr;
    d->dsv = static_cast<EpiVkView*>(hDsv.pDrvPrivate);
}

static void APIENTRY VkSetViewports(D3D10DDI_HDEVICE h, UINT num, UINT /*clear*/, const D3D10_DDI_VIEWPORT* pVps)
{
    EpiVkDevice* d = Dev(h);
    d->vpCount = std::min<UINT>(num, 16u);
    if (pVps && d->vpCount > 0) memcpy(d->viewports, pVps, d->vpCount * sizeof(D3D10_DDI_VIEWPORT));
}

static void APIENTRY VkSetScissorRects(D3D10DDI_HDEVICE h, UINT num, UINT /*clear*/, const D3D10_DDI_RECT* pRects)
{
    EpiVkDevice* d = Dev(h);
    d->scCount = std::min<UINT>(num, 16u);
    if (pRects && d->scCount > 0) memcpy(d->scissors, pRects, d->scCount * sizeof(D3D10_DDI_RECT));
}

// ---- Clears & Draws ----

static void APIENTRY VkClearRtv(D3D10DDI_HDEVICE hDev, D3D10DDI_HRENDERTARGETVIEW hRtv, FLOAT color[4])
{
    EpiVkDevice* d = Dev(hDev);
    EndRendering(d);
    EpiVkView* v = static_cast<EpiVkView*>(hRtv.pDrvPrivate);
    if (!v || !v->res || v->res->b.img == VK_NULL_HANDLE || d->deviceLost) return;
    ++d->cntClears;

    v->res->b.kmdDirtyToImg = false;
    TransitionImage(d, v->res, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (!d->cmdRecording) return;

    VkClearColorValue cv = {};
    if (v->fmtInfo.isA8) {
        cv.float32[0] = color[3];
    } else {
        cv.float32[0] = color[0]; cv.float32[1] = color[1]; cv.float32[2] = color[2]; cv.float32[3] = color[3];
    }
    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, v->baseMip, v->mipCount, v->baseLayer, v->layerCount };
    d->vk.CmdClearColorImage(d->cmd, v->res->b.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &rng);
    if (v->res->b.hAlloc) v->res->b.imgDirtyToKmd = true;
}

static void APIENTRY VkClearDsv(D3D10DDI_HDEVICE hDev, D3D10DDI_HDEPTHSTENCILVIEW hDsv, UINT flags, FLOAT depth, UINT8 stencil)
{
    EpiVkDevice* d = Dev(hDev);
    EndRendering(d);
    EpiVkView* v = static_cast<EpiVkView*>(hDsv.pDrvPrivate);
    if (!v || !v->res || v->res->b.img == VK_NULL_HANDLE || d->deviceLost) return;
    ++d->cntClears;

    TransitionImage(d, v->res, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (!d->cmdRecording) return;
    VkClearDepthStencilValue dsv = { depth, stencil };
    VkImageAspectFlags asp = 0;
    if ((flags & D3D10_DDI_CLEAR_DEPTH) && (v->fmtInfo.aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) asp |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if ((flags & D3D10_DDI_CLEAR_STENCIL) && (v->fmtInfo.aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) asp |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!asp) return;
    VkImageSubresourceRange rng = { asp, v->baseMip, v->mipCount, v->baseLayer, v->layerCount };
    d->vk.CmdClearDepthStencilImage(d->cmd, v->res->b.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dsv, 1, &rng);
}

static void APIENTRY VkClearView(D3D10DDI_HDEVICE hDev, D3D11DDI_HANDLETYPE viewType, VOID* hView,
                                 const FLOAT color[4], const D3D10_DDI_RECT* pRects, UINT numRects)
{
    if (viewType != D3D10DDI_HT_RENDERTARGETVIEW || !hView) return;
    if (numRects == 0 || !pRects) {
        FLOAT c[4] = { color[0], color[1], color[2], color[3] };
        D3D10DDI_HRENDERTARGETVIEW rtv = { hView };
        VkClearRtv(hDev, rtv, c);
        return;
    }
    EpiVkDevice* d = Dev(hDev);
    EndRendering(d);
    EpiVkView* v = static_cast<EpiVkView*>(hView);
    if (!v->res || v->res->b.img == VK_NULL_HANDLE || d->deviceLost) return;
    ++d->cntClears;

    if (v->res->b.kmdDirtyToImg) SyncKmdToImage(d, v->res);
    TransitionImage(d, v->res, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (!d->cmdRecording) return;

    VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    att.imageView = RefreshImageView(d, v, false);
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { MipDim(v->res->width, v->baseMip), MipDim(v->res->height, v->baseMip) } };
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &att;
    d->vk.CmdBeginRendering(d->cmd, &ri);

    VkClearAttachment ca = {};
    ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ca.colorAttachment = 0;
    if (v->fmtInfo.isA8) ca.clearValue.color.float32[0] = color[3];
    else memcpy(ca.clearValue.color.float32, color, 16);

    for (UINT i = 0; i < numRects; ++i) {
        const LONG l = std::max<LONG>(0, pRects[i].left);
        const LONG t = std::max<LONG>(0, pRects[i].top);
        const LONG r = std::max<LONG>(l, pRects[i].right);
        const LONG b = std::max<LONG>(t, pRects[i].bottom);
        if (r > l && b > t) {
            VkClearRect cr = { { { (int32_t)l, (int32_t)t }, { (uint32_t)(r - l), (uint32_t)(b - t) } }, 0, 1 };
            d->vk.CmdClearAttachments(d->cmd, 1, &ca, 1, &cr);
        }
    }
    d->vk.CmdEndRendering(d->cmd);
    if (v->res->b.hAlloc) v->res->b.imgDirtyToKmd = true;
}

static void APIENTRY VkDraw(D3D10DDI_HDEVICE hDev, UINT vertexCount, UINT startVertex)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkPipeEntry* pipe = nullptr;
    if (!PrepareDraw(d, &pipe)) return;
    d->vk.CmdDraw(d->cmd, vertexCount, 1, startVertex, 0);
    ++d->cntDraws;
}

static void APIENTRY VkDrawInstanced(D3D10DDI_HDEVICE hDev, UINT vertexCount, UINT instanceCount,
                                     UINT startVertex, UINT startInstance)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkPipeEntry* pipe = nullptr;
    if (!PrepareDraw(d, &pipe)) return;
    d->vk.CmdDraw(d->cmd, vertexCount, instanceCount, startVertex, startInstance);
    ++d->cntDraws;
}

static void APIENTRY VkDrawIndexed(D3D10DDI_HDEVICE hDev, UINT indexCount, UINT startIndex, INT baseVertex)
{
    EpiVkDevice* d = Dev(hDev);
    if (!d->ib) return;
    EpiVkPipeEntry* pipe = nullptr;
    if (!PrepareDraw(d, &pipe)) return;
    VkBuffer ib = d->ib->b.activeBuf ? d->ib->b.activeBuf : d->ib->b.buf;
    if (!ib) return;
    const VkIndexType it = (d->ibFormat == DXGI_FORMAT_R32_UINT) ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    d->vk.CmdBindIndexBuffer(d->cmd, ib, d->ib->b.activeOffset + d->ibOffset, it);
    d->vk.CmdDrawIndexed(d->cmd, indexCount, 1, startIndex, baseVertex, 0);
    ++d->cntDraws;
}

static void APIENTRY VkDrawIndexedInstanced(D3D10DDI_HDEVICE hDev, UINT indexCount, UINT instanceCount,
                                            UINT startIndex, INT baseVertex, UINT startInstance)
{
    EpiVkDevice* d = Dev(hDev);
    if (!d->ib) return;
    EpiVkPipeEntry* pipe = nullptr;
    if (!PrepareDraw(d, &pipe)) return;
    VkBuffer ib = d->ib->b.activeBuf ? d->ib->b.activeBuf : d->ib->b.buf;
    if (!ib) return;
    const VkIndexType it = (d->ibFormat == DXGI_FORMAT_R32_UINT) ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    d->vk.CmdBindIndexBuffer(d->cmd, ib, d->ib->b.activeOffset + d->ibOffset, it);
    d->vk.CmdDrawIndexed(d->cmd, indexCount, instanceCount, startIndex, baseVertex, startInstance);
    ++d->cntDraws;
}

// Everything rendered so far becomes visible to other processes at a Flush, Present or ResolveSharedResource, not only
// the surface that is presented. DirectComposition draws glyph/icon atlases and presents just one of them, so all dirty
// shadow images have to be written back. Returns the number of surfaces written.
static UINT PublishDirtySurfaces(EpiVkDevice* d)
{
    UINT n = 0;
    for (EpiVkResource* r : d->kmdResources) {
        if (r && r->b.imgDirtyToKmd) { SyncImageToKmd(d, r); ++n; }
    }
    return n;
}

static BOOL APIENTRY VkFlush(D3D10DDI_HDEVICE hDev, UINT /*contextType*/, UINT /*flags*/)
{
    EpiVkDevice* d = Dev(hDev);
    (void)PublishDirtySurfaces(d);
    SubmitAndWait(d, true);
    return !d->deviceLost;
}

// ---- DXGI 1.4 DDIs ----

static HRESULT PresentOne(EpiVkDevice* d, EpiVkResource* src, EpiVkResource* dst, void* dxgiCtx,
                          UINT flagsVal, UINT dirtyCount, const RECT* dirtyRects)
{
    if (d->deviceLost) return D3DDDIERR_DEVICEREMOVED;
    if (!src || !src->b.hAlloc || !d->hContext) return E_INVALIDARG;
    const UINT published = PublishDirtySurfaces(d);
    SubmitAndWait(d, true);
    if (d->deviceLost) return D3DDDIERR_DEVICEREMOVED;

    if (dst && dst != src && dst->b.hAlloc && src->fmtInfo.blockBytes == 4 && dst->fmtInfo.blockBytes == 4) {
        D3DDDICB_LOCK2 lkS = { src->b.hAlloc };
        D3DDDICB_LOCK2 lkD = { dst->b.hAlloc };
        if (SUCCEEDED(d->kt->pfnLock2Cb(d->hRtDevice.handle, &lkS)) && lkS.pData) {
            if (SUCCEEDED(d->kt->pfnLock2Cb(d->hRtDevice.handle, &lkD)) && lkD.pData) {
                const UINT copyW = std::min(src->width, dst->width);
                const UINT copyH = std::min(src->height, dst->height);
                const UINT offX = (dst->width > copyW) ? ((dst->width - copyW) / 2u) : 0u;
                const UINT offY = (dst->height > copyH + offX) ? (dst->height - copyH - offX) : 0u;
                const uint8_t* sp = static_cast<const uint8_t*>(lkS.pData);
                uint8_t* dp = static_cast<uint8_t*>(lkD.pData);
                const size_t rowB = (size_t)copyW * 4u;
                for (UINT y = 0; y < copyH; ++y) {
                    memcpy(dp + (size_t)(offY + y) * dst->b.kmdPitch + (size_t)offX * 4u,
                           sp + (size_t)y * src->b.kmdPitch, rowB);
                }
                D3DDDICB_UNLOCK2 ulD = { dst->b.hAlloc };
                (void)d->kt->pfnUnlock2Cb(d->hRtDevice.handle, &ulD);
            }
            D3DDDICB_UNLOCK2 ulS = { src->b.hAlloc };
            (void)d->kt->pfnUnlock2Cb(d->hRtDevice.handle, &ulS);
        }
    }

    DXGIDDICB_PRESENT p = {};
    p.hSrcAllocation = src->b.hAlloc;
    p.hDstAllocation = dst ? dst->b.hAlloc : 0u;
    p.pDXGIContext = dxgiCtx;
    p.hContext = d->hContext;
    const HRESULT hr = d->dxgi->pfnPresentCb(d->hRtDevice.handle, &p);
    const LONG n = InterlockedIncrement(&d->cntPresents);
    if (n <= 8 || (n % 300) == 0 || FAILED(hr)) {
        EpiVkLog("Present #%ld src=0x%X dst=0x%X fl=0x%X dr=%u pub=%u draws=%ld clears=%ld copies=%ld submits=%ld -> 0x%08X",
                 n, src->b.hAlloc, p.hDstAllocation, flagsVal, dirtyCount, published,
                 d->cntDraws, d->cntClears, d->cntCopies, d->cntSubmits, (UINT)hr);
    }
    return hr;
}

static HRESULT APIENTRY VkDxgiPresent(DXGI_DDI_ARG_PRESENT* p)
{
    return PresentOne(DevX(p->hDevice), ResX(p->hSurfaceToPresent), ResX(p->hDstResource), p->pDXGIContext, p->Flags.Value, 0, nullptr);
}

static HRESULT APIENTRY VkDxgiPresent1(DXGI_DDI_ARG_PRESENT1* p)
{
    p->BackBufferMultiplicity = 1;
    if (p->SurfacesToPresent == 0) return S_OK;
    return PresentOne(DevX(p->hDevice), ResX(p->phSurfacesToPresent[0].hSurface), ResX(p->hDstResource), p->pDXGIContext,
                      p->Flags.Value, p->DirtyRects, p->pDirtyRects);
}

static HRESULT DxgiBlitImpl(EpiVkDevice* d, EpiVkResource* dst, UINT dstSub, EpiVkResource* src, UINT srcSub,
                            const RECT& srcRect, const RECT& dstRect)
{
    if (d->deviceLost) return D3DDDIERR_DEVICEREMOVED;
    if (!dst || !src || !dst->b.img || !src->b.img) return E_INVALIDARG;
    EndRendering(d);
    if (src->b.kmdDirtyToImg) SyncKmdToImage(d, src);
    if (dst != src && dst->b.kmdDirtyToImg) SyncKmdToImage(d, dst);

    const UINT dm = dstSub % dst->mipLevels, ds = dstSub / dst->mipLevels;
    const UINT sm = srcSub % src->mipLevels, ss = srcSub / src->mipLevels;
    if (dst == src) {
        TransitionImage(d, dst, VK_IMAGE_LAYOUT_GENERAL);
    } else {
        TransitionImage(d, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        TransitionImage(d, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    }
    if (!d->cmdRecording) return E_FAIL;

    VkImageBlit bl = {};
    bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, sm, ss, 1 };
    bl.srcOffsets[0] = { (int32_t)srcRect.left, (int32_t)srcRect.top, 0 };
    bl.srcOffsets[1] = { (int32_t)srcRect.right, (int32_t)srcRect.bottom, 1 };
    bl.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, dm, ds, 1 };
    bl.dstOffsets[0] = { (int32_t)dstRect.left, (int32_t)dstRect.top, 0 };
    bl.dstOffsets[1] = { (int32_t)dstRect.right, (int32_t)dstRect.bottom, 1 };
    d->vk.CmdBlitImage(d->cmd,
        src->b.img, (dst == src) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        dst->b.img, (dst == src) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1, &bl, VK_FILTER_LINEAR);
    if (dst->b.hAlloc) dst->b.imgDirtyToKmd = true;
    ++d->cntCopies;
    return S_OK;
}

static HRESULT APIENTRY VkDxgiBlt(DXGI_DDI_ARG_BLT* p)
{
    EpiVkResource* dst = ResX(p->hDstResource);
    EpiVkResource* src = ResX(p->hSrcResource);
    if (!dst || !src) return E_INVALIDARG;
    RECT sr = { 0, 0, (LONG)src->width, (LONG)src->height };
    RECT dr = { (LONG)p->DstLeft, (LONG)p->DstTop, (LONG)p->DstRight, (LONG)p->DstBottom };
    return DxgiBlitImpl(DevX(p->hDevice), dst, p->DstSubresource, src, p->SrcSubresource, sr, dr);
}

static HRESULT APIENTRY VkDxgiBlt1(DXGI_DDI_ARG_BLT1* p)
{
    EpiVkResource* dst = ResX(p->hDstResource);
    EpiVkResource* src = ResX(p->hSrcResource);
    if (!dst || !src) return E_INVALIDARG;
    RECT sr = { (LONG)p->SrcLeft, (LONG)p->SrcTop, (LONG)p->SrcRight, (LONG)p->SrcBottom };
    RECT dr = { (LONG)p->DstLeft, (LONG)p->DstTop, (LONG)p->DstRight, (LONG)p->DstBottom };
    return DxgiBlitImpl(DevX(p->hDevice), dst, p->DstSubresource, src, p->SrcSubresource, sr, dr);
}

static HRESULT APIENTRY VkDxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE* p)
{
    EpiVkDevice* d = DevX(p->hDevice);
    EpiVkResource* r = ResX(p->hResource);
    if (!r || !r->b.hAlloc) return E_INVALIDARG;
    D3DDDICB_SETDISPLAYMODE a = {};
    a.hPrimaryAllocation = r->b.hAlloc;
    const HRESULT hr = d->kt->pfnSetDisplayModeCb(d->hRtDevice.handle, &a);
    EpiVkLog("SetDisplayMode hAlloc=0x%X -> 0x%08X", a.hPrimaryAllocation, (UINT)hr);
    return hr;
}

static HRESULT APIENTRY VkDxgiRotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES* p)
{
    if (p->Resources < 2) return S_OK;
    EpiVkDevice* d = DevX(p->hDevice);
    SubmitAndWait(d, false);
    const EpiVkResBody keep = ResX(p->pResources[0])->b;
    for (UINT i = 0; i + 1 < p->Resources; ++i) ResX(p->pResources[i])->b = ResX(p->pResources[i + 1])->b;
    ResX(p->pResources[p->Resources - 1])->b = keep;
    return S_OK;
}

static HRESULT APIENTRY VkDxgiResolveShared(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE* p)
{
    EpiVkDevice* d = DevX(p->hDevice);
    (void)PublishDirtySurfaces(d);
    SubmitAndWait(d, true);
    return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : S_OK;
}

static HRESULT APIENTRY VkDxgiQueryResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY* p)
{
    for (UINT i = 0; i < p->Resources; ++i) p->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
    return S_OK;
}

static HRESULT APIENTRY VkDxgiReclaimResources(DXGI_DDI_ARG_RECLAIMRESOURCES* p)
{
    for (UINT i = 0; p->pDiscarded && i < p->Resources; ++i) p->pDiscarded[i] = FALSE;
    return S_OK;
}

static void APIENTRY VkDestroyDevice(D3D10DDI_HDEVICE hDev)
{
    EpiVkDevice* d = Dev(hDev);
    if (!d) return;
    EpiVkLog("DestroyDevice draws=%ld clears=%ld copies=%ld presents=%ld submits=%ld pipes=%ld lost=%d",
             d->cntDraws, d->cntClears, d->cntCopies, d->cntPresents, d->cntSubmits, d->cntPipelines, (int)d->deviceLost);
    LogLatency(d);
    if (!GpuIdle(d, EPI_VK_WAIT_NS)) {
        EpiVkLog("DestroyDevice: the GPU did not finish, the Vulkan device is leaked");
    }

    if (d->dev) {
        if (!d->deviceLost) {
            SubmitAndWait(d, false);
            d->vk.DeviceWaitIdle(d->dev);
        }
        for (auto& kv : d->pipeCache) {
            d->vk.DestroyPipeline(d->dev, kv.second.pipeline, nullptr);
            d->vk.DestroyPipelineLayout(d->dev, kv.second.layout, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->dev, kv.second.dsl, nullptr);
        }
        d->pipeCache.clear();
        DestroyRingBufViews(d);
        if (d->dummySampler) d->vk.DestroySampler(d->dev, d->dummySampler, nullptr);
        if (d->dummyImgView) d->vk.DestroyImageView(d->dev, d->dummyImgView, nullptr);
        if (d->dummyImg) d->vk.DestroyImage(d->dev, d->dummyImg, nullptr);
        if (d->dummyImgMem) d->vk.FreeMemory(d->dev, d->dummyImgMem, nullptr);
        if (d->dummyBufView) d->vk.DestroyBufferView(d->dev, d->dummyBufView, nullptr);
        if (d->dummyBuf) d->vk.DestroyBuffer(d->dev, d->dummyBuf, nullptr);
        if (d->dummyBufMem) d->vk.FreeMemory(d->dev, d->dummyBufMem, nullptr);
        if (d->ringBuf) d->vk.DestroyBuffer(d->dev, d->ringBuf, nullptr);
        if (d->ringMem) d->vk.FreeMemory(d->dev, d->ringMem, nullptr);
        if (d->descPool) d->vk.DestroyDescriptorPool(d->dev, d->descPool, nullptr);
        if (d->fence) d->vk.DestroyFence(d->dev, d->fence, nullptr);
        if (d->cmdPool) d->vk.DestroyCommandPool(d->dev, d->cmdPool, nullptr);
        d->vk.DestroyDevice(d->dev, nullptr);
    }
    if (d->instance) d->vk.DestroyInstance(d->instance, nullptr);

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

} // namespace

// Runs one job on a Vulkan device of its own. The answer is kept for the life of the process: the runtime opens the
// adapter more than once for one device, and all of them have to report the same caps. Losing a device clears a
// positive answer.
bool EpiVkGpuUsable()
{
    AcquireSRWLockExclusive(&g_ProbeLock);
    LONG state = g_ProbeState;
    if (state == 0) {
        const uint64_t t0 = NowUs();
        void* mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(EpiVkDevice));
        if (mem) {
            EpiVkDevice* d = new (mem) EpiVkDevice();
            state = InitVulkanDevice(d) ? 1 : 2;
            D3D10DDI_HDEVICE h = {};
            h.pDrvPrivate = d;
            VkDestroyDevice(h);
            HeapFree(GetProcessHeap(), 0, mem);
        } else {
            state = 2;
        }
        const LONG prev = InterlockedCompareExchange(&g_ProbeState, state, 0);
        if (prev != 0) state = prev;
        EpiVkLog("GPU probe: %s (%llu us)", state == 1 ? "works" : "not usable", (unsigned long long)(NowUs() - t0));
    }
    ReleaseSRWLockExclusive(&g_ProbeLock);
    return state == 1;
}

HRESULT EpiVkCreateDeviceImpl(EpiVkAdapter* a, D3D10DDIARG_CREATEDEVICE* p)
{
    if (p->Interface != D3DWDDM2_0_DDI_INTERFACE_VERSION) {
        EpiVkLog("CreateDevice unsupported Interface=0x%08X", p->Interface);
        return E_NOTIMPL;
    }
    EpiVkDevice* d = new (p->hDrvDevice.pDrvPrivate) EpiVkDevice();
    d->adapter = a;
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
    }

    if (!d->hContext || !d->hPagingQueue || !InitVulkanDevice(d)) {
        EpiVkLog("CreateDevice init failed (ctxHr=0x%08X pqHr=0x%08X)", (UINT)hrCtx, (UINT)hrPq);
        // Mark Vulkan unusable for this process so the next OpenAdapter falls straight back to WARP
        // even if a Vulkan-only probe would succeed while KMD context/paging-queue creation fails.
        InterlockedExchange(&g_ProbeState, 2);
        VkDestroyDevice({ d });
        return E_FAIL;
    }

    // Fill all WDDM 2.0 device function slots with safe stubs first
    D3DWDDM2_0DDI_DEVICEFUNCS* f = p->pWDDM2_0DeviceFuncs;
    {
        void** slots = reinterpret_cast<void**>(f);
        const size_t n = sizeof(*f) / sizeof(void*);
        for (size_t i = 0; i < n; ++i) slots[i] = reinterpret_cast<void*>(&EpiVkStubVoid);
    }
    f->pfnCalcPrivateGeometryShaderWithStreamOutput = VkCalcPrivateGsSoSize;
    f->pfnCalcPrivateTessellationShaderSize = VkCalcPrivateTessShaderSize;
    f->pfnCalcPrivateUnorderedAccessViewSize = reinterpret_cast<PFND3DWDDM2_0DDI_CALCPRIVATEUNORDEREDACCESSVIEWSIZE>(&EpiVkStubSize);
    f->pfnCalcPrivateDeferredContextSize = reinterpret_cast<PFND3D11DDI_CALCPRIVATEDEFERREDCONTEXTSIZE>(&EpiVkStubSize);
    f->pfnCalcPrivateCommandListSize = reinterpret_cast<PFND3D11DDI_CALCPRIVATECOMMANDLISTSIZE>(&EpiVkStubSize);

    // Core implemented DDIs
    f->pfnDefaultConstantBufferUpdateSubresourceUP = VkResourceUpdateSubresourceUP;
    f->pfnResourceUpdateSubresourceUP = VkResourceUpdateSubresourceUP;
    f->pfnVsSetConstantBuffers = VkVsSetConstantBuffers;
    f->pfnPsSetConstantBuffers = VkPsSetConstantBuffers;
    f->pfnVsSetShaderResources = VkVsSetShaderResources;
    f->pfnPsSetShaderResources = VkPsSetShaderResources;
    f->pfnVsSetSamplers = VkVsSetSamplers;
    f->pfnPsSetSamplers = VkPsSetSamplers;
    f->pfnVsSetShader = VkVsSetShader;
    f->pfnPsSetShader = VkPsSetShader;
    f->pfnVsSetShaderWithIfaces = VkVsSetShaderIfaces;
    f->pfnPsSetShaderWithIfaces = VkPsSetShaderIfaces;
    f->pfnIaSetInputLayout = VkIaSetInputLayout;
    f->pfnIaSetVertexBuffers = VkIaSetVertexBuffers;
    f->pfnIaSetIndexBuffer = VkIaSetIndexBuffer;
    f->pfnIaSetTopology = VkIaSetTopology;
    f->pfnSetRenderTargets = VkSetRenderTargets;
    f->pfnSetBlendState = VkSetBlendState;
    f->pfnSetDepthStencilState = VkSetDepthStencilState;
    f->pfnSetRasterizerState = VkSetRasterizerState;
    f->pfnSetViewports = VkSetViewports;
    f->pfnSetScissorRects = VkSetScissorRects;
    f->pfnClearRenderTargetView = VkClearRtv;
    f->pfnClearDepthStencilView = VkClearDsv;
    f->pfnClearView = VkClearView;
    f->pfnDraw = VkDraw;
    f->pfnDrawInstanced = VkDrawInstanced;
    f->pfnDrawIndexed = VkDrawIndexed;
    f->pfnDrawIndexedInstanced = VkDrawIndexedInstanced;
    f->pfnFlush = VkFlush;
    f->pfnResourceCopy = VkResourceCopy;
    f->pfnResourceConvert = VkResourceCopy;
    f->pfnResourceCopyRegion = VkResourceCopyRegion;
    f->pfnResourceConvertRegion = VkResourceCopyRegion;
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
    f->pfnCalcPrivateShaderSize = VkCalcPrivateShaderSize;
    f->pfnCreateVertexShader = VkCreateVs;
    f->pfnCreatePixelShader = VkCreatePs;
    f->pfnCreateGeometryShader = VkCreateGs;
    f->pfnCreateGeometryShaderWithStreamOutput = VkCreateGsSo;
    f->pfnCreateHullShader = VkCreateHs;
    f->pfnCreateDomainShader = VkCreateDs;
    f->pfnCreateComputeShader = VkCreateCs;
    f->pfnDestroyShader = VkDestroyShader;
    f->pfnCalcPrivateSamplerSize = VkCalcPrivateSamplerSize;
    f->pfnCreateSampler = VkCreateSampler;
    f->pfnDestroySampler = VkDestroySampler;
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
    f->pfnDestroyDevice = VkDestroyDevice;

    // DXGI 1.4 base functions: default unhandled MPO/Gamma/Duration slots to E_NOTIMPL!
    DXGI1_4_DDI_BASE_FUNCTIONS* x = p->DXGIBaseDDI.pDXGIDDIBaseFunctions5;
    {
        void** slots = reinterpret_cast<void**>(x);
        const size_t n = sizeof(*x) / sizeof(void*);
        for (size_t i = 0; i < n; ++i) slots[i] = reinterpret_cast<void*>(&EpiVkStubNotImpl);
    }
    x->pfnPresent = VkDxgiPresent;
    x->pfnPresent1 = VkDxgiPresent1;
    x->pfnBlt = VkDxgiBlt;
    x->pfnBlt1 = VkDxgiBlt1;
    x->pfnSetDisplayMode = VkDxgiSetDisplayMode;
    x->pfnRotateResourceIdentities = VkDxgiRotate;
    x->pfnResolveSharedResource = VkDxgiResolveShared;
    x->pfnQueryResourceResidency = VkDxgiQueryResidency;
    x->pfnSetResourcePriority = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_SETRESOURCEPRIORITY*)>(&EpiVkStubOk);
    x->pfnOfferResources = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_OFFERRESOURCES*)>(&EpiVkStubOk);
    x->pfnReclaimResources = VkDxgiReclaimResources;
    x->pfnTrimResidencySet = reinterpret_cast<HRESULT (APIENTRY*)(DXGI_DDI_ARG_TRIMRESIDENCYSET*)>(&EpiVkStubOk);

    d->ready = true;
    EpiVkLog("CreateDevice S_OK (Adreno Turnip WDDM 2.0, ctx=%p pq=0x%X)", d->hContext, d->hPagingQueue);
    return S_OK;
}
