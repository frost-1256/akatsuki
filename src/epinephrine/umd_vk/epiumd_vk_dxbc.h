// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - DXBC token stream to SPIR-V compiler (via dxbc-spirv).
#pragma once

#include "epiumd_vk_fmt.h"
#include <vector>

struct EpiVkShaderBinding {
    uint32_t binding;         // Vulkan descriptor binding index in set 0
    uint32_t d3dSlot;         // D3D11 register slot (b#, t#, s#, u#)
    EpiVkBindingKind kind;
    EpiVkStage stage;
};

struct EpiVkCompiledShader {
    std::vector<uint32_t> spirv;
    std::vector<EpiVkShaderBinding> bindings;
    bool writesViewport = false;   // SV_ViewportArrayIndex is an output
    bool hasXfb = false;
};

// One entry of a stream output declaration. A register above 31 leaves a gap in the buffer.
struct EpiVkSoEntry {
    uint32_t stream, slot, reg, mask;
};

// Everything the runtime passes when it creates a shader
struct EpiVkShaderSource {
    EpiVkStage stage = EpiVkStage::Vs;
    std::vector<UINT> code;
    std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2> in, out, patch;

    bool hasSo = false;
    std::vector<EpiVkSoEntry> so;
    uint32_t soStride[4] = {};
    int32_t rasterStream = 0;      // -1: nothing is rasterized
};

// What depends on the rest of the pipeline
struct EpiVkShaderVariant {
    bool dualSource = false;                   // PS: second colour output for blending
    uint8_t a8Mask = 0;                        // PS: render targets with DXGI_FORMAT_A8_UNORM
    const EpiVkShaderSource* hull = nullptr;   // DS: the hull shader in front of it
    const EpiVkShaderSource* so = nullptr;     // VS, DS: stream output without a geometry shader
};

// Properties of the Vulkan device that the generated code depends on
struct EpiVkShaderCaps {
    uint32_t ssboAlign = 4;
    float maxTessFactor = 64.0f;
    bool independentDenorms = false, denormFlush32 = false, denormPreserve32 = false;
    bool rte32 = false, rtz32 = false, szInfNan32 = false;
};

static const uint32_t EPI_VK_SPEC_SAMPLES = 0u;   // specialization constant: samples of the render targets

bool EpiVkCompileShader(const EpiVkShaderSource& src, const EpiVkShaderVariant& variant, const EpiVkShaderCaps& caps,
                        EpiVkCompiledShader* outShader, char* errBuf, size_t errBufSize);

// Compiles a raw DXBC container (e.g. compiled offline with fxc.exe) into SPIR-V using the same binding layout.
bool EpiVkCompileDxbcContainer(EpiVkStage stage, const void* dxbcBytes, size_t dxbcSize, const EpiVkShaderCaps& caps,
                               EpiVkCompiledShader* outShader, char* errBuf, size_t errBufSize);
