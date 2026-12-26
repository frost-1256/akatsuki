// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - DXBC token stream to SPIR-V compiler (via dxbc-spirv).
#pragma once

#include "epiumd_vk_fmt.h"
#include <vector>

enum class EpiVkBindingKind : uint8_t {
    Cbv = 0,
    SrvImage = 1,
    SrvTexelBuffer = 2,
    SrvStorageBuffer = 3,
    Sampler = 4,
};

struct EpiVkShaderBinding {
    uint32_t binding;         // Vulkan descriptor binding index in set 0
    uint32_t d3dSlot;         // D3D11 register slot (b#, t#, s#)
    EpiVkBindingKind kind;
    VkShaderStageFlags stage;
};

struct EpiVkCompiledShader {
    std::vector<uint32_t> spirv;
    std::vector<EpiVkShaderBinding> bindings;
    bool isPixel = false;
    bool dualSource = false;
    bool a8Rtv0 = false;
};

// Binding index assignment in descriptor set 0:
//   VS: CBV 0..13 -> 0..13,   SRV 0..31 -> 16..47,  Sampler 0..15 -> 48..63
//   PS: CBV 0..13 -> 64..77,  SRV 0..31 -> 80..111, Sampler 0..15 -> 112..127
static inline uint32_t EpiVkBindingIndex(bool isPixel, EpiVkBindingKind kind, uint32_t slot)
{
    const uint32_t base = isPixel ? 64u : 0u;
    switch (kind) {
    case EpiVkBindingKind::Cbv:              return base + 0u + (slot & 15u);
    case EpiVkBindingKind::SrvImage:
    case EpiVkBindingKind::SrvTexelBuffer:
    case EpiVkBindingKind::SrvStorageBuffer: return base + 16u + (slot & 31u);
    case EpiVkBindingKind::Sampler:          return base + 48u + (slot & 15u);
    default:                                 return base;
    }
}

// Compiles a D3D10/11 UMD shader token stream + I/O signatures into SPIR-V + binding list.
bool EpiVkCompileDxbcToSpirv(
    const UINT* pCode,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSignatures,
    bool isPixel,
    bool dualSource,
    bool a8Rtv0,
    EpiVkCompiledShader* outShader,
    char* errBuf,
    size_t errBufSize);
