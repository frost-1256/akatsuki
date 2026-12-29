// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD (epiumd12_vk.dll) - Device, resource, descriptor, pipeline & command structures.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <stdint.h>
#include <string.h>

typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#ifndef D3D_UMD_INTERFACE_VERSION
#define D3D_UMD_INTERFACE_VERSION D3D_UMD_INTERFACE_VERSION_WDDM2_2_2
#endif
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d12umddi.h>
#include <d3dkmthk.h>
#pragma warning(pop)

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_WIN32_KHR 1
#include <vulkan/vulkan.h>

#include "../epi_surface.hxx"
#include "epiumd12_vk_util.h"
#include "epiumd12_vk_rs.h"
#include "epiumd12_vk_dxil.h"
#include "epiumd12_vk_cache.h"

#include <atomic>
#include <vector>
#include <unordered_map>

// ---- Logging ----

void EpiVk12Log(const char* fmt, ...);
void EpiVk12LogVerbose(const char* fmt, ...);

// ---- Shared KMD & Turnip ABI constants (matching epiumd_vk & epi_wddm.hxx) ----

static constexpr ULONG EPI_VK12_INFO_MAGIC    = 0x4D555045u; // 'EPUM'
static constexpr ULONG EPI_VK12_ALLOC_MAGIC   = 0x43415045u; // 'EPAC'
static constexpr ULONG EPI_VK12_WARP_MAGIC    = 0x52575045u; // 'EPWR'

static constexpr ULONG EPI_VK12_ALLOC_PRIMARY = 0x01u;
static constexpr ULONG EPI_VK12_ALLOC_SHADOW  = 0x02u;
static constexpr ULONG EPI_VK12_ALLOC_STAGING = 0x04u;
static constexpr ULONG EPI_VK12_ALLOC_SHARED  = 0x08u;
static constexpr ULONG EPI_VK12_ALLOC_CPUVIS  = 0x10u;
static constexpr ULONG EPI_VK12_ALLOC_CACHED  = 0x20u;
static constexpr ULONG EPI_VK12_ALLOC_TRAILER = EPI_ALLOC_TRAILER;

struct EPI_VK12_ADAPTER_INFO {
    ULONG Magic;
    ULONG Version;
    ULONG WddmVersion;
    ULONG VidMemBytes;
};

struct EPI_VK12_ALLOC_DESC {
    ULONG Magic;
    ULONG Flags;
    ULONG Width, Height;
    ULONG Pitch;
    D3DDDIFORMAT Format;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    D3DDDI_RATIONAL RefreshRate;
    ULONG SizeBytes;
};
static_assert(sizeof(EPI_VK12_ALLOC_DESC) == 40, "EPI_VK12_ALLOC_DESC size");

// Matches EPI_VK_WARP_BLOB / EPI_VK_WARP_RES_DESC in epiumd_vk_fmt.h so DWM (epiumd_vk / WARP)
// opens D3D12 shared swapchain surfaces with exact DXGI_FORMAT, dimensions, and pitch.
struct EPI_VK12_WARP_BLOB {
    UINT Dim;
    UINT Width, Height, Depth;
    UINT Format;
    UINT Pitch;
    UINT Bytes;
    UINT ArraySize, MipLevels, Usage, BindFlags, Samples;
    UINT Rest[12];
};
static_assert(sizeof(EPI_VK12_WARP_BLOB) == 96, "EPI_VK12_WARP_BLOB size");

struct EPI_VK12_WARP_RES_DESC {
    ULONG Magic;
    ULONG Bytes;
    EPI_VK12_WARP_BLOB Blob;
};

// Zero-copy Turnip GpuMmu VA import extension (tu_knl.h).
#define VK_STRUCTURE_TYPE_IMPORT_EPINEPHRINE_GPUVA_INFO_EPI ((VkStructureType)1000999001)
struct VkImportEpinephrineGpuVaInfoEPI {
    VkStructureType sType;
    const void* pNext;
    uint64_t gpu_va;
    uint64_t size_bytes;
    void* cpu_ptr;
};

// ---- Vulkan 1.3 direct function table (loaded from vulkan_freedreno.dll; zero vulkan-1.dll) ----

#define EPI_VK12_INSTANCE_FUNCS(X) \
    X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties2) X(GetPhysicalDeviceFeatures2) \
    X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceFormatProperties) \
    X(GetPhysicalDeviceImageFormatProperties) X(EnumerateDeviceExtensionProperties) X(CreateDevice) X(GetDeviceProcAddr)

#define EPI_VK12_DEVICE_FUNCS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) X(QueueSubmit) X(QueueWaitIdle) \
    X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) \
    X(AllocateCommandBuffers) X(FreeCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(ResetCommandBuffer) \
    X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) \
    X(CreateSemaphore) X(DestroySemaphore) X(WaitSemaphores) X(SignalSemaphore) X(GetSemaphoreCounterValue) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) X(GetBufferDeviceAddress) \
    X(CreateBufferView) X(DestroyBufferView) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(CreateImageView) X(DestroyImageView) X(CreateSampler) X(DestroySampler) \
    X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
    X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) X(ResetDescriptorPool) \
    X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CreateGraphicsPipelines) X(CreateComputePipelines) X(DestroyPipeline) \
    X(CreateQueryPool) X(DestroyQueryPool) X(ResetQueryPool) \
    X(CmdPipelineBarrier2) X(CmdClearColorImage) X(CmdClearDepthStencilImage) X(CmdClearAttachments) \
    X(CmdBeginRendering) X(CmdEndRendering) \
    X(CmdCopyBuffer) X(CmdFillBuffer) X(CmdUpdateBuffer) X(CmdCopyImage) X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer) \
    X(CmdBlitImage) X(CmdResolveImage) \
    X(CmdSetViewport) X(CmdSetScissor) X(CmdSetBlendConstants) X(CmdSetStencilReference) \
    X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) \
    X(CmdBindVertexBuffers2) X(CmdBindIndexBuffer) \
    X(CmdSetPrimitiveTopology) X(CmdSetPrimitiveRestartEnable) \
    X(CmdDraw) X(CmdDrawIndexed) X(CmdDispatch) \
    X(CmdDrawIndirect) X(CmdDrawIndexedIndirect) X(CmdDispatchIndirect) \
    X(CmdResetQueryPool) X(CmdBeginQuery) X(CmdEndQuery) X(CmdWriteTimestamp2) X(CmdCopyQueryPoolResults)

struct EpiVk12Funcs {
    HMODULE hMod = nullptr;
    PFN_vkGetInstanceProcAddr pfnGipa = nullptr;
    PFN_vkCreateInstance CreateInstance = nullptr;
#define X(name) PFN_vk##name name = nullptr;
    EPI_VK12_INSTANCE_FUNCS(X)
    EPI_VK12_DEVICE_FUNCS(X)
#undef X
    // Optional Vulkan 1.2 draw-indirect-count & sparse entry points
    PFN_vkCmdDrawIndirectCount CmdDrawIndirectCount = nullptr;
    PFN_vkCmdDrawIndexedIndirectCount CmdDrawIndexedIndirectCount = nullptr;
    PFN_vkGetImageSparseMemoryRequirements GetImageSparseMemoryRequirements = nullptr;
    PFN_vkQueueBindSparse QueueBindSparse = nullptr;
};

// ---- Adapter ----

struct EpiVk12Adapter {
    ULONG magic = 0x32315645u; // 'EV12'
    D3D12DDI_HRTADAPTER hRtAdapter = {};
    const D3DDDI_ADAPTERCALLBACKS* cb = nullptr;
    EPI_VK12_ADAPTER_INFO info = {};
    HRESULT infoHr = E_FAIL;
    D3D12DDI_HRTTABLE hCmdList3DTable = {};
    LONG probeOk = 0;
    EpiVk12VkProbeCaps vkCaps = {};
    EpiVk12D3d12Caps caps = {};
};

// ---- GPU-VA -> VkBuffer lookup entry ----

struct EpiVk12VaRange {
    uint64_t baseVa = 0;
    uint64_t sizeBytes = 0;
    VkBuffer buf = VK_NULL_HANDLE;
};

// ---- Heaps & Resources ----

struct EpiVk12Heap {
    ULONG magic = 0x48323145u; // 'E12H'
    D3D12DDIARG_CREATEHEAP_0001 desc = {};
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint64_t memSize = 0;
    VkBuffer linearBuf = VK_NULL_HANDLE;     // backing buffer for UPLOAD/READBACK or buffer heaps
    uint64_t gpuVa = 0;
    uint8_t* cpuMap = nullptr;
    uint32_t mapCount = 0;
    bool isHostVisible = false;
    bool isKmdBacked = false;
    D3DKMT_HANDLE hAlloc = 0;
    D3DGPU_VIRTUAL_ADDRESS kmdGpuVa = 0;
    uint8_t* kmdMap = nullptr;
};

struct EpiVk12Resource {
    ULONG magic = 0x52323145u; // 'E12R'
    D3D12DDI_HRTRESOURCE hRt = {};
    EpiVk12Heap* heap = nullptr;
    D3D12DDIARG_CREATERESOURCE_0003 desc = {};
    EpiVk12FormatInfo fmtInfo = {};
    uint64_t totalBytes = 0;
    uint32_t alignment = EPI_VK12_RESOURCE_ALIGN;
    bool isBuffer = false;
    bool isReserved = false;
    bool ownsVkMem = false;

    // Reserved / Tiled resource layout & per-tile shadow mapping (for CopyTileMappings)
    EpiVk12TiledResourceLayout tiledLayout = {};
    std::vector<EpiVk12TileBinding> tileMappings;

    // Vulkan backing
    VkBuffer buf = VK_NULL_HANDLE;
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint64_t gpuVa = 0;
    uint8_t* cpuMap = nullptr;
    bool imgInitialized = false;

    // KMD allocation (presentable / primary / shared swapchain surfaces)
    D3DKMT_HANDLE hAlloc = 0;
    D3DKMT_HANDLE hKMResource = 0;
    D3DGPU_VIRTUAL_ADDRESS kmdGpuVa = 0;
    ULONG kmdBytes = 0;      // pixel bytes (page-aligned)
    ULONG kmdAllocBytes = 0; // total KMD allocation bytes (includes trailer page if present)
    ULONG kmdPitch = 0;
    uint8_t* kmdMap = nullptr;
    EPI_SURFACE_TRAILER* trailer = nullptr;
    VkBuffer kmdBuf = VK_NULL_HANDLE;
    VkDeviceMemory kmdMem = VK_NULL_HANDLE;
    bool kmdOpened = false;
    bool kmdCached = false;
    bool isPrimary = false;
    bool isShared = false;
    bool imgDirtyToKmd = false;
};

// ---- Descriptors & Descriptor Heaps ----

enum class EpiVk12DescKind : uint8_t {
    Empty = 0,
    Rtv   = 1,
    Dsv   = 2,
    Srv   = 3,
    Uav   = 4,
    Cbv   = 5,
    Sampler = 6,
};

// Bit flags inside EpiVk12Descriptor::descFlags
static constexpr uint8_t EPI_VK12_DESC_FLAG_OWNS_VK   = 0x01u;
static constexpr uint8_t EPI_VK12_DESC_FLAG_TYPED_BUF = 0x02u;

struct alignas(64) EpiVk12Descriptor {
    EpiVk12DescKind kind = EpiVk12DescKind::Empty; // 0
    uint8_t dim = 0;                               // 1
    uint8_t flags = 0;                             // 2
    uint8_t descFlags = 0;                         // 3
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;      // 4..7
    EpiVk12Resource* res = nullptr;                // 8..15
    VkImageView imgView = VK_NULL_HANDLE;          // 16..23
    union {
        VkSampler sampler;
        VkBufferView bufView;
    };                                             // 24..31
    uint64_t gpuVa = 0;                            // 32..39
    uint64_t byteSize = 0;                         // 40..47
    uint32_t sizeOrMip = 0;                        // 48..51
    uint32_t firstLayer = 0;                       // 52..55
    uint32_t layerCount = 1;                       // 56..59
    uint32_t mipCount = 1;                         // 60..63

    EpiVk12Descriptor() : sampler(VK_NULL_HANDLE) {}
};
static_assert(sizeof(EpiVk12Descriptor) == EPI_VK12_DESCRIPTOR_STRIDE, "descriptor stride must be 64 bytes");

struct EpiVk12DescriptorHeap {
    ULONG magic = 0x44323145u; // 'E12D'
    D3D12DDI_DESCRIPTOR_HEAP_TYPE type = D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    D3D12DDI_DESCRIPTOR_HEAP_FLAGS flags = D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE;
    uint32_t numDescriptors = 0;
    uint32_t heapId = 0;
    EpiVk12Descriptor* slots = nullptr;
};

// ---- Pipeline State Sub-Objects, Root Signature, Shaders & PSOs ----

struct EpiVk12RootSignature {
    ULONG magic = 0x52533231u; // '12SR'
    EpiVk12RsDesc desc;
    EpiVk12RsPlan plan;
    std::vector<VkSampler> staticSamplers;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
};

struct EpiVk12ElementLayout {
    ULONG magic = 0x454C3231u; // '12LE'
    std::vector<D3D12DDIARG_INPUT_ELEMENT_DESC> elements;
};

struct EpiVk12BlendState {
    ULONG magic = 0x42533231u; // '12SB'
    D3D12DDI_BLEND_DESC_0010 desc = {};
};

struct EpiVk12DepthStencilState {
    ULONG magic = 0x44533231u; // '12SD'
    D3D12DDI_DEPTH_STENCIL_DESC_0010 desc = {};
};

struct EpiVk12RasterizerState {
    ULONG magic = 0x525A3231u; // '12ZR'
    D3D12DDI_RASTERIZER_DESC_0010 desc = {};
};

struct EpiVk12Shader {
    ULONG magic = 0x53483231u; // '12HS'
    EpiVk12ShaderStage stage = EpiVk12ShaderStage::Unknown;
    D3D12DDI_HROOTSIGNATURE hRootSig = {};
    std::vector<uint8_t> bytecode;
    EpiVk12RawIoSigs ioSigs;
};

struct EpiVk12PipelineState {
    ULONG magic = 0x50533231u; // '12SP'
    bool isCompute = false;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE; // non-owning copy from RootSignature (or owned if fallback)
    bool ownsLayout = false;
    EpiVk12RootSignature* rootSig = nullptr;
    D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE ibStripCut = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE topoType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    uint32_t numRenderTargets = 0;
    uint32_t numVertexBindings = 0;
};

// ---- Fences ----

struct EpiVk12Fence {
    ULONG magic = 0x46323145u; // 'E12F'
    UINT fenceCount = 0;
    D3DGPU_VIRTUAL_ADDRESS valueGpuVa = 0;
    D3DGPU_VIRTUAL_ADDRESS monitoredGpuVa = 0;
    D3D12DDI_FENCE_FLAGS flags = D3D12DDI_FENCE_FLAG_NONE;
    std::atomic<uint64_t> lastValue{ 0 };
};

// ---- Command Allocator / List / Queue ----

struct EpiVk12RootArgState {
    static constexpr uint32_t MAX_PARAMS = 64u;
    static constexpr uint32_t MAX_PUSH_WORDS = 64u;

    EpiVk12RootSignature* rootSig = nullptr;
    uint32_t pushWords[MAX_PUSH_WORDS] = {};
    uint64_t tableGpuHandles[MAX_PARAMS] = {};
    uint64_t rootDescGpuVas[MAX_PARAMS] = {};
    bool pushDirty = true;
    bool descDirty = true;

    void Reset()
    {
        rootSig = nullptr;
        memset(pushWords, 0, sizeof(pushWords));
        memset(tableGpuHandles, 0, sizeof(tableGpuHandles));
        memset(rootDescGpuVas, 0, sizeof(rootDescGpuVas));
        pushDirty = true;
        descDirty = true;
    }
};

struct EpiVk12CommandAllocator {
    ULONG magic = 0x41323145u; // 'E12A'
    struct EpiVk12Device* dev = nullptr;
    D3D12DDI_COMMAND_LIST_TYPE type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
    D3D12DDI_COMMAND_QUEUE_FLAGS queueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> buffers;
    uint32_t nextBuf = 0;

    // Transient descriptor pools reset in lockstep with ResetCommandAllocator
    std::vector<VkDescriptorPool> descPools;
    uint32_t activeDescPool = 0;
};

struct EpiVk12CommandList {
    ULONG magic = 0x4C323145u; // 'E12L'
    struct EpiVk12Device* dev = nullptr;
    D3D12DDI_HRTCOMMANDLIST hRt = {};
    EpiVk12CommandAllocator* alloc = nullptr;
    D3D12DDI_COMMAND_LIST_TYPE type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
    D3D12DDI_COMMAND_QUEUE_FLAGS queueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    bool recording = false;
    bool closed = false;
    bool renderingActive = false;

    // Recorded OM / IA / RS / descriptor / pipeline state
    D3D12DDI_CPU_DESCRIPTOR_HANDLE rtvs[8] = {};
    uint32_t numRtvs = 0;
    D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv = {};
    bool hasDsv = false;
    D3D12DDI_VIEWPORT viewports[16] = {};
    uint32_t numViewports = 0;
    D3D12DDI_RECT scissors[16] = {};
    uint32_t numScissors = 0;
    float blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    uint32_t stencilRef = 0;
    D3D12DDI_PRIMITIVE_TOPOLOGY topology = D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;

    D3D12DDI_VERTEX_BUFFER_VIEW vbs[32] = {};
    uint32_t maxVbSlot = 0;
    bool vbsDirty = false;
    D3D12DDI_INDEX_BUFFER_VIEW ib = {};
    bool hasIb = false;
    bool ibDirty = false;

    EpiVk12DescriptorHeap* boundHeaps[2] = {};
    uint32_t numBoundHeaps = 0;

    EpiVk12PipelineState* curPso = nullptr;
    EpiVk12PipelineState* boundGfxPso = nullptr;
    EpiVk12PipelineState* boundCmpPso = nullptr;
    EpiVk12RootArgState gfxRoot;
    EpiVk12RootArgState cmpRoot;

    // Active occlusion query state (deferred across lazy vkCmdBeginRendering)
    struct EpiVk12QueryHeap* activeOccHeap = nullptr;
    uint32_t activeOccIndex = 0;
    bool activeOccBinary = false;
    bool activeOccStartedInVk = false;
    bool activeOccCompletedAny = false;

    std::vector<EpiVk12Resource*> kmdDirtyOnSubmit;
};

struct EpiVk12CommandQueue {
    ULONG magic = 0x51323145u; // 'E12Q'
    struct EpiVk12Device* dev = nullptr;
    D3D12DDI_HRTCOMMANDQUEUE hRt = {};
    D3D12DDI_COMMAND_QUEUE_FLAGS queueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    HANDLE hContext = nullptr;             // WDDM 2.0 virtual context
    D3DKMT_HANDLE hMonitoredFence = 0;     // WDDM 2.0 monitored fence
    volatile UINT64* kmdFenceCpuVa = nullptr;
    uint64_t kmdFenceValue = 0;
    VkSemaphore timelineSem = VK_NULL_HANDLE;
    uint64_t timelineValue = 0;
    SRWLOCK submitLock = SRWLOCK_INIT;
};

// ---- Query Heaps & Command Signatures ----

struct EpiVk12QueryHeap {
    ULONG magic = 0x51483231u; // '12HQ'
    D3D12DDI_QUERY_HEAP_TYPE type = D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP;
    VkQueryType vkType = VK_QUERY_TYPE_TIMESTAMP;
    uint32_t count = 0;
    VkQueryPool pool = VK_NULL_HANDLE;
};

struct EpiVk12CommandSignature {
    ULONG magic = 0x43533231u; // '12SC'
    uint32_t byteStride = 0;
    EpiVk12CmdSigLayout layout;
    EpiVk12RootSignature* rootSig = nullptr;
    std::vector<D3D12DDI_INDIRECT_ARGUMENT_DESC> args;
};

// ---- Remaining Stub Objects (PipelineLibrary) ----

struct EpiVk12StubObject {
    ULONG magic = 0x53323145u; // 'E12S'
    UINT tag = 0;
};

// ---- Device ----

struct EpiVk12Device {
    ULONG magic = 0x56323145u; // 'E12V'
    EpiVk12Adapter* adapter = nullptr;
    D3D12DDI_HRTDEVICE hRtDevice = {};
    const D3DDDI_DEVICECALLBACKS* kt = nullptr;
    const D3D12DDI_CORELAYER_DEVICECALLBACKS_0022* um22 = nullptr;

    // WDDM 2.0 paging queue
    D3DKMT_HANDLE hPagingQueue = 0;
    D3DKMT_HANDLE hPagingFence = 0;
    volatile uint64_t* pagingFenceCpu = nullptr;

    // Vulkan 1.3 state
    EpiVk12Funcs vk;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physDev = VK_NULL_HANDLE;
    VkPhysicalDeviceLimits limits = {};
    VkPhysicalDeviceFeatures feats = {};
    VkPhysicalDeviceMemoryProperties memProps = {};
    uint32_t queueFamily = 0;
    uint32_t sparseQueueFamily = 0;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkQueue sparseQueue = VK_NULL_HANDLE;
    bool hasBda = false;
    bool hasTimeline = false;
    bool hasSync2 = false;
    bool hasDynRender = false;
    bool hasHostQueryReset = false;
    bool hasDrawIndirectCount = false;
    bool hasMultiDrawIndirect = false;
    bool hasDrawIndirectFirstInstance = false;
    bool hasOcclusionQueryPrecise = false;
    bool hasPipelineStatisticsQuery = false;
    bool hasDescriptorPartiallyBound = false;
    bool hasNullDescriptor = false;
    bool hasSamplerFilterMinmax = false;
    bool hasSparseBinding = false;
    bool hasSparseResidencyBuffer = false;
    bool hasSparseResidencyImage2D = false;
    bool hasSparseResidencyAliased = false;
    bool hasTiledResourcesTier2 = false;
    bool hasResourceBindingTier2 = false;
    bool hasScalarBlockLayout = false;
    bool hasDemoteToHelper = false;
    bool hasStorageImageReadWithoutFormat = false;
    bool deviceLost = false;
    bool ready = false;
    EpiVk12VkProbeCaps vkCaps = {};
    EpiVk12D3d12Caps d3dCaps = {};

    // Persistent on-disk VkPipelineCache (AppContainer/LPAC-safe)
    EpiVk12CacheStore pipeCache;

    // Fallback dummy resources for null descriptors when partially-bound is unavailable
    VkBuffer dummyBuf = VK_NULL_HANDLE;
    VkDeviceMemory dummyBufMem = VK_NULL_HANDLE;
    VkBufferView dummyBufView = VK_NULL_HANDLE;
    VkSampler dummySampler = VK_NULL_HANDLE;

    // Descriptor heap ID allocator + GPU-VA -> Buffer registry + format cache
    SRWLOCK devLock = SRWLOCK_INIT;
    uint32_t nextHeapId = 1;
    std::unordered_map<uint32_t, EpiVk12DescriptorHeap*> descHeaps;
    std::unordered_map<uint32_t, VkFormatProperties> formatProps;
    std::vector<EpiVk12Resource*> kmdResources;
    std::vector<EpiVk12VaRange> vaRanges;

    // Synthetic GPU VA counter when BDA is unavailable for a resource
    uint64_t nextSyntheticVa = 0x100000000ULL;

    // Telemetry counters
    volatile LONG cntExecutes = 0;
    volatile LONG cntClears = 0;
    volatile LONG cntCopies = 0;
    volatile LONG cntBarriers = 0;
    volatile LONG cntPresents = 0;
    volatile LONG cntDraws = 0;
    volatile LONG cntDispatches = 0;
    volatile LONG cntIndirect = 0;
    volatile LONG cntQueries = 0;
    volatile LONG cntPsos = 0;
    volatile LONG cntRootSigs = 0;
    volatile LONG cntTileUpdates = 0;
    volatile LONG cntTileCopies = 0;
};

// ---- Entry points shared between epiumd12_vk_entry.cpp and epiumd12_vk_dev.cpp ----

bool EpiVk12ProbeGpu(EpiVk12VkProbeCaps* outCaps);
HRESULT EpiVk12CreateDeviceImpl(EpiVk12Adapter* a, const D3D12DDIARG_CREATEDEVICE_0003* p);
void EpiVk12DestroyDeviceImpl(D3D12DDI_HDEVICE hDev);
HRESULT EpiVk12FillDDITableImpl(EpiVk12Adapter* a, D3D12DDI_TABLE_TYPE tableType, void* pTable, SIZE_T tableSize, UINT ddiVersion, D3D12DDI_HRTTABLE hRTTable);
