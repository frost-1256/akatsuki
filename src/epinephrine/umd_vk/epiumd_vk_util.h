// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - arithmetic and bookkeeping that needs neither D3D nor Vulkan.
// tools/smmu_test/umd_vk_test.cxx runs all of it on the host.
#pragma once

#include <stdint.h>
#include <windows.h>

// ---- Shader stages and descriptor bindings ----

enum class EpiVkStage : uint8_t { Vs = 0, Ps = 1, Gs = 2, Hs = 3, Ds = 4, Cs = 5 };
static const uint32_t EPI_VK_STAGES = 6u;

enum class EpiVkBindingKind : uint8_t {
    Cbv = 0,
    SrvImage = 1,
    SrvTexelBuffer = 2,
    SrvStorageBuffer = 3,
    Sampler = 4,
    UavImage = 5,
    UavTexelBuffer = 6,
    UavStorageBuffer = 7,
    UavCounter = 8,
};

static const uint32_t EPI_VK_CB_SLOTS = 16u;
static const uint32_t EPI_VK_SRV_SLOTS = 128u;
static const uint32_t EPI_VK_SMP_SLOTS = 16u;
static const uint32_t EPI_VK_UAV_SLOTS = 64u;
static const uint32_t EPI_VK_BINDINGS = 1024u;

// Everything lives in descriptor set 0. One block of 64 per stage: CBV +0..15, SRV 0..31 +16..47, sampler +48..63.
//   VS and CS 0..63, PS 64..127, UAV 128..191, UAV counter 192..255, GS 256..319, HS 320..383, DS 384..447
// SRV 32..127 follow from 448, 96 per stage. UAVs are shared by the graphics stages, as in D3D11. CS never shares a
// pipeline with VS.
static inline uint32_t EpiVkBindingIndex(EpiVkStage stage, EpiVkBindingKind kind, uint32_t slot)
{
    static const uint16_t c_Base[EPI_VK_STAGES] = { 0u, 64u, 256u, 320u, 384u, 0u };
    const uint32_t base = c_Base[(uint32_t)stage];
    switch (kind) {
    case EpiVkBindingKind::Cbv:              return base + (slot & 15u);
    case EpiVkBindingKind::Sampler:          return base + 48u + (slot & 15u);
    case EpiVkBindingKind::UavImage:
    case EpiVkBindingKind::UavTexelBuffer:
    case EpiVkBindingKind::UavStorageBuffer: return 128u + (slot & 63u);
    case EpiVkBindingKind::UavCounter:       return 192u + (slot & 63u);
    default:                                 break;
    }
    slot &= 127u;
    if (slot < 32u) return base + 16u + slot;
    return 448u + (stage == EpiVkStage::Cs ? 0u : (uint32_t)stage) * 96u + (slot - 32u);
}

// ---- Linear layouts ----

// First byte of a row of texel blocks in application memory. The runtime passes the distance between two depth slices;
// it is only 0 for data that has a single slice.
static inline uint64_t EpiVkSourceOffset(uint32_t slice, uint32_t row, uint32_t rowPitch, uint32_t slicePitch, uint32_t rowsPerSlice)
{
    const uint64_t slicePitchBytes = slicePitch ? slicePitch : (uint64_t)rowPitch * rowsPerSlice;
    return (uint64_t)slice * slicePitchBytes + (uint64_t)row * rowPitch;
}

// Row pitch for copies between our own linear memory and an image. A6xx can only copy a linear surface in one go when
// its pitch is 64-byte aligned; otherwise Turnip needs several passes or even one blit per row.
static inline uint32_t EpiVkLinearPitch(uint32_t rowBytes, uint32_t blockBytes)
{
    return (blockBytes != 0u && 64u % blockBytes == 0u) ? ((rowBytes + 63u) & ~63u) : rowBytes;
}

// Vulkan wants buffer offsets of image copies to be a multiple of the texel block, which 256 is not for 12-byte texels.
static inline uint32_t EpiVkLinearAlign(uint32_t blockBytes)
{
    return (blockBytes != 0u && 256u % blockBytes == 0u) ? 256u : 768u;
}

static inline uint64_t EpiVkAlignUp(uint64_t v, uint64_t a) { return (v + a - 1u) / a * a; }

static inline uint32_t EpiVkMipDim(uint32_t v, uint32_t mip) { v >>= mip; return v ? v : 1u; }

struct EpiVkLinearDesc {
    uint32_t width, height, depth, mips, layers;
    uint32_t blockW, blockH, blockBytes;
};

struct EpiVkLinearSub {
    uint64_t offset;
    uint64_t bytes;
    uint32_t rowPitch, slicePitch, rows, slices;
};

static inline EpiVkLinearSub EpiVkLinearMip(const EpiVkLinearDesc& d, uint32_t mip)
{
    EpiVkLinearSub s = {};
    const uint32_t rowBytes = (EpiVkMipDim(d.width, mip) + d.blockW - 1u) / d.blockW * d.blockBytes;
    s.rowPitch = EpiVkLinearPitch(rowBytes, d.blockBytes);
    s.rows = (EpiVkMipDim(d.height, mip) + d.blockH - 1u) / d.blockH;
    s.slices = EpiVkMipDim(d.depth, mip);
    s.slicePitch = s.rowPitch * s.rows;
    s.bytes = (uint64_t)s.slicePitch * s.slices;
    return s;
}

// Position of a D3D subresource in a buffer that holds all of them, mip after mip, layer after layer.
static inline EpiVkLinearSub EpiVkLinearSubresource(const EpiVkLinearDesc& d, uint32_t sub)
{
    const uint64_t align = EpiVkLinearAlign(d.blockBytes);
    const uint32_t mip = sub % d.mips, layer = sub / d.mips;
    uint64_t layerBytes = 0, mipOffset = 0;
    for (uint32_t m = 0; m < d.mips; ++m) {
        if (m == mip) mipOffset = layerBytes;
        layerBytes += EpiVkAlignUp(EpiVkLinearMip(d, m).bytes, align);
    }
    EpiVkLinearSub s = EpiVkLinearMip(d, mip);
    s.offset = layerBytes * layer + mipOffset;
    return s;
}

static inline uint64_t EpiVkLinearTotal(const EpiVkLinearDesc& d)
{
    const EpiVkLinearSub last = EpiVkLinearSubresource(d, d.mips * d.layers - 1u);
    return EpiVkAlignUp(last.offset + last.bytes, EpiVkLinearAlign(d.blockBytes));
}

// ---- Buffer views ----

struct EpiVkByteRange { uint64_t offset, bytes; };   // bytes == 0: nothing of the view is inside the buffer

// Elements are the structure stride for structured views, 4 bytes for raw ones and the texel size for typed ones.
static inline uint32_t EpiVkViewElementBytes(bool raw, bool structured, uint32_t structureBytes, uint32_t texelBytes)
{
    if (raw) return 4u;
    if (structured && structureBytes) return structureBytes;
    return texelBytes ? texelBytes : 4u;
}

static inline EpiVkByteRange EpiVkViewRange(uint32_t firstElement, uint32_t elements, uint32_t elementBytes, uint64_t bufferBytes)
{
    EpiVkByteRange r = { (uint64_t)firstElement * elementBytes, 0 };
    if (r.offset >= bufferBytes) return r;
    const uint64_t want = (uint64_t)elements * elementBytes, have = bufferBytes - r.offset;
    r.bytes = want < have ? want : have;
    return r;
}

// ---- Renaming of linear memory ----

// A resource owns `count` copies of its contents and the CPU writes to the current one. The slices first..cur (cyclic)
// were handed out to the command buffer `serial`. Submits are synchronous, so all others are free.
struct EpiVkSlices {
    uint32_t count = 0;
    uint32_t cur = 0;
    uint32_t first = 0;
    uint64_t serial = 0;
    uint64_t lastUse = 0;     // command buffer that last used the current slice
};

static const uint32_t EPI_VK_NO_SLICE = 0xFFFFFFFFu;

// Finds a slice whose last GPU serial has completed (<= completed), starting from `cur`.
// Returns EPI_VK_NO_SLICE when every slice is still referenced by in-flight or recording work.
static inline uint32_t EpiVkFindFreeSlice(const uint64_t* uses, uint32_t count, uint32_t cur, uint64_t completed)
{
    if (!uses || count == 0u) return EPI_VK_NO_SLICE;
    cur %= count;
    if (uses[cur] <= completed) return cur;
    for (uint32_t step = 1u; step < count; ++step) {
        const uint32_t idx = (cur + step) % count;
        if (uses[idx] <= completed) return idx;
    }
    return EPI_VK_NO_SLICE;
}

// Smallest in-flight serial (> completed) across all slices, or 0 if none are busy.
static inline uint64_t EpiVkOldestBusySlice(const uint64_t* uses, uint32_t count, uint64_t completed)
{
    uint64_t oldest = 0;
    if (!uses) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (uses[i] > completed && (oldest == 0 || uses[i] < oldest)) oldest = uses[i];
    }
    return oldest;
}

// Slice for new contents, or EPI_VK_NO_SLICE when this command buffer uses all of them.
static inline uint32_t EpiVkNextSlice(EpiVkSlices& s, uint64_t serial)
{
    if (s.lastUse != serial) return s.cur;
    if (s.serial != serial) { s.serial = serial; s.first = s.cur; }
    const uint32_t next = (s.cur + 1u) % s.count;
    return next == s.first ? EPI_VK_NO_SLICE : next;
}

// More memory after EPI_VK_NO_SLICE: returns the first new slice.
static inline uint32_t EpiVkAddSlices(EpiVkSlices& s, uint32_t added)
{
    const uint32_t next = s.count;
    s.count += added;
    s.first = 0;
    return next;
}

static inline void EpiVkSelectSlice(EpiVkSlices& s, uint32_t index)
{
    if (index == s.cur) return;
    s.cur = index;
    s.lastUse = 0;
}

// Number of slices to add, or 0 when the resource has enough memory and a submit is the better way to free some.
static inline uint32_t EpiVkSliceGrowth(uint32_t count, uint64_t sliceBytes)
{
    const uint64_t maxBytes = 16u << 20, maxStep = 4u << 20;
    if (count * sliceBytes >= maxBytes) return 0;
    const uint64_t step = maxStep / sliceBytes, want = (uint64_t)count * 3u;
    const uint64_t n = want < step ? want : step;
    return n ? (uint32_t)n : 1u;
}

// ---- CPU copies of surfaces that another process reads ----

// Sequence lock: the counter is odd while somebody writes. Each writer advances to a distinct odd token so an earlier
// overlapping writer cannot mark the lock even while a newer writer is still active, while a writer that died in the
// middle is still repaired by the next one.
static inline LONG EpiVkWriteBegin(volatile LONG* writer)
{
    for (;;) {
        const LONG cur = InterlockedCompareExchange(writer, 0, 0);
        const LONG next = (cur & 1) ? (LONG)((uint32_t)cur + 2u) : (LONG)((uint32_t)cur + 1u);
        if (InterlockedCompareExchange(writer, next, cur) == cur) return next;
    }
}
static inline void EpiVkWriteEnd(volatile LONG* writer, LONG token)
{
    MemoryBarrier();
    // Normal path: we are the latest writer; flip odd token -> even token+1.
    // Reverse-order overlap: if a newer writer already finished and left the counter even, bump it by +2 so any
    // reader that started during our tail copy fails EpiVkReadEnd and retries.
    for (;;) {
        const LONG cur = InterlockedCompareExchange(writer, (LONG)((uint32_t)token + 1u), token);
        if (cur == token || (cur & 1) != 0) return;
        if (InterlockedCompareExchange(writer, (LONG)((uint32_t)cur + 2u), cur) == cur) return;
    }
}

static inline bool EpiVkReadBegin(volatile LONG* writer, LONG* token)
{
    *token = InterlockedCompareExchange(writer, 0, 0);
    return (*token & 1) == 0;
}
static inline bool EpiVkReadEnd(volatile LONG* writer, LONG token)
{
    MemoryBarrier();
    return InterlockedCompareExchange(writer, 0, 0) == token;
}

// ---- Presents into a redirection surface ----

struct EpiVkBltPlacement { uint32_t x, y, width, height; };

// DXGI names the redirection surface of the window as the destination but not where its client area lies. The frame has
// equal borders left, right and below; whatever remains is above the client area.
static inline EpiVkBltPlacement EpiVkPlaceClientArea(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH)
{
    EpiVkBltPlacement p = {};
    p.width = srcW < dstW ? srcW : dstW;
    p.height = srcH < dstH ? srcH : dstH;
    p.x = (dstW - p.width) / 2u;
    p.y = (dstH > p.height + p.x) ? (dstH - p.height - p.x) : 0u;
    return p;
}

// ---- Multisampling ----

static inline uint32_t EpiVkSampleMask(uint32_t mask, uint32_t samples)
{
    return samples >= 32u ? mask : (mask & ((1u << samples) - 1u));
}

// ---- GPU memory hazards ----

// All dependencies inside a command buffer use one full memory barrier, which starts a new epoch. A resource only has
// to remember in which epoch it was last read and written.
struct EpiVkUse {
    uint64_t read = 0;
    uint64_t write = 0;
};

static inline bool EpiVkNeedsBarrier(const EpiVkUse& u, uint64_t epoch, bool write)
{
    return u.write == epoch || (write && u.read == epoch);
}

static inline void EpiVkMarkUse(EpiVkUse& u, uint64_t epoch, bool write)
{
    if (write) u.write = epoch;
    else u.read = epoch;
}

// A nonzero dynamic stride must cover the last attribute in its binding.
static inline bool EpiVkDynamicStrideFits(uint32_t stride, uint32_t offset, uint32_t bytes)
{
    return !stride || (offset <= stride && bytes <= stride - offset);
}

// ---- Flush synchronization planning ----

enum class EpiVkFlushAction : uint8_t {
    AsyncOnly = 0,          // SubmitAsync only, zero GPU wait
    WaitSharedSerial = 1,   // SubmitAsync + EnsureSerialDone(waitSerial)
    PublishAndWait = 2,     // PublishAndSubmit (dirty KMD surfaces must be written back and waited)
};

struct EpiVkFlushSurface {
    bool shared = false;
    bool imgDirtyToKmd = false;
    bool hasKmdBuf = false;
    uint64_t lastUse = 0;
    uint64_t stampSerial = 0;
};

struct EpiVkFlushPlan {
    EpiVkFlushAction action = EpiVkFlushAction::AsyncOnly;
    uint64_t waitSerial = 0;
};

static inline void EpiVkPlanFlushStep(EpiVkFlushPlan& plan, const EpiVkFlushSurface& s, uint64_t completed)
{
    if (plan.action == EpiVkFlushAction::PublishAndWait) return;
    if (s.imgDirtyToKmd && (s.shared || !s.hasKmdBuf)) {
        plan.action = EpiVkFlushAction::PublishAndWait;
        plan.waitSerial = 0;
        return;
    }
    if (s.shared) {
        const uint64_t useSer = s.lastUse > s.stampSerial ? s.lastUse : s.stampSerial;
        if (useSer > completed && useSer > plan.waitSerial) {
            plan.action = EpiVkFlushAction::WaitSharedSerial;
            plan.waitSerial = useSer;
        }
    }
}

static inline EpiVkFlushPlan EpiVkPlanFlush(const EpiVkFlushSurface* surfaces, size_t count, uint64_t completed)
{
    EpiVkFlushPlan plan = {};
    for (size_t i = 0; i < count; ++i) EpiVkPlanFlushStep(plan, surfaces[i], completed);
    return plan;
}

// ---- KMD device residency resume policy (UWP PLM suspend / DXGI Trim protection) ----
// Turnip submits on its own WDDM device, so after a UWP PLM suspend or DXGI trim/offer/reclaim
// dxgmms2 may resume Turnip's device while leaving epiumd_vk's D3D11 WDDM device (which owns
// kmdGpuVa surfaces) suspended with unmapped L2/L3 page tables. Resume it before GPU access.
static const uint64_t EPI_VK_KMD_RESUME_GAP_MS = 500u;

static inline bool EpiVkShouldResumeKmdResidency(bool dirty, uint64_t lastTick, uint64_t nowTick)
{
    if (dirty || lastTick == 0u) return true;
    if (nowTick < lastTick) return true;
    return (nowTick - lastTick) >= EPI_VK_KMD_RESUME_GAP_MS;
}

// ---- GPU probe state ----

// Bits 0..1: 0 not known, 1 the GPU works, 2 it does not. The other bits count the probes, so that news about an old
// probe never replaces the result of a newer one.
static inline LONG EpiVkProbeResult(LONG word) { return word & 3; }
static inline LONG EpiVkProbeNext(LONG word, LONG result) { return (LONG)((((ULONG)word & ~3u) + 4u) | (ULONG)result); }

// The device that was created after this probe result was lost: the next adapter tests the GPU again.
static inline void EpiVkProbeForget(volatile LONG* state, LONG seen)
{
    if (EpiVkProbeResult(seen) == 1) InterlockedCompareExchange(state, seen & ~3L, seen);
}

// No device can be created although the probe succeeded: use WARP from now on, unless another thread has probed again
// since. Losing the device during its creation may have cleared the result already.
static inline void EpiVkProbeReject(volatile LONG* state, LONG seen)
{
    const LONG bad = (seen & ~3L) | 2L;
    if (InterlockedCompareExchange(state, bad, seen) != seen) InterlockedCompareExchange(state, bad, seen & ~3L);
}

// ---- Clears of unordered access views with integer values ----

static inline float EpiVkSmallFloat(uint32_t v, uint32_t mantissaBits, bool isSigned)
{
    const uint32_t mant = v & ((1u << mantissaBits) - 1u);
    const uint32_t exp = (v >> mantissaBits) & 31u;
    const uint32_t sign = isSigned ? ((v >> (mantissaBits + 5u)) & 1u) : 0u;
    union { uint32_t u; float f; } r;
    if (exp == 31u) {
        r.u = 0x7F800000u | (mant << (23u - mantissaBits));
    } else if (exp == 0u) {
        r.f = (float)mant / (float)(1u << mantissaBits) / 16384.0f;
    } else {
        r.u = ((exp + 112u) << 23u) | (mant << (23u - mantissaBits));
    }
    r.u |= sign << 31u;
    return r.f;
}

static inline float EpiVkUnorm(uint32_t v, uint32_t bits)
{
    const uint32_t max = (1u << bits) - 1u;
    return (float)(v & max) / (float)max;
}

static inline float EpiVkSnorm(uint32_t v, uint32_t bits)
{
    const int32_t s = (int32_t)(v << (32u - bits)) >> (32u - bits);
    const float f = (float)s / (float)((1u << (bits - 1u)) - 1u);
    return f < -1.0f ? -1.0f : f;
}

// The other direction, with the rounding of D3D: to the nearest value, floats below the range become 0.
static inline uint32_t EpiVkToSmallFloat(float f, uint32_t mantissaBits, bool isSigned)
{
    union { float f; uint32_t u; } v;
    v.f = f;
    const uint32_t sign = v.u >> 31u, mag = v.u & 0x7FFFFFFFu, inf = 31u << mantissaBits;
    const uint32_t signBit = isSigned ? sign << (mantissaBits + 5u) : 0u;
    if (mag > 0x7F800000u) return signBit | inf | (1u << (mantissaBits - 1u));
    if (sign && !isSigned) return 0u;
    if (mag >= 0x47800000u) return signBit | (mag == 0x7F800000u ? inf : inf - 1u);   // 65536 and more
    if (mag < 0x38800000u) {                                                             // below 2^-14: denormal
        v.u = mag;
        return signBit | (uint32_t)(v.f * 16384.0f * (float)(1u << mantissaBits) + 0.5f);
    }
    const uint32_t shift = 23u - mantissaBits;
    const uint32_t r = (mag - (112u << 23u) + (1u << (shift - 1u))) >> shift;
    return signBit | (r >= inf ? inf - 1u : r);
}

static inline uint32_t EpiVkToUnorm(float f, uint32_t bits)
{
    const float max = (float)((1u << bits) - 1u);
    return f > 0.0f ? (uint32_t)((f < 1.0f ? f : 1.0f) * max + 0.5f) : 0u;   // NaN becomes 0
}

static inline uint32_t EpiVkToSnorm(float f, uint32_t bits)
{
    const float max = (float)((1u << (bits - 1u)) - 1u);
    if (!(f == f)) return 0u;
    f = (f < -1.0f ? -1.0f : f > 1.0f ? 1.0f : f) * max;
    return (uint32_t)(int32_t)(f < 0.0f ? f - 0.5f : f + 0.5f) & ((1u << bits) - 1u);
}

// ---- Feature Level 12_0 capability negotiation & graceful fallback ----

// Matches D3D11DDI_3DPIPELINELEVEL numeric values from d3d10umddi.h (verified by static_assert in epiumd_vk_fmt.h).
static constexpr uint32_t EPI_VK_3DPIPELINELEVEL_10_0 = 0u;
static constexpr uint32_t EPI_VK_3DPIPELINELEVEL_10_1 = 1u;
static constexpr uint32_t EPI_VK_3DPIPELINELEVEL_11_0 = 2u;
static constexpr uint32_t EPI_VK_3DPIPELINELEVEL_11_1 = 3u;
static constexpr uint32_t EPI_VK_3DPIPELINELEVEL_9_1  = 4u;
static constexpr uint32_t EPI_VK_3DPIPELINELEVEL_9_2  = 5u;
static constexpr uint32_t EPI_VK_3DPIPELINELEVEL_9_3  = 6u;
static constexpr uint32_t EPI_VK_3DPIPELINELEVEL_12_0 = 7u;

static constexpr uint32_t EPI_VK_PIPELINE_CAPS_11_1 =
    (1u << EPI_VK_3DPIPELINELEVEL_10_0) |
    (1u << EPI_VK_3DPIPELINELEVEL_10_1) |
    (1u << EPI_VK_3DPIPELINELEVEL_11_0) |
    (1u << EPI_VK_3DPIPELINELEVEL_11_1) |
    (1u << EPI_VK_3DPIPELINELEVEL_9_1)  |
    (1u << EPI_VK_3DPIPELINELEVEL_9_2)  |
    (1u << EPI_VK_3DPIPELINELEVEL_9_3);

// Matches D3DWDDM1_3DDI_TILED_RESOURCES_SUPPORT_FLAG numeric values from d3d10umddi.h.
static constexpr uint32_t EPI_VK_TILED_TIER_NONE = 0u;
static constexpr uint32_t EPI_VK_TILED_TIER_1    = 0x00000001u;
static constexpr uint32_t EPI_VK_TILED_TIER_2    = 0x00000002u;

// Matches D3D11DDICAPS_SHADER_* numeric values from d3d10umddi.h.
static constexpr uint32_t EPI_VK_SHADER_CAP_COMPUTE_4X          = 0x00000002u;
static constexpr uint32_t EPI_VK_SHADER_CAP_DEBUGGABLE          = 0x00000004u;
static constexpr uint32_t EPI_VK_SHADER_CAP_TYPED_UAV_LOAD_ADDL = 0x00000020u;

// Matches D3DWDDM2_0DDI_CONSERVATIVE_RASTERIZATION_NOT_SUPPORTED from d3d10umddi.h.
static constexpr uint32_t EPI_VK_CONSERVATIVE_RAST_NONE = 0u;

struct EpiVkAdapterCaps {
    bool gpuUsable = false;
    bool hasLogicOp = false;
    bool hasVertexPipelineStoresAndAtomics = false;
    bool hasStorageImageReadWithoutFormat = false;
    bool hasStorageImageWriteWithoutFormat = false;
    bool hasSparseBinding = false;
    bool hasSparseResidencyBuffer = false;
    bool hasSparseResidencyImage2DFeature = false; // Raw VkPhysicalDeviceFeatures.sparseResidencyImage2D
    bool hasSparseResidencyImage2DProbed = false;  // Live 2D sparse image probe succeeded (e.g. Turnip Adreno 642L)
    bool hasSparseResidencyImage2D = false;        // hasSparseResidencyImage2DFeature || hasSparseResidencyImage2DProbed
    bool hasSparseResidencyAliased = false;
    bool hasSparseQueue = false;
    bool hasShaderResourceResidency = false;
    bool hasShaderResourceMinLod = false;
    bool hasSparseResidency = false;               // sparseBinding && sparseResidencyBuffer && sparseResidencyImage2D && sparseQueue
    bool hasSamplerFilterMinmax = false;

    bool HasSparseImage2D() const
    {
        return hasSparseResidencyImage2D || hasSparseResidencyImage2DFeature || hasSparseResidencyImage2DProbed;
    }
};

struct EpiVkD3d11Caps {
    uint32_t pipelineSupportCaps = EPI_VK_PIPELINE_CAPS_11_1;
    uint32_t shaderCaps = EPI_VK_SHADER_CAP_COMPUTE_4X | EPI_VK_SHADER_CAP_DEBUGGABLE;
    uint32_t tiledResourcesSupportFlags = EPI_VK_TILED_TIER_NONE;
    uint32_t conservativeRasterizationTier = EPI_VK_CONSERVATIVE_RAST_NONE;
    bool outputMergerLogicOp = false;
    bool typedUavLoadAdditionalFormats = false;
    bool rovsSupported = false;
    bool psSpecifiedStencilRefSupported = false;
    bool mapOnDefaultTextures = false;
    bool standardSwizzle64K = false;
    bool unifiedMemoryArchitecture = true;
    bool cacheCoherentUma = false;
    bool vpAndRtArrayIndexFromAnyShader = false;
    bool supportsFl12_0 = false;
};

static inline EpiVkD3d11Caps EpiVkComputeD3d11Caps(const EpiVkAdapterCaps& vk)
{
    EpiVkD3d11Caps out = {};
    if (!vk.gpuUsable) return out;

    out.outputMergerLogicOp = vk.hasLogicOp;
    out.typedUavLoadAdditionalFormats =
        vk.hasStorageImageReadWithoutFormat && vk.hasStorageImageWriteWithoutFormat;
    if (out.typedUavLoadAdditionalFormats) {
        out.shaderCaps |= EPI_VK_SHADER_CAP_TYPED_UAV_LOAD_ADDL;
    }

    const bool hasSparseBase =
        vk.hasSparseBinding &&
        vk.hasSparseResidencyBuffer &&
        vk.HasSparseImage2D() &&
        vk.hasSparseQueue;

    // D3D11.2 Tiled Resources Tier 1 implies MinMaxFiltering & ClearView depth support.
    // Tier 2 additionally guarantees aliased bindings, HW PRR zero-reads/dropped-writes,
    // CheckAccessFullyMapped (shaderResourceResidency), and per-sample MinLOD (shaderResourceMinLod).
    const bool tiledTier2Ok =
        hasSparseBase &&
        vk.hasSparseResidencyAliased &&
        vk.hasSamplerFilterMinmax &&
        vk.hasShaderResourceResidency &&
        vk.hasShaderResourceMinLod;
    const bool tiledTier1Ok = hasSparseBase && vk.hasSamplerFilterMinmax;

    if (tiledTier2Ok) out.tiledResourcesSupportFlags = EPI_VK_TILED_TIER_2;
    else if (tiledTier1Ok) out.tiledResourcesSupportFlags = EPI_VK_TILED_TIER_1;
    else out.tiledResourcesSupportFlags = EPI_VK_TILED_TIER_NONE;

    // Direct3D 11 Feature Level 12_0 requires FL 11_1 baseline (OutputMergerLogicOp + 64 UAVs across stages)
    // plus TiledResourcesTier >= 2 and TypedUAVLoadAdditionalFormats.
    // Gracefully fall back to FL 11_1 when any FL 12_0 prerequisite is unavailable.
    out.supportsFl12_0 =
        out.outputMergerLogicOp &&
        vk.hasVertexPipelineStoresAndAtomics &&
        out.typedUavLoadAdditionalFormats &&
        out.tiledResourcesSupportFlags == EPI_VK_TILED_TIER_2;

    out.pipelineSupportCaps = EPI_VK_PIPELINE_CAPS_11_1;
    if (out.supportsFl12_0) {
        out.pipelineSupportCaps |= (1u << EPI_VK_3DPIPELINELEVEL_12_0);
    }
    return out;
}

// ---- Tiled resource tile-count & span coalescing helpers (pure C++, host-testable) ----

static constexpr uint64_t EPI_VK_TILE_BYTES = 65536ULL;

struct EpiVkTileDims3D {
    uint32_t x = 0u, y = 0u, z = 0u;
};

static inline EpiVkTileDims3D EpiVkCalcMipTileDims(
    uint32_t texW, uint32_t texH, uint32_t texD, uint32_t mip,
    uint32_t tileW, uint32_t tileH, uint32_t tileD)
{
    if (tileW == 0u) tileW = 1u;
    if (tileH == 0u) tileH = 1u;
    if (tileD == 0u) tileD = 1u;
    return {
        (EpiVkMipDim(texW, mip) + tileW - 1u) / tileW,
        (EpiVkMipDim(texH, mip) + tileH - 1u) / tileH,
        (EpiVkMipDim(texD, mip) + tileD - 1u) / tileD
    };
}

struct EpiVkSparseBufSpan {
    uint64_t resourceOffset = 0u;
    uint64_t size = 0u;
    uint64_t memHandle = 0u; // 0 == NULL unmap
    uint64_t memOffset = 0u;
};

// Appends a 64 KiB buffer tile bind, coalescing with the previous span when resource offsets are
// contiguous and either both are NULL unmaps or both reference contiguous offsets in the same VkDeviceMemory.
static inline bool EpiVkCanCoalesceBufSpan(const EpiVkSparseBufSpan& prev,
                                           uint64_t resOff, uint64_t memHandle, uint64_t memOff)
{
    if (prev.resourceOffset + prev.size != resOff) return false;
    if (prev.memHandle == 0u && memHandle == 0u) return true;
    return prev.memHandle != 0u && prev.memHandle == memHandle && (prev.memOffset + prev.size == memOff);
}

// ---- NV12 dual-plane linear layout helpers (pure C++, host-testable) ----

static inline uint32_t EpiVkNv12UvDim(uint32_t d) { return (d + 1u) / 2u; }
static inline uint32_t EpiVkNv12RowPitch(uint32_t width) { return EpiVkLinearPitch(width, 1u); }

// D3D11 NV12 linear layout for one mip level:
//   Y plane:  [0, rowPitch * mh)                   width=mw,   height=mh,   1 B/px
//   UV plane: [rowPitch * mh, rowPitch * (mh+uvH)) width=uvW,  height=uvH,  2 B/px (interleaved CbCr)
static inline EpiVkLinearSub EpiVkNv12LinearMip(uint32_t width, uint32_t height, uint32_t mip)
{
    const uint32_t mw = EpiVkMipDim(width, mip);
    const uint32_t mh = EpiVkMipDim(height, mip);
    const uint32_t uvH = EpiVkNv12UvDim(mh);
    EpiVkLinearSub s = {};
    s.rowPitch = EpiVkNv12RowPitch(mw);
    s.rows = mh + uvH;
    s.slices = 1u;
    s.slicePitch = s.rowPitch * s.rows;
    s.bytes = (uint64_t)s.slicePitch;
    return s;
}

static inline uint64_t EpiVkNv12UvOffset(uint32_t rowPitch, uint32_t mipHeight)
{
    return (uint64_t)rowPitch * mipHeight;
}

static inline EpiVkLinearSub EpiVkNv12LinearSubresource(uint32_t width, uint32_t height, uint32_t mips, uint32_t sub)
{
    const uint32_t mCount = mips ? mips : 1u;
    const uint32_t mip = sub % mCount, layer = sub / mCount;
    uint64_t layerBytes = 0, mipOffset = 0;
    for (uint32_t m = 0; m < mCount; ++m) {
        if (m == mip) mipOffset = layerBytes;
        layerBytes += EpiVkAlignUp(EpiVkNv12LinearMip(width, height, m).bytes, 256u);
    }
    EpiVkLinearSub s = EpiVkNv12LinearMip(width, height, mip);
    s.offset = layerBytes * layer + mipOffset;
    return s;
}

static inline uint64_t EpiVkNv12LinearTotal(uint32_t width, uint32_t height, uint32_t mips, uint32_t layers)
{
    const uint32_t mCount = mips ? mips : 1u;
    const uint32_t lCount = layers ? layers : 1u;
    const EpiVkLinearSub last = EpiVkNv12LinearSubresource(width, height, mCount, mCount * lCount - 1u);
    return EpiVkAlignUp(last.offset + last.bytes, 256u);
}

// ---- Video Processor YCbCr -> RGB matrix helpers (pure C++, host-testable) ----

enum class EpiVkYcbcrMatrix : uint8_t { Bt601 = 0, Bt709 = 1, Bt2020 = 2 };

struct EpiVkVideoMatrix {
    float rowR[4];
    float rowG[4];
    float rowB[4];
    float outRgbScale; // 0 = full range [0..1] passthrough
    float outRgbBias;
};

static inline EpiVkVideoMatrix EpiVkBuildYuvToRgbMatrix(EpiVkYcbcrMatrix mat, bool fullRangeIn, bool fullRangeOut)
{
    float crR = 1.402f, cbG = -0.344136286f, crG = -0.714136286f, cbB = 1.772f;
    if (mat == EpiVkYcbcrMatrix::Bt709) {
        crR = 1.5748f; cbG = -0.187324273f; crG = -0.468124273f; cbB = 1.8556f;
    } else if (mat == EpiVkYcbcrMatrix::Bt2020) {
        crR = 1.4746f; cbG = -0.164553127f; crG = -0.571353127f; cbB = 1.8814f;
    }
    const float yScale = fullRangeIn ? 1.0f : (255.0f / 219.0f);
    const float yBias  = fullRangeIn ? 0.0f : (-16.0f / 219.0f);
    const float cScale = fullRangeIn ? 1.0f : (255.0f / 224.0f);
    const float cBias  = fullRangeIn ? (-128.0f / 255.0f) : (-128.0f / 224.0f);

    EpiVkVideoMatrix m = {};
    m.rowR[0] = yScale; m.rowR[1] = 0.0f;          m.rowR[2] = crR * cScale; m.rowR[3] = yBias + crR * cBias;
    m.rowG[0] = yScale; m.rowG[1] = cbG * cScale;  m.rowG[2] = crG * cScale; m.rowG[3] = yBias + (cbG + crG) * cBias;
    m.rowB[0] = yScale; m.rowB[1] = cbB * cScale;  m.rowB[2] = 0.0f;         m.rowB[3] = yBias + cbB * cBias;
    m.outRgbScale = fullRangeOut ? 0.0f : (219.0f / 255.0f);
    m.outRgbBias  = fullRangeOut ? 0.0f : (16.0f / 255.0f);
    return m;
}

static inline void EpiVkEvalYuvToRgb(const EpiVkVideoMatrix& m, float y, float u, float v, float outRgb[3])
{
    auto sat = [](float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); };
    float r = sat(m.rowR[0] * y + m.rowR[1] * u + m.rowR[2] * v + m.rowR[3]);
    float g = sat(m.rowG[0] * y + m.rowG[1] * u + m.rowG[2] * v + m.rowG[3]);
    float b = sat(m.rowB[0] * y + m.rowB[1] * u + m.rowB[2] * v + m.rowB[3]);
    if (m.outRgbScale > 0.0f) {
        r = sat(r * m.outRgbScale + m.outRgbBias);
        g = sat(g * m.outRgbScale + m.outRgbBias);
        b = sat(b * m.outRgbScale + m.outRgbBias);
    }
    outRgb[0] = r; outRgb[1] = g; outRgb[2] = b;
}
