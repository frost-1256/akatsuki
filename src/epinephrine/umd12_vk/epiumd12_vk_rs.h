// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD (epiumd12_vk.dll) - Root Signature RTS0 v1.0/v1.1/v1.2 parser & Vulkan Set 0 binding planner.
// Pure C++17 (no D3D12 DDI or Vulkan header dependencies) so umd12_host_test.cpp can test it directly on x64.
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

// ---- Root Signature IR enums (matching D3D12 / D3D12DDI wire values) ----

enum class EpiVk12RsParamType : uint32_t {
    Table     = 0,
    Constants = 1,
    Cbv       = 2,
    Srv       = 3,
    Uav       = 4,
};

enum class EpiVk12RsRangeType : uint32_t {
    Srv     = 0,
    Uav     = 1,
    Cbv     = 2,
    Sampler = 3,
};

enum class EpiVk12RsVisibility : uint32_t {
    All           = 0,
    Vertex        = 1,
    Hull          = 2,
    Domain        = 3,
    Geometry      = 4,
    Pixel         = 5,
    Amplification = 6,
    Mesh          = 7,
};

// Matches dxil_spv_shader_stage values.
enum class EpiVk12ShaderStage : uint32_t {
    Unknown  = 0,
    Vertex   = 1,
    Hull     = 2,
    Domain   = 3,
    Geometry = 4,
    Pixel    = 5,
    Compute  = 6,
};

// Raw VkDescriptorType numeric constants (verified against vulkan_core.h).
enum EpiVk12VkDescType : uint32_t {
    EPI_VK12_VK_DESC_SAMPLER              = 0,
    EPI_VK12_VK_DESC_SAMPLED_IMAGE        = 2,
    EPI_VK12_VK_DESC_STORAGE_IMAGE        = 3,
    EPI_VK12_VK_DESC_UNIFORM_TEXEL_BUFFER = 4,
    EPI_VK12_VK_DESC_STORAGE_TEXEL_BUFFER = 5,
    EPI_VK12_VK_DESC_UNIFORM_BUFFER       = 6,
    EPI_VK12_VK_DESC_STORAGE_BUFFER       = 7,
};

static constexpr uint32_t EPI_VK12_RS_OFFSET_APPEND   = 0xFFFFFFFFu;
static constexpr uint32_t EPI_VK12_RS_UNBOUNDED_COUNT = 0xFFFFFFFFu;
// Tier 2 Resource Binding caps:
// - CBV: up to 14/stage (16 scalar + 16 array)
// - Sampler: full-heap (16 scalar + 256 array)
// - UAV: 64 across all stages (64 scalar + 64 array)
// - SRV: full-heap (128 scalar + 256 array)
static constexpr uint32_t EPI_VK12_RS_MAX_SCALAR_SLOTS         = 16u;
static constexpr uint32_t EPI_VK12_RS_MAX_SCALAR_SLOTS_CBV     = 16u;
static constexpr uint32_t EPI_VK12_RS_MAX_SCALAR_SLOTS_SAMPLER = 16u;
static constexpr uint32_t EPI_VK12_RS_MAX_SCALAR_SLOTS_UAV     = 64u;
static constexpr uint32_t EPI_VK12_RS_MAX_SCALAR_SLOTS_SRV     = 128u;
static constexpr uint32_t EPI_VK12_RS_MAX_ARRAY_SLOTS          = 256u;
static constexpr uint32_t EPI_VK12_RS_MAX_ARRAY_SLOTS_CBV      = 16u;
static constexpr uint32_t EPI_VK12_RS_MAX_ARRAY_SLOTS_UAV      = 64u;

struct EpiVk12RsRange {
    EpiVk12RsRangeType type = EpiVk12RsRangeType::Srv;
    uint32_t numDescriptors = 0;
    uint32_t baseShaderRegister = 0;
    uint32_t registerSpace = 0;
    uint32_t flags = 0;
    uint32_t offsetInTable = 0;
    uint32_t resolvedOffsetInTable = 0;
};

struct EpiVk12RsParam {
    EpiVk12RsParamType type = EpiVk12RsParamType::Table;
    EpiVk12RsVisibility visibility = EpiVk12RsVisibility::All;

    // Constants / Root Descriptor fields
    uint32_t shaderRegister = 0;
    uint32_t registerSpace = 0;
    uint32_t num32BitValues = 0;
    uint32_t descriptorFlags = 0;

    // Descriptor Table ranges
    std::vector<EpiVk12RsRange> ranges;
};

struct EpiVk12RsStaticSampler {
    uint32_t filter = 0;
    uint32_t addressU = 1;
    uint32_t addressV = 1;
    uint32_t addressW = 1;
    float mipLodBias = 0.0f;
    uint32_t maxAnisotropy = 1;
    uint32_t comparisonFunc = 1;
    uint32_t borderColor = 0;
    float minLod = 0.0f;
    float maxLod = 3.402823466e+38f;
    uint32_t shaderRegister = 0;
    uint32_t registerSpace = 0;
    EpiVk12RsVisibility visibility = EpiVk12RsVisibility::All;
    uint32_t flags = 0;
};

struct EpiVk12RsDesc {
    uint32_t version = 2; // 1 = v1.0, 2 = v1.1, 3 = v1.2
    uint32_t flags = 0;
    std::vector<EpiVk12RsParam> params;
    std::vector<EpiVk12RsStaticSampler> staticSamplers;
};

// ---- Bounds-checked RTS0 binary blob parser (raw RTS0 payload OR DXBC container with RTS0 chunk) ----

namespace epi_rs_detail {

static inline bool ReadU32At(const uint8_t* base, size_t size, size_t off, uint32_t& out)
{
    if (off > size || size - off < 4u) return false;
    memcpy(&out, base + off, 4u);
    return true;
}

static inline bool ReadF32At(const uint8_t* base, size_t size, size_t off, float& out)
{
    if (off > size || size - off < 4u) return false;
    memcpy(&out, base + off, 4u);
    return true;
}

static inline bool CheckArrayBounds(size_t totalSize, uint32_t byteOffset, uint32_t count, uint32_t elemBytes)
{
    if ((size_t)byteOffset > totalSize) return false;
    const size_t avail = totalSize - (size_t)byteOffset;
    if (elemBytes == 0u) return true;
    return (size_t)count <= avail / (size_t)elemBytes;
}

static inline uint32_t MakeFourCC(char a, char b, char c, char d)
{
    return (uint32_t)(uint8_t)a |
           ((uint32_t)(uint8_t)b << 8) |
           ((uint32_t)(uint8_t)c << 16) |
           ((uint32_t)(uint8_t)d << 24);
}

} // namespace epi_rs_detail

static inline bool EpiVk12ResolveTableOffsets(EpiVk12RsDesc& desc, std::string* errOut = nullptr)
{
    for (auto& p : desc.params) {
        if (p.type != EpiVk12RsParamType::Table) continue;
        uint64_t cursor = 0;
        bool prevUnbounded = false;
        for (auto& r : p.ranges) {
            if (r.offsetInTable == EPI_VK12_RS_OFFSET_APPEND) {
                if (prevUnbounded) {
                    if (errOut) *errOut = "OFFSET_APPEND after unbounded descriptor range";
                    return false;
                }
                if (cursor > 0xFFFFFFFFULL) {
                    if (errOut) *errOut = "Descriptor table offset overflow";
                    return false;
                }
                r.resolvedOffsetInTable = (uint32_t)cursor;
            } else {
                r.resolvedOffsetInTable = r.offsetInTable;
            }
            if (r.numDescriptors == EPI_VK12_RS_UNBOUNDED_COUNT) {
                prevUnbounded = true;
            } else {
                prevUnbounded = false;
                cursor = (uint64_t)r.resolvedOffsetInTable + (uint64_t)r.numDescriptors;
            }
        }
    }
    return true;
}

static inline bool EpiVk12ParseRootSigBlob(const void* data, size_t size, EpiVk12RsDesc& out, std::string* errOut = nullptr)
{
    out = {};
    if (!data || size < 24u) {
        if (errOut) *errOut = "Root signature blob too small";
        return false;
    }

    const auto* bytes = static_cast<const uint8_t*>(data);
    const uint8_t* payload = bytes;
    size_t payloadSize = size;

    // If wrapped inside a DXBC container, extract the RTS0 chunk first.
    uint32_t firstDword = 0;
    (void)epi_rs_detail::ReadU32At(bytes, size, 0, firstDword);
    if (firstDword == epi_rs_detail::MakeFourCC('D', 'X', 'B', 'C')) {
        if (size < 32u) {
            if (errOut) *errOut = "Truncated DXBC container header";
            return false;
        }
        uint32_t containerBytes = 0, partCount = 0;
        if (!epi_rs_detail::ReadU32At(bytes, size, 24u, containerBytes) ||
            !epi_rs_detail::ReadU32At(bytes, size, 28u, partCount)) {
            if (errOut) *errOut = "Failed reading DXBC header";
            return false;
        }
        if (containerBytes > size || partCount > 256u ||
            !epi_rs_detail::CheckArrayBounds(size, 32u, partCount, 4u)) {
            if (errOut) *errOut = "Invalid DXBC container bounds";
            return false;
        }
        bool foundRts0 = false;
        const uint32_t tagRts0 = epi_rs_detail::MakeFourCC('R', 'T', 'S', '0');
        for (uint32_t i = 0; i < partCount; ++i) {
            uint32_t partOff = 0;
            if (!epi_rs_detail::ReadU32At(bytes, size, 32u + (size_t)i * 4u, partOff)) return false;
            uint32_t fourcc = 0, partSize = 0;
            if (!epi_rs_detail::ReadU32At(bytes, size, (size_t)partOff, fourcc) ||
                !epi_rs_detail::ReadU32At(bytes, size, (size_t)partOff + 4u, partSize)) {
                if (errOut) *errOut = "Truncated DXBC part header";
                return false;
            }
            if ((size_t)partOff + 8u > size || partSize > size - ((size_t)partOff + 8u)) {
                if (errOut) *errOut = "DXBC part out of bounds";
                return false;
            }
            if (fourcc == tagRts0) {
                payload = bytes + partOff + 8u;
                payloadSize = partSize;
                foundRts0 = true;
                break;
            }
        }
        if (!foundRts0) {
            if (errOut) *errOut = "DXBC container missing RTS0 chunk";
            return false;
        }
    }

    if (payloadSize < 24u) {
        if (errOut) *errOut = "RTS0 payload smaller than 24-byte header";
        return false;
    }

    uint32_t version = 0, numParams = 0, paramsOff = 0, numSamplers = 0, samplersOff = 0, flags = 0;
    if (!epi_rs_detail::ReadU32At(payload, payloadSize, 0u, version) ||
        !epi_rs_detail::ReadU32At(payload, payloadSize, 4u, numParams) ||
        !epi_rs_detail::ReadU32At(payload, payloadSize, 8u, paramsOff) ||
        !epi_rs_detail::ReadU32At(payload, payloadSize, 12u, numSamplers) ||
        !epi_rs_detail::ReadU32At(payload, payloadSize, 16u, samplersOff) ||
        !epi_rs_detail::ReadU32At(payload, payloadSize, 20u, flags)) {
        if (errOut) *errOut = "Failed reading RTS0 header";
        return false;
    }

    if (version < 1u || version > 3u) {
        if (errOut) *errOut = "Unsupported RTS0 version";
        return false;
    }
    if (numParams > 64u || numSamplers > 256u) {
        if (errOut) *errOut = "Excessive RTS0 parameter or sampler count";
        return false;
    }

    out.version = version;
    out.flags = flags;

    if (numParams > 0u) {
        if (!epi_rs_detail::CheckArrayBounds(payloadSize, paramsOff, numParams, 12u)) {
            if (errOut) *errOut = "RTS0 root parameters array out of bounds";
            return false;
        }
        out.params.resize(numParams);
        for (uint32_t i = 0; i < numParams; ++i) {
            const size_t entryOff = (size_t)paramsOff + (size_t)i * 12u;
            uint32_t pType = 0, vis = 0, dataOff = 0;
            if (!epi_rs_detail::ReadU32At(payload, payloadSize, entryOff + 0u, pType) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, entryOff + 4u, vis) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, entryOff + 8u, dataOff)) {
                return false;
            }
            if (pType > 4u || vis > 7u) {
                if (errOut) *errOut = "Invalid RTS0 root parameter type or visibility";
                return false;
            }
            auto& p = out.params[i];
            p.type = static_cast<EpiVk12RsParamType>(pType);
            p.visibility = static_cast<EpiVk12RsVisibility>(vis);

            switch (p.type) {
            case EpiVk12RsParamType::Table: {
                uint32_t numRanges = 0, rangesOff = 0;
                if (!epi_rs_detail::ReadU32At(payload, payloadSize, (size_t)dataOff + 0u, numRanges) ||
                    !epi_rs_detail::ReadU32At(payload, payloadSize, (size_t)dataOff + 4u, rangesOff)) {
                    if (errOut) *errOut = "Truncated descriptor table header";
                    return false;
                }
                if (numRanges > 256u) {
                    if (errOut) *errOut = "Excessive descriptor range count";
                    return false;
                }
                const uint32_t rangeStride = (version == 1u) ? 20u : 24u;
                if (numRanges > 0u && !epi_rs_detail::CheckArrayBounds(payloadSize, rangesOff, numRanges, rangeStride)) {
                    if (errOut) *errOut = "Descriptor ranges out of bounds";
                    return false;
                }
                p.ranges.resize(numRanges);
                for (uint32_t r = 0; r < numRanges; ++r) {
                    const size_t ro = (size_t)rangesOff + (size_t)r * rangeStride;
                    uint32_t rType = 0;
                    if (!epi_rs_detail::ReadU32At(payload, payloadSize, ro + 0u, rType) ||
                        !epi_rs_detail::ReadU32At(payload, payloadSize, ro + 4u, p.ranges[r].numDescriptors) ||
                        !epi_rs_detail::ReadU32At(payload, payloadSize, ro + 8u, p.ranges[r].baseShaderRegister) ||
                        !epi_rs_detail::ReadU32At(payload, payloadSize, ro + 12u, p.ranges[r].registerSpace)) {
                        return false;
                    }
                    if (rType > 3u) {
                        if (errOut) *errOut = "Invalid descriptor range type";
                        return false;
                    }
                    p.ranges[r].type = static_cast<EpiVk12RsRangeType>(rType);
                    if (version == 1u) {
                        p.ranges[r].flags = 0u;
                        if (!epi_rs_detail::ReadU32At(payload, payloadSize, ro + 16u, p.ranges[r].offsetInTable)) return false;
                    } else {
                        if (!epi_rs_detail::ReadU32At(payload, payloadSize, ro + 16u, p.ranges[r].flags) ||
                            !epi_rs_detail::ReadU32At(payload, payloadSize, ro + 20u, p.ranges[r].offsetInTable)) {
                            return false;
                        }
                    }
                }
                break;
            }
            case EpiVk12RsParamType::Constants: {
                if (!epi_rs_detail::ReadU32At(payload, payloadSize, (size_t)dataOff + 0u, p.shaderRegister) ||
                    !epi_rs_detail::ReadU32At(payload, payloadSize, (size_t)dataOff + 4u, p.registerSpace) ||
                    !epi_rs_detail::ReadU32At(payload, payloadSize, (size_t)dataOff + 8u, p.num32BitValues)) {
                    if (errOut) *errOut = "Truncated root constants payload";
                    return false;
                }
                if (p.num32BitValues > 64u) {
                    if (errOut) *errOut = "Root constants exceed 64 dwords";
                    return false;
                }
                break;
            }
            case EpiVk12RsParamType::Cbv:
            case EpiVk12RsParamType::Srv:
            case EpiVk12RsParamType::Uav: {
                if (!epi_rs_detail::ReadU32At(payload, payloadSize, (size_t)dataOff + 0u, p.shaderRegister) ||
                    !epi_rs_detail::ReadU32At(payload, payloadSize, (size_t)dataOff + 4u, p.registerSpace)) {
                    if (errOut) *errOut = "Truncated root descriptor payload";
                    return false;
                }
                if (version >= 2u) {
                    if (!epi_rs_detail::ReadU32At(payload, payloadSize, (size_t)dataOff + 8u, p.descriptorFlags)) {
                        if (errOut) *errOut = "Truncated v1.1 root descriptor flags";
                        return false;
                    }
                }
                break;
            }
            }
        }
    }

    if (numSamplers > 0u) {
        const uint32_t sampStride = (version >= 3u) ? 56u : 52u;
        if (!epi_rs_detail::CheckArrayBounds(payloadSize, samplersOff, numSamplers, sampStride)) {
            if (errOut) *errOut = "Static samplers out of bounds";
            return false;
        }
        out.staticSamplers.resize(numSamplers);
        for (uint32_t i = 0; i < numSamplers; ++i) {
            const size_t so = (size_t)samplersOff + (size_t)i * sampStride;
            auto& s = out.staticSamplers[i];
            uint32_t vis = 0;
            if (!epi_rs_detail::ReadU32At(payload, payloadSize, so + 0u, s.filter) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 4u, s.addressU) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 8u, s.addressV) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 12u, s.addressW) ||
                !epi_rs_detail::ReadF32At(payload, payloadSize, so + 16u, s.mipLodBias) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 20u, s.maxAnisotropy) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 24u, s.comparisonFunc) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 28u, s.borderColor) ||
                !epi_rs_detail::ReadF32At(payload, payloadSize, so + 32u, s.minLod) ||
                !epi_rs_detail::ReadF32At(payload, payloadSize, so + 36u, s.maxLod) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 40u, s.shaderRegister) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 44u, s.registerSpace) ||
                !epi_rs_detail::ReadU32At(payload, payloadSize, so + 48u, vis)) {
                return false;
            }
            if (vis > 7u) {
                if (errOut) *errOut = "Invalid static sampler visibility";
                return false;
            }
            s.visibility = static_cast<EpiVk12RsVisibility>(vis);
            if (version >= 3u) {
                if (!epi_rs_detail::ReadU32At(payload, payloadSize, so + 52u, s.flags)) return false;
            }
        }
    }

    return EpiVk12ResolveTableOffsets(out, errOut);
}

// ---- Deterministic Vulkan Set 0 + Push Constant Binding Plan ----

struct EpiVk12VkBindingDesc {
    uint32_t binding = 0;
    uint32_t vkDescType = 0; // EpiVk12VkDescType
    uint32_t descriptorCount = 1;
    int32_t immutableSamplerIdx = -1;
};

struct EpiVk12RsRangePlan {
    EpiVk12RsRangeType type = EpiVk12RsRangeType::Srv;
    uint32_t baseShaderRegister = 0;
    uint32_t registerSpace = 0;
    uint32_t numDescriptors = 0;      // original count (may be UNBOUNDED)
    uint32_t tableOffset = 0;         // resolved offset in descriptor table
    uint32_t scalarSlots = 0;         // per-register scalar bindings [0..scalarSlots-1]
    uint32_t arrayCount = 0;          // array binding count
    uint32_t scalarBaseBinding = 0;   // for SRV/UAV: stride 3 (0=img, 1=ssbo, 2=texel); for CBV/Sampler: stride 1
    uint32_t arrayBaseBinding = 0;    // same stride; equals scalarBaseBinding when arrayCount == 1
    bool hasSeparateArray = false;
};

struct EpiVk12RsParamPlan {
    EpiVk12RsParamType type = EpiVk12RsParamType::Table;
    EpiVk12RsVisibility visibility = EpiVk12RsVisibility::All;
    uint32_t shaderRegister = 0;
    uint32_t registerSpace = 0;
    uint32_t pushWordOffset = 0;
    uint32_t pushWordCount = 0;
    uint32_t rootDescBinding = 0;
    std::vector<EpiVk12RsRangePlan> ranges;
};

struct EpiVk12RsStaticSamplerPlan {
    uint32_t shaderRegister = 0;
    uint32_t registerSpace = 0;
    EpiVk12RsVisibility visibility = EpiVk12RsVisibility::All;
    uint32_t binding = 0;
};

struct EpiVk12RsPlan {
    uint32_t totalPushWords = 0;
    std::vector<EpiVk12VkBindingDesc> set0Bindings;
    std::vector<EpiVk12RsParamPlan> params;
    std::vector<EpiVk12RsStaticSamplerPlan> staticSamplers;

    static bool VisibilityMatches(EpiVk12RsVisibility vis, EpiVk12ShaderStage stage)
    {
        if (vis == EpiVk12RsVisibility::All) return true;
        switch (stage) {
        case EpiVk12ShaderStage::Vertex:   return vis == EpiVk12RsVisibility::Vertex;
        case EpiVk12ShaderStage::Hull:     return vis == EpiVk12RsVisibility::Hull;
        case EpiVk12ShaderStage::Domain:   return vis == EpiVk12RsVisibility::Domain;
        case EpiVk12ShaderStage::Geometry: return vis == EpiVk12RsVisibility::Geometry;
        case EpiVk12ShaderStage::Pixel:    return vis == EpiVk12RsVisibility::Pixel;
        case EpiVk12ShaderStage::Compute:  return vis == EpiVk12RsVisibility::All;
        default:                           return true;
        }
    }

    static bool RegInRange(uint32_t reg, uint32_t base, uint32_t count)
    {
        if (reg < base) return false;
        if (count == EPI_VK12_RS_UNBOUNDED_COUNT) return true;
        return (uint64_t)(reg - base) < (uint64_t)count;
    }

    bool FindCbv(EpiVk12ShaderStage stage, uint32_t space, uint32_t reg, uint32_t rangeSize,
                 bool& outIsPush, uint32_t& outPushWordOffset, uint32_t& outSet, uint32_t& outBinding) const
    {
        // Pass 1: Root constants & root CBV
        for (const auto& p : params) {
            if (!VisibilityMatches(p.visibility, stage)) continue;
            if (p.type == EpiVk12RsParamType::Constants && p.registerSpace == space && p.shaderRegister == reg) {
                outIsPush = true;
                outPushWordOffset = p.pushWordOffset;
                outSet = 0;
                outBinding = 0;
                return true;
            }
            if (p.type == EpiVk12RsParamType::Cbv && p.registerSpace == space && p.shaderRegister == reg) {
                outIsPush = false;
                outPushWordOffset = 0;
                outSet = 0;
                outBinding = p.rootDescBinding;
                return true;
            }
        }
        // Pass 2: Descriptor tables
        for (const auto& p : params) {
            if (p.type != EpiVk12RsParamType::Table || !VisibilityMatches(p.visibility, stage)) continue;
            for (const auto& r : p.ranges) {
                if (r.type != EpiVk12RsRangeType::Cbv || r.registerSpace != space) continue;
                if (!RegInRange(reg, r.baseShaderRegister, r.numDescriptors)) continue;
                const uint32_t delta = reg - r.baseShaderRegister;
                outIsPush = false;
                outPushWordOffset = 0;
                outSet = 0;
                if (rangeSize <= 1u && delta < r.scalarSlots) {
                    outBinding = r.scalarBaseBinding + delta;
                    return true;
                }
                if (r.arrayCount > 0u && delta == 0u) {
                    outBinding = r.arrayBaseBinding;
                    return true;
                }
            }
        }
        return false;
    }

    // subSlot: 0 = image (SAMPLED_IMAGE / STORAGE_IMAGE), 1 = ssbo (STORAGE_BUFFER), 2 = texel (TEXEL_BUFFER)
    bool FindSrvOrUav(bool isUav, EpiVk12ShaderStage stage, uint32_t space, uint32_t reg, uint32_t rangeSize,
                      uint32_t subSlot, uint32_t& outSet, uint32_t& outBinding) const
    {
        const auto rootType = isUav ? EpiVk12RsParamType::Uav : EpiVk12RsParamType::Srv;
        const auto rngType  = isUav ? EpiVk12RsRangeType::Uav : EpiVk12RsRangeType::Srv;
        for (const auto& p : params) {
            if (!VisibilityMatches(p.visibility, stage)) continue;
            if (p.type == rootType && p.registerSpace == space && p.shaderRegister == reg) {
                outSet = 0;
                outBinding = p.rootDescBinding;
                return true;
            }
        }
        for (const auto& p : params) {
            if (p.type != EpiVk12RsParamType::Table || !VisibilityMatches(p.visibility, stage)) continue;
            for (const auto& r : p.ranges) {
                if (r.type != rngType || r.registerSpace != space) continue;
                if (!RegInRange(reg, r.baseShaderRegister, r.numDescriptors)) continue;
                const uint32_t delta = reg - r.baseShaderRegister;
                outSet = 0;
                if (rangeSize <= 1u && delta < r.scalarSlots) {
                    outBinding = r.scalarBaseBinding + delta * 3u + subSlot;
                    return true;
                }
                if (r.arrayCount > 0u && delta == 0u) {
                    outBinding = r.arrayBaseBinding + subSlot;
                    return true;
                }
            }
        }
        return false;
    }

    bool FindSampler(EpiVk12ShaderStage stage, uint32_t space, uint32_t reg, uint32_t rangeSize,
                     uint32_t& outSet, uint32_t& outBinding) const
    {
        for (const auto& s : staticSamplers) {
            if (!VisibilityMatches(s.visibility, stage)) continue;
            if (s.registerSpace == space && s.shaderRegister == reg) {
                outSet = 0;
                outBinding = s.binding;
                return true;
            }
        }
        for (const auto& p : params) {
            if (p.type != EpiVk12RsParamType::Table || !VisibilityMatches(p.visibility, stage)) continue;
            for (const auto& r : p.ranges) {
                if (r.type != EpiVk12RsRangeType::Sampler || r.registerSpace != space) continue;
                if (!RegInRange(reg, r.baseShaderRegister, r.numDescriptors)) continue;
                const uint32_t delta = reg - r.baseShaderRegister;
                outSet = 0;
                if (rangeSize <= 1u && delta < r.scalarSlots) {
                    outBinding = r.scalarBaseBinding + delta;
                    return true;
                }
                if (r.arrayCount > 0u && delta == 0u) {
                    outBinding = r.arrayBaseBinding;
                    return true;
                }
            }
        }
        return false;
    }
    // Count total descriptors required per VkDescriptorType (indexed 0..7) so transient pools size safely.
    void CalcDescriptorTypeCounts(uint32_t outCounts[8]) const
    {
        for (uint32_t i = 0; i < 8u; ++i) outCounts[i] = 0u;
        for (const auto& b : set0Bindings) {
            if (b.vkDescType < 8u) outCounts[b.vkDescType] += b.descriptorCount;
        }
    }
};

static inline uint32_t EpiVk12MaxScalarSlotsForRange(EpiVk12RsRangeType t)
{
    switch (t) {
    case EpiVk12RsRangeType::Cbv:     return EPI_VK12_RS_MAX_SCALAR_SLOTS_CBV;
    case EpiVk12RsRangeType::Sampler: return EPI_VK12_RS_MAX_SCALAR_SLOTS_SAMPLER;
    case EpiVk12RsRangeType::Uav:     return EPI_VK12_RS_MAX_SCALAR_SLOTS_UAV;
    case EpiVk12RsRangeType::Srv:     return EPI_VK12_RS_MAX_SCALAR_SLOTS_SRV;
    default:                          return EPI_VK12_RS_MAX_SCALAR_SLOTS;
    }
}

static inline uint32_t EpiVk12MaxArraySlotsForRange(EpiVk12RsRangeType t)
{
    switch (t) {
    case EpiVk12RsRangeType::Cbv:     return EPI_VK12_RS_MAX_ARRAY_SLOTS_CBV;
    case EpiVk12RsRangeType::Uav:     return EPI_VK12_RS_MAX_ARRAY_SLOTS_UAV;
    case EpiVk12RsRangeType::Sampler: return EPI_VK12_RS_MAX_ARRAY_SLOTS;
    case EpiVk12RsRangeType::Srv:     return EPI_VK12_RS_MAX_ARRAY_SLOTS;
    default:                          return EPI_VK12_RS_MAX_ARRAY_SLOTS;
    }
}

static inline void EpiVk12BuildRootSigPlan(const EpiVk12RsDesc& desc, EpiVk12RsPlan& plan)
{
    plan = {};
    uint32_t nextBinding = 0;

    auto addBinding = [&](uint32_t vkDescType, uint32_t count, int32_t immSamp = -1) -> uint32_t {
        const uint32_t b = nextBinding++;
        plan.set0Bindings.push_back({ b, vkDescType, count, immSamp });
        return b;
    };

    plan.params.resize(desc.params.size());
    for (size_t i = 0; i < desc.params.size(); ++i) {
        const auto& src = desc.params[i];
        auto& dst = plan.params[i];
        dst.type = src.type;
        dst.visibility = src.visibility;
        dst.shaderRegister = src.shaderRegister;
        dst.registerSpace = src.registerSpace;

        switch (src.type) {
        case EpiVk12RsParamType::Constants:
            dst.pushWordOffset = plan.totalPushWords;
            dst.pushWordCount = src.num32BitValues;
            plan.totalPushWords += src.num32BitValues;
            break;
        case EpiVk12RsParamType::Cbv:
            dst.rootDescBinding = addBinding(EPI_VK12_VK_DESC_UNIFORM_BUFFER, 1u);
            break;
        case EpiVk12RsParamType::Srv:
        case EpiVk12RsParamType::Uav:
            dst.rootDescBinding = addBinding(EPI_VK12_VK_DESC_STORAGE_BUFFER, 1u);
            break;
        case EpiVk12RsParamType::Table:
            for (const auto& r : src.ranges) {
                if (r.numDescriptors == 0u) continue;
                EpiVk12RsRangePlan rp = {};
                rp.type = r.type;
                rp.baseShaderRegister = r.baseShaderRegister;
                rp.registerSpace = r.registerSpace;
                rp.numDescriptors = r.numDescriptors;
                rp.tableOffset = r.resolvedOffsetInTable;
                const uint32_t maxArray = EpiVk12MaxArraySlotsForRange(r.type);
                const uint32_t maxScalar = EpiVk12MaxScalarSlotsForRange(r.type);
                rp.arrayCount = (r.numDescriptors == EPI_VK12_RS_UNBOUNDED_COUNT)
                                    ? maxArray
                                    : (std::min)(r.numDescriptors, maxArray);
                rp.scalarSlots = (std::min)(rp.arrayCount, maxScalar);
                rp.hasSeparateArray = (rp.arrayCount > 1u);

                if (r.type == EpiVk12RsRangeType::Cbv || r.type == EpiVk12RsRangeType::Sampler) {
                    const uint32_t dt = (r.type == EpiVk12RsRangeType::Cbv)
                                            ? EPI_VK12_VK_DESC_UNIFORM_BUFFER
                                            : EPI_VK12_VK_DESC_SAMPLER;
                    rp.scalarBaseBinding = nextBinding;
                    for (uint32_t k = 0; k < rp.scalarSlots; ++k) (void)addBinding(dt, 1u);
                    rp.arrayBaseBinding = rp.hasSeparateArray ? addBinding(dt, rp.arrayCount) : rp.scalarBaseBinding;
                } else {
                    const bool isUav = (r.type == EpiVk12RsRangeType::Uav);
                    const uint32_t dtImg   = isUav ? EPI_VK12_VK_DESC_STORAGE_IMAGE : EPI_VK12_VK_DESC_SAMPLED_IMAGE;
                    const uint32_t dtSsbo  = EPI_VK12_VK_DESC_STORAGE_BUFFER;
                    const uint32_t dtTexel = isUav ? EPI_VK12_VK_DESC_STORAGE_TEXEL_BUFFER : EPI_VK12_VK_DESC_UNIFORM_TEXEL_BUFFER;

                    rp.scalarBaseBinding = nextBinding;
                    for (uint32_t k = 0; k < rp.scalarSlots; ++k) {
                        (void)addBinding(dtImg, 1u);
                        (void)addBinding(dtSsbo, 1u);
                        (void)addBinding(dtTexel, 1u);
                    }
                    if (rp.hasSeparateArray) {
                        rp.arrayBaseBinding = nextBinding;
                        (void)addBinding(dtImg, rp.arrayCount);
                        (void)addBinding(dtSsbo, rp.arrayCount);
                        (void)addBinding(dtTexel, rp.arrayCount);
                    } else {
                        rp.arrayBaseBinding = rp.scalarBaseBinding;
                    }
                }
                dst.ranges.push_back(rp);
            }
            break;
        }
    }

    plan.staticSamplers.resize(desc.staticSamplers.size());
    for (size_t i = 0; i < desc.staticSamplers.size(); ++i) {
        const auto& s = desc.staticSamplers[i];
        plan.staticSamplers[i].shaderRegister = s.shaderRegister;
        plan.staticSamplers[i].registerSpace = s.registerSpace;
        plan.staticSamplers[i].visibility = s.visibility;
        plan.staticSamplers[i].binding = addBinding(EPI_VK12_VK_DESC_SAMPLER, 1u, (int32_t)i);
    }
}
