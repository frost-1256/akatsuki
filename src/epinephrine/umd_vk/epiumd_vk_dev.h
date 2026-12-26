// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - device, resource, and DDI definitions.
#pragma once

#include "epiumd_vk_fmt.h"
#include "epiumd_vk_dxbc.h"

#include <unordered_map>
#include <vector>

void EpiVkLog(const char* fmt, ...);

// Dynamic Vulkan function table loaded directly from vulkan_freedreno.dll (no vulkan-1.dll needed).
struct EpiVkFuncs {
    HMODULE hMod = nullptr;
    PFN_vkGetInstanceProcAddr pfnGipa = nullptr;

    // Global
    PFN_vkCreateInstance CreateInstance = nullptr;
    // Instance
    PFN_vkDestroyInstance DestroyInstance = nullptr;
    PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices = nullptr;
    PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties = nullptr;
    PFN_vkGetPhysicalDeviceFeatures GetPhysicalDeviceFeatures = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties = nullptr;
    PFN_vkCreateDevice CreateDevice = nullptr;
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
    // Device
    PFN_vkDestroyDevice DestroyDevice = nullptr;
    PFN_vkGetDeviceQueue GetDeviceQueue = nullptr;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
    PFN_vkQueueSubmit QueueSubmit = nullptr;
    PFN_vkQueueWaitIdle QueueWaitIdle = nullptr;
    PFN_vkCreateCommandPool CreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
    PFN_vkResetCommandPool ResetCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
    PFN_vkCreateFence CreateFence = nullptr;
    PFN_vkDestroyFence DestroyFence = nullptr;
    PFN_vkWaitForFences WaitForFences = nullptr;
    PFN_vkResetFences ResetFences = nullptr;
    PFN_vkGetFenceStatus GetFenceStatus = nullptr;
    PFN_vkAllocateMemory AllocateMemory = nullptr;
    PFN_vkFreeMemory FreeMemory = nullptr;
    PFN_vkMapMemory MapMemory = nullptr;
    PFN_vkUnmapMemory UnmapMemory = nullptr;
    PFN_vkCreateBuffer CreateBuffer = nullptr;
    PFN_vkDestroyBuffer DestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements = nullptr;
    PFN_vkBindBufferMemory BindBufferMemory = nullptr;
    PFN_vkCreateBufferView CreateBufferView = nullptr;
    PFN_vkDestroyBufferView DestroyBufferView = nullptr;
    PFN_vkCreateImage CreateImage = nullptr;
    PFN_vkDestroyImage DestroyImage = nullptr;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements = nullptr;
    PFN_vkBindImageMemory BindImageMemory = nullptr;
    PFN_vkCreateImageView CreateImageView = nullptr;
    PFN_vkDestroyImageView DestroyImageView = nullptr;
    PFN_vkCreateSampler CreateSampler = nullptr;
    PFN_vkDestroySampler DestroySampler = nullptr;
    PFN_vkCreateShaderModule CreateShaderModule = nullptr;
    PFN_vkDestroyShaderModule DestroyShaderModule = nullptr;
    PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout = nullptr;
    PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout = nullptr;
    PFN_vkCreatePipelineLayout CreatePipelineLayout = nullptr;
    PFN_vkDestroyPipelineLayout DestroyPipelineLayout = nullptr;
    PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines = nullptr;
    PFN_vkDestroyPipeline DestroyPipeline = nullptr;
    PFN_vkCreateDescriptorPool CreateDescriptorPool = nullptr;
    PFN_vkDestroyDescriptorPool DestroyDescriptorPool = nullptr;
    PFN_vkResetDescriptorPool ResetDescriptorPool = nullptr;
    PFN_vkAllocateDescriptorSets AllocateDescriptorSets = nullptr;
    PFN_vkUpdateDescriptorSets UpdateDescriptorSets = nullptr;
    // Cmd
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier = nullptr;
    PFN_vkCmdClearColorImage CmdClearColorImage = nullptr;
    PFN_vkCmdClearDepthStencilImage CmdClearDepthStencilImage = nullptr;
    PFN_vkCmdClearAttachments CmdClearAttachments = nullptr;
    PFN_vkCmdCopyBuffer CmdCopyBuffer = nullptr;
    PFN_vkCmdCopyImage CmdCopyImage = nullptr;
    PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage = nullptr;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer = nullptr;
    PFN_vkCmdFillBuffer CmdFillBuffer = nullptr;
    PFN_vkCmdBlitImage CmdBlitImage = nullptr;
    PFN_vkCmdBeginRendering CmdBeginRendering = nullptr;
    PFN_vkCmdEndRendering CmdEndRendering = nullptr;
    PFN_vkCmdBindPipeline CmdBindPipeline = nullptr;
    PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets = nullptr;
    PFN_vkCmdBindVertexBuffers CmdBindVertexBuffers = nullptr;
    PFN_vkCmdBindIndexBuffer CmdBindIndexBuffer = nullptr;
    PFN_vkCmdSetViewport CmdSetViewport = nullptr;
    PFN_vkCmdSetScissor CmdSetScissor = nullptr;
    PFN_vkCmdSetBlendConstants CmdSetBlendConstants = nullptr;
    PFN_vkCmdSetStencilReference CmdSetStencilReference = nullptr;
    PFN_vkCmdDraw CmdDraw = nullptr;
    PFN_vkCmdDrawIndexed CmdDrawIndexed = nullptr;
};

struct EpiVkAdapter {
    D3D10DDI_HRTADAPTER hRtAdapter;
    UINT Interface, Version;
    const D3DDDI_ADAPTERCALLBACKS* Cb;
    EPI_VK_ADAPTER_INFO Info;
    HRESULT InfoHr;
};

// Rotatable backing body for swapchain / resource identity rotation.
struct EpiVkResBody {
    // KMD backing (present / primary / shared surfaces only)
    D3DKMT_HANDLE hAlloc = 0;
    D3DKMT_HANDLE hKMResource = 0;
    D3DGPU_VIRTUAL_ADDRESS kmdGpuVa = 0;
    ULONG kmdBytes = 0;
    ULONG kmdPitch = 0;
    bool kmdCached = false;       // CPU-cached KMD allocation (GDI / WARP shadow)
    bool kmdPrimary = false;
    bool kmdShared = false;
    bool kmdOpened = false;
    void* kmdLockPtr = nullptr;   // cached Lock2 mapping when kmdCached

    // Zero-copy imported VkBuffer bound at kmdGpuVa (when kmdGpuVa != 0 && !kmdCached)
    VkBuffer kmdBuf = VK_NULL_HANDLE;
    VkDeviceMemory kmdMem = VK_NULL_HANDLE;

    // Vulkan native backing
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory bufMem = VK_NULL_HANDLE;
    void* bufMapped = nullptr;
    uint64_t bufSize = 0;

    // Dynamic ring redirect (for DISCARD / UpdateSubresourceUP on buffers)
    VkBuffer activeBuf = VK_NULL_HANDLE;
    uint64_t activeOffset = 0;
    bool inRing = false;

    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory imgMem = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;

    // Sync state between KMD linear buffer and internal OPTIMAL VkImage
    bool kmdDirtyToImg = false;
    bool imgDirtyToKmd = false;
};

struct EpiVkResource {
    ULONG magic = 0x524B5645u; // 'EVKR'
    D3D10DDI_HRTRESOURCE hRt = {};
    D3D10DDIRESOURCE_TYPE dim = D3D10DDIRESOURCE_TEXTURE2D;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    EpiVkFormatInfo fmtInfo = {};
    UINT width = 1, height = 1, depth = 1;
    UINT mipLevels = 1, arraySize = 1;
    UINT bindFlags = 0, miscFlags = 0, usage = 0, mapFlags = 0;
    bool isBuffer = false;
    bool isStaging = false;

    // CPU staging shadow for staging textures / Lock2 map
    VkBuffer stageBuf = VK_NULL_HANDLE;
    VkDeviceMemory stageMem = VK_NULL_HANDLE;
    void* stageMapped = nullptr;
    uint64_t stageSize = 0;
    UINT mappedSubresource = 0;
    D3D10_DDI_MAP mappedType = D3D10_DDI_MAP_WRITE;
    bool isMapped = false;

    EpiVkResBody b;
};

struct EpiVkView {
    ULONG magic = 0x564B5645u; // 'EVKV'
    EpiVkResource* res = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    EpiVkFormatInfo fmtInfo = {};
    D3D10DDIRESOURCE_TYPE dim = D3D10DDIRESOURCE_TEXTURE2D;
    UINT baseMip = 0, mipCount = 1;
    UINT baseLayer = 0, layerCount = 1;
    UINT bufFirstElem = 0, bufNumElems = 0;
    VkImageView imgView = VK_NULL_HANDLE;
    VkBufferView bufView = VK_NULL_HANDLE;
    // Cached against res->b.img so RotateResourceIdentities refreshes view cleanly!
    VkImage cachedImg = VK_NULL_HANDLE;
};

struct EpiVkShader {
    ULONG magic = 0x534B5645u; // 'EVKS'
    bool isPixel = false;
    std::vector<UINT> rawCode;
    std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2> inSig;
    std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2> outSig;

    // 4 shader variants indexed by (dualSource ? 1 : 0) | (a8Rtv0 ? 2 : 0)
    EpiVkCompiledShader variants[4];
    VkShaderModule variantMods[4] = {};
};

struct EpiVkInputLayout {
    ULONG magic = 0x4C4B5645u; // 'EVKL'
    std::vector<D3D10DDIARG_INPUT_ELEMENT_DESC> elems;
};

struct EpiVkBlendState {
    ULONG magic = 0x424B5645u; // 'EVKB'
    D3D11_1_DDI_BLEND_DESC desc = {};
    bool usesDualSource = false;
};

struct EpiVkDepthStencilState {
    ULONG magic = 0x444B5645u; // 'EVKD'
    D3D10_DDI_DEPTH_STENCIL_DESC desc = {};
};

struct EpiVkRasterizerState {
    ULONG magic = 0x5A4B5645u; // 'EVKZ'
    D3DWDDM2_0DDI_RASTERIZER_DESC desc = {};
};

struct EpiVkSampler {
    ULONG magic = 0x4D4B5645u; // 'EVKM'
    VkSampler sampler = VK_NULL_HANDLE;
};

struct EpiVkQuery {
    ULONG magic = 0x514B5645u; // 'EVKQ'
    D3D10DDI_QUERY type = D3D10DDI_QUERY_EVENT;
    uint64_t targetSubmit = 0;
};

struct EpiVkPipeKey {
    EpiVkShader* vs;
    EpiVkShader* ps;
    EpiVkInputLayout* il;
    EpiVkBlendState* blend;
    EpiVkDepthStencilState* dss;
    EpiVkRasterizerState* rast;
    VkPrimitiveTopology topo;
    UINT rtvCount;
    VkFormat rtvFmt[8];
    VkFormat dsvFmt;
    bool dualSrc;
    bool a8Rtv0;
    UINT vbStrides[16];
    uint16_t vbMask;

    bool operator==(const EpiVkPipeKey& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
};

struct EpiVkPipeKeyHash {
    size_t operator()(const EpiVkPipeKey& k) const {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&k);
        uint64_t h = 14695981039346656037ULL;
        for (size_t i = 0; i < sizeof(k); ++i) { h ^= p[i]; h *= 1099511628211ULL; }
        return (size_t)h;
    }
};

struct EpiVkPipeEntry {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    std::vector<EpiVkShaderBinding> bindings;
};

// Time from vkQueueSubmit to the end of the fence wait
struct EpiVkLatency {
    static constexpr uint32_t c_EdgeUs[] = { 500, 1000, 1500, 2000, 2500, 3000, 4000, 5000, 6000, 8000, 10000, 12000, 14000,
                                             16000, 20000, 25000, 33000, 50000, 70000, 90000, 120000, 200000, 500000 };
    static constexpr uint32_t c_Buckets = (uint32_t)(sizeof(c_EdgeUs) / sizeof(c_EdgeUs[0])) + 1u;
    uint32_t bucket[c_Buckets] = {};
    uint32_t count = 0, over50Ms = 0, maxUs = 0;
};

struct EpiVkDevice {
    ULONG magic = 0x564B5645u; // 'EVKV'
    EpiVkAdapter* adapter = nullptr;
    D3D10DDI_HRTDEVICE hRtDevice = {};
    const D3DDDI_DEVICECALLBACKS* kt = nullptr;
    D3D10DDI_HRTCORELAYER hRtCoreLayer = {};
    const D3D11DDI_CORELAYER_DEVICECALLBACKS* um = nullptr;
    const D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS* um20 = nullptr;
    DXGI_DDI_BASE_CALLBACKS* dxgi = nullptr;

    // WDDM 2.0 KMD handles
    HANDLE hContext = nullptr;
    D3DKMT_HANDLE hPagingQueue = 0;
    D3DKMT_HANDLE hPagingFence = 0;

    // Vulkan device state
    EpiVkFuncs vk;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physDev = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties physProps = {};
    VkPhysicalDeviceFeatures physFeats = {};
    VkPhysicalDeviceMemoryProperties memProps = {};
    uint32_t queueFamily = 0;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    bool cmdRecording = false;
    bool inRendering = false;
    bool deviceLost = false;
    bool ready = false;        // CreateDevice has succeeded; before that, errors only make it fail
    // The device was lost while the GPU could still be running the last command buffer. vk then has stubs in place of
    // the functions that destroy or free something (vkLive has the real ones), so everything in use is leaked.
    bool gpuPending = false;
    EpiVkFuncs vkLive;
    uint64_t completedSubmit = 0;
    EpiVkLatency latency;
    ULONGLONG latencyLogged = GetTickCount64();

    // Ring staging / dynamic uniform & vertex buffer (16 MB persistently mapped)
    VkBuffer ringBuf = VK_NULL_HANDLE;
    VkDeviceMemory ringMem = VK_NULL_HANDLE;
    uint8_t* ringMapped = nullptr;
    uint64_t ringSize = 0;
    uint64_t ringPos = 0;
    std::vector<EpiVkResource*> ringBackedBuffers;
    // Typed-buffer views into the ring; valid until the command buffer that uses them has completed
    std::vector<VkBufferView> ringBufViews;

    // Dummy fallback descriptors so unbound shader slots are always valid
    VkBuffer dummyBuf = VK_NULL_HANDLE;
    VkDeviceMemory dummyBufMem = VK_NULL_HANDLE;
    VkBufferView dummyBufView = VK_NULL_HANDLE;
    VkImage dummyImg = VK_NULL_HANDLE;
    VkDeviceMemory dummyImgMem = VK_NULL_HANDLE;
    VkImageView dummyImgView = VK_NULL_HANDLE;
    VkSampler dummySampler = VK_NULL_HANDLE;

    // Tracked KMD-backed resources (so Flush/Present syncs modified shared/primary textures)
    std::vector<EpiVkResource*> kmdResources;

    // Pipeline cache
    std::unordered_map<EpiVkPipeKey, EpiVkPipeEntry, EpiVkPipeKeyHash> pipeCache;

    // Bound D3D11 graphics state
    EpiVkShader* vs = nullptr;
    EpiVkShader* ps = nullptr;
    EpiVkInputLayout* il = nullptr;
    EpiVkBlendState* blend = nullptr;
    float blendFactor[4] = { 1, 1, 1, 1 };
    UINT sampleMask = 0xFFFFFFFFu;
    EpiVkDepthStencilState* dss = nullptr;
    UINT stencilRef = 0;
    EpiVkRasterizerState* rast = nullptr;
    D3D10_DDI_PRIMITIVE_TOPOLOGY topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;

    EpiVkResource* vbs[16] = {};
    UINT vbStrides[16] = {};
    UINT vbOffsets[16] = {};
    EpiVkResource* ib = nullptr;
    DXGI_FORMAT ibFormat = DXGI_FORMAT_R16_UINT;
    UINT ibOffset = 0;

    EpiVkResource* vsCb[16] = {};
    UINT vsCbFirst[16] = {};
    UINT vsCbCount[16] = {};
    EpiVkView* vsSrv[32] = {};
    EpiVkSampler* vsSmp[16] = {};

    EpiVkResource* psCb[16] = {};
    UINT psCbFirst[16] = {};
    UINT psCbCount[16] = {};
    EpiVkView* psSrv[32] = {};
    EpiVkSampler* psSmp[16] = {};

    EpiVkView* rtvs[8] = {};
    UINT rtvCount = 0;
    EpiVkView* dsv = nullptr;

    D3D10_DDI_VIEWPORT viewports[16] = {};
    UINT vpCount = 0;
    D3D10_DDI_RECT scissors[16] = {};
    UINT scCount = 0;

    // Counters for diagnostics
    LONG cntDraws = 0, cntClears = 0, cntCopies = 0, cntPresents = 0, cntSubmits = 0, cntPipelines = 0;
};

HRESULT EpiVkCreateDeviceImpl(EpiVkAdapter* a, D3D10DDIARG_CREATEDEVICE* p);
bool EpiVkGpuUsable();
