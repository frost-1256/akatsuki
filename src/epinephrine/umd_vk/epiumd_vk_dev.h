// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - device, resource, and DDI definitions.
#pragma once

#include "epiumd_vk_fmt.h"
#include "epiumd_vk_alloc.h"
#include "epiumd_vk_dxbc.h"
#include "epiumd_vk_cache.h"

#include <memory>
#include <unordered_map>
#include <vector>

void EpiVkLog(const char* fmt, ...);
void EpiVkLogVerbose(const char* fmt, ...);

// ---- Vulkan functions, loaded directly from vulkan_freedreno.dll (no vulkan-1.dll needed) ----

#define EPI_VK_INSTANCE_FUNCS(X) \
    X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties2) X(GetPhysicalDeviceFeatures2) \
    X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceFormatProperties) \
    X(GetPhysicalDeviceImageFormatProperties) X(EnumerateDeviceExtensionProperties) X(CreateDevice) X(GetDeviceProcAddr)

// Not called any more once the device is lost while the GPU may still be busy
#define EPI_VK_DESTROY_FUNCS(X) \
    X(DestroyDevice) X(DestroyCommandPool) X(ResetCommandPool) X(DestroyFence) X(FreeMemory) X(UnmapMemory) \
    X(DestroyBuffer) X(DestroyBufferView) X(DestroyImage) X(DestroyImageView) X(DestroySampler) X(DestroyShaderModule) \
    X(DestroyDescriptorSetLayout) X(DestroyPipelineLayout) X(DestroyPipeline) \
    X(DestroyDescriptorPool) X(ResetDescriptorPool) X(DestroyQueryPool) X(ResetQueryPool)

#define EPI_VK_DEVICE_FUNCS(X) \
    X(GetDeviceQueue) X(DeviceWaitIdle) X(QueueSubmit) X(QueueBindSparse) X(CreateCommandPool) X(AllocateCommandBuffers) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CreateFence) X(WaitForFences) X(ResetFences) X(AllocateMemory) \
    X(MapMemory) X(CreateBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) X(CreateBufferView) X(CreateImage) \
    X(GetImageMemoryRequirements) X(GetImageSparseMemoryRequirements) X(BindImageMemory) X(CreateImageView) X(CreateSampler) X(CreateShaderModule) \
    X(CreateDescriptorSetLayout) X(CreatePipelineLayout) X(CreateGraphicsPipelines) \
    X(CreateComputePipelines) X(CreateDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CreateQueryPool) X(GetQueryPoolResults) X(CmdPipelineBarrier) X(CmdPipelineBarrier2) X(CmdClearColorImage) X(CmdClearDepthStencilImage) \
    X(CmdClearAttachments) X(CmdCopyBuffer) X(CmdUpdateBuffer) X(CmdFillBuffer) X(CmdCopyImage) X(CmdCopyBufferToImage) \
    X(CmdCopyImageToBuffer) X(CmdBlitImage) X(CmdResolveImage) X(CmdBeginRendering) X(CmdEndRendering) \
    X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdBindVertexBuffers2) X(CmdBindIndexBuffer) X(CmdSetViewport) \
    X(CmdSetScissor) X(CmdSetBlendConstants) X(CmdSetStencilReference) X(CmdDraw) X(CmdDrawIndexed) X(CmdDrawIndirect) \
    X(CmdDrawIndexedIndirect) X(CmdDispatch) X(CmdDispatchIndirect) X(CmdBeginQuery) X(CmdEndQuery) X(CmdWriteTimestamp)

#define EPI_VK_XFB_FUNCS(X) \
    X(CmdBindTransformFeedbackBuffersEXT) X(CmdBeginTransformFeedbackEXT) X(CmdEndTransformFeedbackEXT) \
    X(CmdDrawIndirectByteCountEXT) X(CmdBeginQueryIndexedEXT) X(CmdEndQueryIndexedEXT)

struct EpiVkFuncs {
    HMODULE hMod = nullptr;
    PFN_vkGetInstanceProcAddr pfnGipa = nullptr;
    PFN_vkCreateInstance CreateInstance = nullptr;
#define X(name) PFN_vk##name name = nullptr;
    EPI_VK_INSTANCE_FUNCS(X)
    EPI_VK_DESTROY_FUNCS(X)
    EPI_VK_DEVICE_FUNCS(X)
    EPI_VK_XFB_FUNCS(X)
#undef X
};

struct EpiVkAdapter {
    D3D10DDI_HRTADAPTER hRtAdapter;
    UINT Interface, Version;
    const D3DDDI_ADAPTERCALLBACKS* Cb;
    EPI_VK_ADAPTER_INFO Info;
    HRESULT InfoHr;
    LONG ProbeWord;       // probe result this adapter was opened with
    EpiVkAdapterCaps Caps;
    EpiVkD3d11Caps D3dCaps;
};

// ---- Memory ----

struct EpiVkSlab {
    VkBuffer buf = VK_NULL_HANDLE;
    EpiVkSubAlloc alloc;
    uint8_t* map = nullptr;
    uint32_t slices = 0;
};

// Linear memory that the CPU and the GPU see: the contents of a buffer or a staging texture, or the area through which
// a texture is written or read. It holds several copies ("slices"). MAP_WRITE_DISCARD moves on to one whose last GPU
// serial has completed, so the CPU never has to wait for draws that are still in flight.
struct EpiVkStore {
    std::vector<EpiVkSlab> slabs;
    std::vector<uint64_t> sliceUse;   // last command buffer serial that used each slice
    uint64_t bytes = 0;               // size of the contents
    uint64_t sliceBytes = 0;
    EpiVkSlices s;

    // Current slice
    VkBuffer buf = VK_NULL_HANDLE;
    uint64_t offset = 0;
    uint8_t* map = nullptr;
};

// Backing of a resource. RotateResourceIdentities exchanges it between resources.
struct EpiVkResBody {
    // KMD allocation (present, primary and shared surfaces only)
    D3DKMT_HANDLE hAlloc = 0;
    D3DKMT_HANDLE hKMResource = 0;
    D3DGPU_VIRTUAL_ADDRESS kmdGpuVa = 0;
    ULONG kmdBytes = 0;           // the pixels, rounded up to a page
    ULONG kmdPitch = 0;
    bool kmdCached = false;       // CPU-cached memory, which only the CPU may access (GDI, WARP)
    bool kmdOpened = false;
    uint8_t* kmdMap = nullptr;    // Lock2 mapping, kept until the resource is destroyed

    EPI_SURFACE_TRAILER* trailer = nullptr;   // in kmdMap, behind the pixels; nullptr when the surface has none
    uint64_t stampSeen = 0;       // the image holds what the surface had with this stamp
    uint64_t stampSerial = 0;     // command buffer that writes our own stamp
    uint32_t staleReads = 0;      // refreshes given up in a row because another process was writing

    // VkBuffer at kmdGpuVa
    VkBuffer kmdBuf = VK_NULL_HANDLE;
    VkDeviceMemory kmdMem = VK_NULL_HANDLE;
    EpiVkUse kmdUse;

    // Differences between the KMD surface and the image
    bool kmdDirtyToImg = false;
    bool imgDirtyToKmd = false;
    bool cpuPublish = false;      // store holds the pixels that go to the KMD surface after the submit
    bool blitted = false;         // DXGI has drawn a present into this surface already

    EpiVkStore store;             // contents (buffers, staging textures) or transfer area (textures)

    VkImage img = VK_NULL_HANDLE;
    EpiVkSubAlloc imgAlloc;
    uint64_t imgBytes = 0;
    // Dual-plane NV12 UV plane (VK_FORMAT_R8G8_UNORM, ceil(W/2) x ceil(H/2), same mips/arrayLayers).
    VkImage nv12UvImg = VK_NULL_HANDLE;
    EpiVkSubAlloc nv12UvAlloc;
    uint64_t nv12UvBytes = 0;
    bool imgReady = false;        // has defined contents and is in VK_IMAGE_LAYOUT_GENERAL
    uint64_t passId = 0;          // render pass that has the image as an attachment

    // GPU accesses to the buffer or the image
    EpiVkUse use;
    uint64_t lastUse = 0, lastWrite = 0;   // command buffer serials
};

// Refcounted tile-pool backing memory so active tile mappings retain their VkDeviceMemory
// even if the originating tile pool is shrunk or destroyed before tiles are unmapped.
struct EpiVkPoolMem {
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint64_t bytes = 0;
};

struct EpiVkPoolChunk {
    std::shared_ptr<EpiVkPoolMem> owner;
    uint32_t firstTile = 0;
    uint32_t tileCount = 0;
};

struct EpiVkPoolTile {
    std::shared_ptr<EpiVkPoolMem> owner;
    uint64_t offset = 0;
};

struct EpiVkTileBinding {
    std::shared_ptr<EpiVkPoolMem> owner;
    uint64_t offset = 0;

    VkDeviceMemory Mem() const { return owner ? owner->mem : VK_NULL_HANDLE; }
};

struct EpiVkTiledState {
    // Tile pool backing chunks and per-tile lookup table (isTilePool == true)
    std::vector<EpiVkPoolChunk> poolChunks;
    std::vector<EpiVkPoolTile> poolTiles;

    // Tiled resource layout and active binding mirror (isTiled == true)
    VkExtent3D tileGranularity = { 0, 0, 1 };
    uint32_t mipTailFirstLod = 0;
    uint64_t mipTailSize = 0;
    uint64_t mipTailOffset = 0;
    uint64_t mipTailStride = 0;
    bool singleMipTail = false;
    uint32_t packedTilesPerSlice = 0;
    uint32_t totalTiles = 0;
    std::vector<uint32_t> subresourceFirstTile;
    std::vector<uint32_t> packedFirstTile;
    std::vector<EpiVkTileBinding> tileMap;
};

struct EpiVkResource {
    ULONG magic = 0x524B5645u; // 'EVKR'
    D3D10DDI_HRTRESOURCE hRt = {};
    D3D10DDIRESOURCE_TYPE dim = D3D10DDIRESOURCE_TEXTURE2D;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    EpiVkFormatInfo fmtInfo = {};
    UINT width = 1, height = 1, depth = 1;
    UINT mipLevels = 1, arraySize = 1, samples = 1;
    UINT bindFlags = 0, miscFlags = 0, usage = 0, mapFlags = 0;
    UINT byteStride = 0;
    bool isBuffer = false;
    bool isStaging = false;       // staging texture: linear memory, no image
    bool isNv12 = false;          // DXGI_FORMAT_NV12: img = Y (R8_UNORM), nv12UvImg = UV (R8G8_UNORM)
    bool isTiled = false;         // D3DWDDM1_3DDI_RESOURCE_MISC_TILED
    bool isTilePool = false;      // D3DWDDM1_3DDI_RESOURCE_MISC_TILE_POOL
    bool msrtssCapable = false;   // created with VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT

    D3D10_DDI_MAP mappedType = D3D10_DDI_MAP_WRITE;
    bool isMapped = false;

    uint32_t soCounter = 0;       // stream output target: counter with the filled size, or 0

    EpiVkResBody b;
    std::unique_ptr<EpiVkTiledState> tiled;
};

enum class EpiVkViewKind : uint8_t { Srv, Rtv, Dsv, Uav };

struct EpiVkView {
    ULONG magic = 0x564B5645u; // 'EVKV'
    EpiVkViewKind kind = EpiVkViewKind::Srv;
    EpiVkResource* res = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    EpiVkFormatInfo fmtInfo = {};
    D3D10DDIRESOURCE_TYPE dim = D3D10DDIRESOURCE_TEXTURE2D;
    UINT baseMip = 0, mipCount = 1;
    UINT baseLayer = 0, layerCount = 1;     // depth slices for render targets and UAVs of 3D textures
    bool readOnlyDepth = false, readOnlyStencil = false;
    bool isNv12Uv = false;        // UV plane (R8G8_*) view of an NV12 texture

    // Buffers
    bool raw = false, structured = false;
    UINT firstElement = 0, elements = 0, elementBytes = 0;
    uint32_t counter = 0;                   // append/consume counter, or 0

    VkImageView imgView = VK_NULL_HANDLE;
    VkImage viewedImg = VK_NULL_HANDLE;     // image that imgView belongs to
    VkBufferView bufView = VK_NULL_HANDLE;
    VkBuffer viewedBuf = VK_NULL_HANDLE;    // buffer and slice that bufView belongs to
    uint64_t viewedOffset = 0;
};

// ---- Shaders and state objects ----

struct EpiVkVariantKey {
    bool dualSource = false;
    uint8_t a8Mask = 0;
    uint32_t hullId = 0, soId = 0;          // EpiVkShader::id
    bool operator==(const EpiVkVariantKey& o) const
    {
        return dualSource == o.dualSource && a8Mask == o.a8Mask && hullId == o.hullId && soId == o.soId;
    }
};

struct EpiVkVariant {
    EpiVkVariantKey key;
    EpiVkCompiledShader code;               // the SPIR-V is dropped once the module exists
    VkShaderModule module = VK_NULL_HANDLE; // VK_NULL_HANDLE: cannot be compiled
};

struct EpiVkShader {
    ULONG magic = 0x534B5645u; // 'EVKS'
    uint32_t id = 0;
    EpiVkShaderSource src;
    bool soOnly = false;                    // geometry shader object that only adds stream output to the stage before
    std::vector<std::unique_ptr<EpiVkVariant>> variants;
};

struct EpiVkInputLayout {
    ULONG magic = 0x4C4B5645u; // 'EVKL'
    std::vector<D3D10DDIARG_INPUT_ELEMENT_DESC> elems;
    uint32_t slotMask = 0;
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

// ---- Queries ----

// Vulkan allows one active query per type and command buffer, D3D any number that overlap in any way. The time line is
// cut into segments at every begin and end, and each query adds up the segments it covers.
enum EpiVkQueryClass : uint32_t { EpiVkQcOcclusion, EpiVkQcPipeline, EpiVkQcStream0, EpiVkQcStream1, EpiVkQcStream2,
                                  EpiVkQcStream3, EpiVkQcCount };

struct EpiVkQuery {
    ULONG magic = 0x514B5645u; // 'EVKQ'
    D3D10DDI_QUERY type = D3D10DDI_QUERY_EVENT;
    uint32_t classes = 0;        // bit per EpiVkQueryClass
    bool active = false;
    uint64_t endSerial = 0;      // the result is complete once this command buffer has run
    uint64_t data[11] = {};
    uint64_t stream[4][2] = {};  // primitives written, primitives needed
};

struct EpiVkQuerySegment {
    uint32_t cls, slot;
    std::vector<EpiVkQuery*> users;
};

struct EpiVkQueryClassState {
    std::vector<EpiVkQuery*> active;
    VkQueryPool pool = VK_NULL_HANDLE;
    uint32_t used = 0;           // slots used by this command buffer
    int32_t open = -1;           // slot of the segment being recorded
};

// ---- Pipelines ----

struct EpiVkPipeKey {
    const void* shader[5];       // VS, PS, GS, HS, DS by EpiVkStage
    const void* il;
    const void* blend;
    const void* dss;
    const void* rast;
    uint32_t topology;           // D3D10_DDI_PRIMITIVE_TOPOLOGY
    uint32_t sampleMask;
    VkFormat rtvFmt[8];
    VkFormat dsvFmt;
    uint8_t rtvCount, a8Mask, x8Mask, samples;
    uint8_t readOnlyDs;          // bit 0 depth, bit 1 stencil
    uint8_t dualSource, msrtssSamples, staticStride;
    uint32_t fallbackStride[32];

    bool operator==(const EpiVkPipeKey& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
};

struct EpiVkPipeKeyHash {
    size_t operator()(const EpiVkPipeKey& k) const {
        const uint32_t* p = reinterpret_cast<const uint32_t*>(&k);
        uint64_t h = 14695981039346656037ULL;
        for (size_t i = 0; i < sizeof(k) / sizeof(uint32_t); ++i) { h ^= p[i]; h *= 1099511628211ULL; }
        return (size_t)(h ^ (h >> 32));
    }
};
static_assert(sizeof(EpiVkPipeKey) % sizeof(uint32_t) == 0, "hashed by dword");

struct EpiVkPipeEntry {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;   // VK_NULL_HANDLE: creation failed, the draws are dropped
    std::vector<EpiVkShaderBinding> bindings;
    uint32_t viewports = 1;
    uint8_t msrtssSamples = 0;
    bool hasXfb = false;
    bool writesUav = false;
    bool staticStride = false;
};

// ---- Device ----

// Time from vkQueueSubmit to the end of the fence wait
struct EpiVkLatency {
    static constexpr uint32_t c_EdgeUs[] = { 500, 1000, 1500, 2000, 2500, 3000, 4000, 5000, 6000, 8000, 10000, 12000, 14000,
                                             16000, 20000, 25000, 33000, 50000, 70000, 90000, 120000, 200000, 500000 };
    static constexpr uint32_t c_Buckets = (uint32_t)(sizeof(c_EdgeUs) / sizeof(c_EdgeUs[0])) + 1u;
    uint32_t bucket[c_Buckets] = {};
    uint32_t count = 0, over50Ms = 0, maxUs = 0;
};

struct EpiVkStageBind {
    EpiVkShader* sh = nullptr;
    EpiVkResource* cb[EPI_VK_CB_SLOTS] = {};
    UINT cbFirst[EPI_VK_CB_SLOTS] = {};     // in 16-byte constants
    UINT cbCount[EPI_VK_CB_SLOTS] = {};
    EpiVkView* srv[EPI_VK_SRV_SLOTS] = {};
    EpiVkSampler* smp[EPI_VK_SMP_SLOTS] = {};
};

enum EpiVkDirty : uint32_t {
    EpiVkDirtyPipeline = 1u,     // something that the graphics pipeline depends on
    EpiVkDirtyDynamic = 2u,      // viewports, scissors, blend constants, stencil reference
    EpiVkDirtyVertex = 4u,       // vertex and index buffers
    EpiVkDirtyBindings = 8u,     // descriptors of the graphics stages
    EpiVkDirtyCompute = 16u,     // compute pipeline and descriptors
    EpiVkDirtyAll = 31u,
};

struct EpiVkAccess {
    EpiVkResource* res;
    bool write;
};

struct EpiVkTrash {
    VkObjectType type;
    uint64_t handle;
};

static const uint32_t EPI_VK_SLOTS = 3u;

// One frame-in-flight slot: command pool/buffer, fence, descriptor pools, transient ring slice, and deferred trash.
struct EpiVkFrameSlot {
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> descPools;
    uint32_t descPool = 0;
    uint64_t ringBase = 0;
    uint64_t ringSize = 0;
    uint64_t ringPos = 0;
    std::vector<EpiVkTrash> trash;
    std::vector<EpiVkSubAlloc> trashMem;
    uint64_t trashBytes = 0;
    uint64_t serial = 0;
    uint64_t submitUs = 0;
    bool inFlight = false;
};

#include "epiumd_vk_video_backend.h"

struct EpiVkVpPipeEntry {
    VkFormat dstFmt = VK_FORMAT_UNDEFINED;
    bool blend = false;
    VkPipeline pipeline = VK_NULL_HANDLE;
};

struct EpiVkVideoState {
    bool initTried = false;
    bool ready = false;
    bool decodeProbed = false;
    bool decodeEnabled = false;
    EpiVideoBackend backend;
    EpiVideoBackendCaps backendCaps;
    VkShaderModule vs = VK_NULL_HANDLE;
    VkShaderModule ps = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    std::vector<EpiVkShaderBinding> bindings;
    std::vector<EpiVkVpPipeEntry> pipes;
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
    volatile uint64_t* pagingFenceCpu = nullptr;

    // Vulkan device
    EpiVkFuncs vk;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physDev = VK_NULL_HANDLE;
    VkPhysicalDeviceLimits limits = {};
    VkPhysicalDeviceFeatures feats = {};
    VkPhysicalDeviceMemoryProperties memProps = {};
    EpiVkShaderCaps shaderCaps;
    bool hasXfb = false, hasDivisor = false, hasCustomBorder = false, hasMsrtss = false;
    bool hasSparseBinding = false, hasSparseResidencyBuffer = false;
    bool hasSparseResidencyImage2DFeature = false, hasSparseResidencyImage2DProbed = false, hasSparseResidencyImage2D = false;
    bool hasSparseResidencyAliased = false, hasSparseQueue = false;
    bool hasShaderResourceResidency = false, hasShaderResourceMinLod = false, hasSparseResidency = false;
    bool hasSamplerFilterMinmax = false;
    EpiVkAdapterCaps probeCaps;
    EpiVkD3d11Caps d3dCaps;
    uint32_t sparseMemTypeIndex = 0;
    VkFence sparseFence = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    EpiVkFrameSlot slots[EPI_VK_SLOTS];
    uint32_t slotCount = 0;
    uint32_t curSlot = 0;
    VkCommandBuffer cmd = VK_NULL_HANDLE;   // always equals slots[curSlot].cmd
    EpiVkCacheStore pipeStore;              // the VkPipelineCache and its file
    VkSampler defaultSampler = VK_NULL_HANDLE;
    std::unordered_map<uint32_t, VkFormatProperties> formatProps;

    bool cmdRecording = false;
    bool inRendering = false;
    bool deviceLost = false;
    bool ready = false;        // CreateDevice has succeeded; before that, errors only make it fail
    LONG probeWord = 0;        // probe result this device relies on
    // The device was lost while the GPU could still be running an in-flight command buffer. vk then has stubs in place
    // of the functions that destroy or free something (vkLive has the real ones), so everything in use is leaked.
    bool gpuPending = false;
    EpiVkFuncs vkLive;

    uint64_t serial = 1;        // of the command buffer that is recorded now or next
    uint64_t lastSubmitted = 0; // highest serial submitted to the GPU
    uint64_t completed = 0;     // all command buffers up to this one have finished
    uint64_t epoch = 1;         // starts again at every memory barrier
    uint64_t passId = 0;        // counts render passes
    UINT passWidth = 0, passHeight = 0, passLayers = 0;
    uint8_t passMsrtssSamples = 0;
    EpiVkLatency latency;
    ULONGLONG latencyLogged = GetTickCount64();

    EpiVkStore bltStore;       // frames on their way into a redirection surface
    VkImage bltImg = VK_NULL_HANDLE;               // the same, converted to its format
    EpiVkSubAlloc bltImgAlloc;
    VkFormat bltImgFmt = VK_FORMAT_UNDEFINED;
    UINT bltImgW = 0, bltImgH = 0;
    EpiVkUse bltImgUse;

    // In-process VkDeviceMemory sub-allocator (separate pools per memTypeIndex and buffer vs image).
    EpiVkSubAllocator memPool;

    // Transient uploads backing slab (partitioned equally across slots[0..slotCount-1]).
    EpiVkSlab ring;
    uint64_t ringSize = 0;

    // Append/consume counters and filled sizes of stream output targets: one dword every 16 bytes. Slot 0 is unused.
    EpiVkSlab counters;
    EpiVkUse counterUse;
    uint64_t counterLastUse = 0;
    uint32_t countersUsed = 1;
    std::vector<uint32_t> freeCounters;

    // Resources that the draw or dispatch under construction uses
    std::vector<EpiVkAccess> uses;
    bool usesCounters = false, writesCounters = false;

    // Arguments of vkUpdateDescriptorSets, kept to avoid allocations
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkDescriptorBufferInfo> writeBufs;
    std::vector<VkDescriptorImageInfo> writeImgs;
    std::vector<VkBufferView> writeViews;

    // Resources with a KMD allocation
    std::vector<EpiVkResource*> kmdResources;
    bool kmdResidencyDirty = false;          // set by Offer/Reclaim/TrimResidencySet; cleared after KMD resume
    ULONGLONG kmdLastResumeTick = 0;         // last tick when d->hRtDevice residency was verified/active

    std::unordered_map<EpiVkPipeKey, EpiVkPipeEntry, EpiVkPipeKeyHash> pipeCache;
    std::unordered_map<const EpiVkShader*, EpiVkPipeEntry> computeCache;
    uint32_t shaderIds = 0;

    // D3D11 state
    uint32_t dirty = EpiVkDirtyAll;
    EpiVkPipeEntry* pipe = nullptr;          // valid while EpiVkDirtyPipeline is not set
    EpiVkPipeEntry* boundPipe = nullptr;     // bound in the command buffer, with its descriptors
    EpiVkPipeEntry* boundCompute = nullptr;
    EpiVkStageBind stage[EPI_VK_STAGES];     // by EpiVkStage
    EpiVkView* omUav[EPI_VK_UAV_SLOTS] = {};
    EpiVkView* csUav[EPI_VK_UAV_SLOTS] = {};
    EpiVkInputLayout* il = nullptr;
    EpiVkBlendState* blend = nullptr;
    float blendFactor[4] = { 1, 1, 1, 1 };
    UINT sampleMask = 0xFFFFFFFFu;
    EpiVkDepthStencilState* dss = nullptr;
    UINT stencilRef = 0;
    EpiVkRasterizerState* rast = nullptr;
    D3D10_DDI_PRIMITIVE_TOPOLOGY topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;

    EpiVkResource* vb[32] = {};
    UINT vbStride[32] = {};
    UINT vbOffset[32] = {};
    EpiVkResource* ib = nullptr;
    DXGI_FORMAT ibFormat = DXGI_FORMAT_R16_UINT;
    UINT ibOffset = 0;

    EpiVkResource* so[4] = {};

    EpiVkView* rtv[8] = {};
    UINT rtvCount = 0;
    EpiVkView* dsv = nullptr;

    D3D10_DDI_VIEWPORT viewports[16] = {};
    UINT vpCount = 0;
    D3D10_DDI_RECT scissors[16] = {};
    UINT scCount = 0;

    // Queries
    EpiVkQueryClassState qc[EpiVkQcCount];
    std::vector<EpiVkQuerySegment> segments;       // of this command buffer
    VkQueryPool timestampPool = VK_NULL_HANDLE;
    std::vector<EpiVkQuery*> timestamps;           // by slot, of this command buffer
    EpiVkQuery* predicate = nullptr;
    BOOL predicateValue = FALSE;
    bool predicateKnown = true, predicateSkips = false;

    // Counters for diagnostics
    LONG cntDraws = 0, cntDispatches = 0, cntClears = 0, cntCopies = 0, cntPresents = 0, cntSubmits = 0, cntPipelines = 0,
         cntPasses = 0, cntStale = 0, cntVpBlts = 0;

    // Video Processor / Decoder DDI state (epiumd_vk_video.inc)
    EpiVkVideoState video;
};

HRESULT EpiVkCreateDeviceImpl(EpiVkAdapter* a, D3D10DDIARG_CREATEDEVICE* p);
bool EpiVkGpuUsable(LONG* probeWord, EpiVkAdapterCaps* capsOut = nullptr);
