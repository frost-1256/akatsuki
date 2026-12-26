// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - format and DDI state helpers.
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
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d10umddi.h>
#include <d3dkmthk.h>
#pragma warning(pop)

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_WIN32_KHR 1
#include <vulkan/vulkan.h>

#include "../epi_surface.hxx"

// Shared constants with Epinephrine KMD (epi_wddm.hxx) and WARP backend (epiumd_warp.inc).
static const ULONG EPI_VK_INFO_MAGIC   = 0x4D555045u; // 'EPUM'
static const ULONG EPI_VK_ALLOC_MAGIC  = 0x43415045u; // 'EPAC'
static const ULONG EPI_VK_WARP_MAGIC   = 0x52575045u; // 'EPWR'

static const ULONG EPI_VK_ALLOC_PRIMARY = 0x01u;
static const ULONG EPI_VK_ALLOC_SHADOW  = 0x02u;
static const ULONG EPI_VK_ALLOC_STAGING = 0x04u;
static const ULONG EPI_VK_ALLOC_SHARED  = 0x08u;
static const ULONG EPI_VK_ALLOC_CPUVIS  = 0x10u;
static const ULONG EPI_VK_ALLOC_CACHED  = 0x20u;

struct EPI_VK_ADAPTER_INFO {
    ULONG Magic;
    ULONG Version;
    ULONG WddmVersion;
    ULONG VidMemBytes;
};

struct EPI_VK_ALLOC_DESC {
    ULONG Magic;
    ULONG Flags;
    ULONG Width, Height;
    ULONG Pitch;
    D3DDDIFORMAT Format;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    D3DDDI_RATIONAL RefreshRate;
    ULONG SizeBytes;
};
static_assert(sizeof(EPI_VK_ALLOC_DESC) == 40, "EPI_ALLOC_DESC size");

// Matches EPI_WARP_BLOB / EPI_WARP_RES_DESC in epiumd_warp.inc so WARP and epiumd_vk share surfaces cleanly.
struct EPI_VK_WARP_BLOB {
    UINT Dim;
    UINT Width, Height, Depth;
    UINT Format;
    UINT Pitch;
    UINT Bytes;
    UINT ArraySize, MipLevels, Usage, BindFlags, Samples;
    UINT Rest[12];
};
static_assert(sizeof(EPI_VK_WARP_BLOB) == 96, "EPI_WARP_BLOB size");

struct EPI_VK_WARP_RES_DESC {
    ULONG Magic;
    ULONG Bytes;
    EPI_VK_WARP_BLOB Blob;
};

// Private zero-copy Turnip GpuMmu VA import extension (tu_knl.h).
#define VK_STRUCTURE_TYPE_IMPORT_EPINEPHRINE_GPUVA_INFO_EPI ((VkStructureType)1000999001)
struct VkImportEpinephrineGpuVaInfoEPI {
    VkStructureType sType;
    const void* pNext;
    uint64_t gpu_va;
    uint64_t size_bytes;
    void* cpu_ptr;
};

struct EpiVkFormatInfo {
    VkFormat vkFmt;
    UINT blockW;
    UINT blockH;
    UINT blockBytes;
    VkImageAspectFlags aspect;
    VkComponentMapping swizzle;
    bool isA8;
    bool isX8;
    bool isSrgb;
};

static inline EpiVkFormatInfo EpiVkGetFormatInfo(DXGI_FORMAT fmt)
{
    const VkComponentMapping id = {
        VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
        VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY
    };
    const VkComponentMapping x8 = {
        VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
        VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_ONE
    };
    const VkComponentMapping a8 = {
        VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO,
        VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_R
    };
    switch (fmt) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return { VK_FORMAT_B8G8R8A8_UNORM, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return { VK_FORMAT_B8G8R8A8_SRGB, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, true };
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return { VK_FORMAT_B8G8R8A8_UNORM, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, x8, false, true, false };
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return { VK_FORMAT_B8G8R8A8_SRGB, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, x8, false, true, true };
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return { VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return { VK_FORMAT_R8G8B8A8_SRGB, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, true };
    case DXGI_FORMAT_R8G8B8A8_UINT:
        return { VK_FORMAT_R8G8B8A8_UINT, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8G8B8A8_SNORM:
        return { VK_FORMAT_R8G8B8A8_SNORM, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8G8B8A8_SINT:
        return { VK_FORMAT_R8G8B8A8_SINT, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_A8_UNORM:
        return { VK_FORMAT_R8_UNORM, 1, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT, a8, true, false, false };
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_TYPELESS:
        return { VK_FORMAT_R8_UNORM, 1, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8_UINT:
        return { VK_FORMAT_R8_UINT, 1, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8_SNORM:
        return { VK_FORMAT_R8_SNORM, 1, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8_SINT:
        return { VK_FORMAT_R8_SINT, 1, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_TYPELESS:
        return { VK_FORMAT_R8G8_UNORM, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8G8_UINT:
        return { VK_FORMAT_R8G8_UINT, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8G8_SNORM:
        return { VK_FORMAT_R8G8_SNORM, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R8G8_SINT:
        return { VK_FORMAT_R8G8_SINT, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_TYPELESS:
        return { VK_FORMAT_R16_SFLOAT, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16_UNORM:
        return { VK_FORMAT_R16_UNORM, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16_UINT:
        return { VK_FORMAT_R16_UINT, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16_SNORM:
        return { VK_FORMAT_R16_SNORM, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16_SINT:
        return { VK_FORMAT_R16_SINT, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_TYPELESS:
        return { VK_FORMAT_R16G16_SFLOAT, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16_UNORM:
        return { VK_FORMAT_R16G16_UNORM, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16_UINT:
        return { VK_FORMAT_R16G16_UINT, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16_SNORM:
        return { VK_FORMAT_R16G16_SNORM, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16_SINT:
        return { VK_FORMAT_R16G16_SINT, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return { VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16B16A16_UNORM:
        return { VK_FORMAT_R16G16B16A16_UNORM, 1, 1, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16B16A16_UINT:
        return { VK_FORMAT_R16G16B16A16_UINT, 1, 1, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16B16A16_SNORM:
        return { VK_FORMAT_R16G16B16A16_SNORM, 1, 1, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R16G16B16A16_SINT:
        return { VK_FORMAT_R16G16B16A16_SINT, 1, 1, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return { VK_FORMAT_A2B10G10R10_UNORM_PACK32, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R10G10B10A2_UINT:
        return { VK_FORMAT_A2B10G10R10_UINT_PACK32, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R11G11B10_FLOAT:
        return { VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
        return { VK_FORMAT_R32_SFLOAT, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32_UINT:
        return { VK_FORMAT_R32_UINT, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32_SINT:
        return { VK_FORMAT_R32_SINT, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_TYPELESS:
        return { VK_FORMAT_R32G32_SFLOAT, 1, 1, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32_UINT:
        return { VK_FORMAT_R32G32_UINT, 1, 1, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32_SINT:
        return { VK_FORMAT_R32G32_SINT, 1, 1, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_TYPELESS:
        return { VK_FORMAT_R32G32B32_SFLOAT, 1, 1, 12, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32B32_UINT:
        return { VK_FORMAT_R32G32B32_UINT, 1, 1, 12, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32B32_SINT:
        return { VK_FORMAT_R32G32B32_SINT, 1, 1, 12, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return { VK_FORMAT_R32G32B32A32_SFLOAT, 1, 1, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32B32A32_UINT:
        return { VK_FORMAT_R32G32B32A32_UINT, 1, 1, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return { VK_FORMAT_R32G32B32A32_SINT, 1, 1, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_D32_FLOAT:
        return { VK_FORMAT_D32_SFLOAT, 1, 1, 4, VK_IMAGE_ASPECT_DEPTH_BIT, id, false, false, false };
    case DXGI_FORMAT_D16_UNORM:
        return { VK_FORMAT_D16_UNORM, 1, 1, 2, VK_IMAGE_ASPECT_DEPTH_BIT, id, false, false, false };
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        return { VK_FORMAT_D24_UNORM_S8_UINT, 1, 1, 4, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, id, false, false, false };
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
        return { VK_FORMAT_D32_SFLOAT_S8_UINT, 1, 1, 8, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, id, false, false, false };
    case DXGI_FORMAT_B5G6R5_UNORM:
        return { VK_FORMAT_R5G6B5_UNORM_PACK16, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_B5G5R5A1_UNORM:
        return { VK_FORMAT_A1R5G5B5_UNORM_PACK16, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_TYPELESS:
        return { VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 4, 4, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC1_UNORM_SRGB:
        return { VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 4, 4, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, true };
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_TYPELESS:
        return { VK_FORMAT_BC2_UNORM_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC2_UNORM_SRGB:
        return { VK_FORMAT_BC2_SRGB_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, true };
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_TYPELESS:
        return { VK_FORMAT_BC3_UNORM_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC3_UNORM_SRGB:
        return { VK_FORMAT_BC3_SRGB_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, true };
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_TYPELESS:
        return { VK_FORMAT_BC4_UNORM_BLOCK, 4, 4, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC4_SNORM:
        return { VK_FORMAT_BC4_SNORM_BLOCK, 4, 4, 8, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_TYPELESS:
        return { VK_FORMAT_BC5_UNORM_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC5_SNORM:
        return { VK_FORMAT_BC5_SNORM_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_TYPELESS:
        return { VK_FORMAT_BC7_UNORM_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return { VK_FORMAT_BC7_SRGB_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, true };
    default:
        return { VK_FORMAT_UNDEFINED, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    }
}

static inline D3DDDIFORMAT EpiVkDdiFormat(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return D3DDDIFMT_A8R8G8B8;
    case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return D3DDDIFMT_X8R8G8B8;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return D3DDDIFMT_A8B8G8R8;
    case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return D3DDDIFMT_A2B10G10R10;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return D3DDDIFMT_A16B16G16R16F;
    default:
        return D3DDDIFMT_UNKNOWN;
    }
}

static inline VkBlendFactor EpiVkBlendFactor(D3D10_DDI_BLEND b)
{
    switch (b) {
    case D3D10_DDI_BLEND_ZERO:             return VK_BLEND_FACTOR_ZERO;
    case D3D10_DDI_BLEND_ONE:              return VK_BLEND_FACTOR_ONE;
    case D3D10_DDI_BLEND_SRC_COLOR:        return VK_BLEND_FACTOR_SRC_COLOR;
    case D3D10_DDI_BLEND_INV_SRC_COLOR:    return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D10_DDI_BLEND_SRC_ALPHA:        return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3D10_DDI_BLEND_INV_SRC_ALPHA:    return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3D10_DDI_BLEND_DEST_ALPHA:       return VK_BLEND_FACTOR_DST_ALPHA;
    case D3D10_DDI_BLEND_INV_DEST_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3D10_DDI_BLEND_DEST_COLOR:       return VK_BLEND_FACTOR_DST_COLOR;
    case D3D10_DDI_BLEND_INV_DEST_COLOR:   return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3D10_DDI_BLEND_SRC_ALPHASAT:     return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3D10_DDI_BLEND_BLEND_FACTOR:     return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3D10_DDI_BLEND_INVBLEND_FACTOR:  return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case D3D10_DDI_BLEND_SRC1_COLOR:       return VK_BLEND_FACTOR_SRC1_COLOR;
    case D3D10_DDI_BLEND_INV_SRC1_COLOR:   return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case D3D10_DDI_BLEND_SRC1_ALPHA:       return VK_BLEND_FACTOR_SRC1_ALPHA;
    case D3D10_DDI_BLEND_INV_SRC1_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    default:                               return VK_BLEND_FACTOR_ONE;
    }
}

static inline bool EpiVkBlendUsesSrc1(D3D10_DDI_BLEND b)
{
    return b == D3D10_DDI_BLEND_SRC1_COLOR || b == D3D10_DDI_BLEND_INV_SRC1_COLOR ||
           b == D3D10_DDI_BLEND_SRC1_ALPHA || b == D3D10_DDI_BLEND_INV_SRC1_ALPHA;
}

static inline VkBlendOp EpiVkBlendOp(D3D10_DDI_BLEND_OP op)
{
    switch (op) {
    case D3D10_DDI_BLEND_OP_ADD:          return VK_BLEND_OP_ADD;
    case D3D10_DDI_BLEND_OP_SUBTRACT:     return VK_BLEND_OP_SUBTRACT;
    case D3D10_DDI_BLEND_OP_REV_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case D3D10_DDI_BLEND_OP_MIN:          return VK_BLEND_OP_MIN;
    case D3D10_DDI_BLEND_OP_MAX:          return VK_BLEND_OP_MAX;
    default:                              return VK_BLEND_OP_ADD;
    }
}

static inline VkCompareOp EpiVkCompareOp(D3D10_DDI_COMPARISON_FUNC f)
{
    switch (f) {
    case D3D10_DDI_COMPARISON_NEVER:         return VK_COMPARE_OP_NEVER;
    case D3D10_DDI_COMPARISON_LESS:          return VK_COMPARE_OP_LESS;
    case D3D10_DDI_COMPARISON_EQUAL:         return VK_COMPARE_OP_EQUAL;
    case D3D10_DDI_COMPARISON_LESS_EQUAL:    return VK_COMPARE_OP_LESS_OR_EQUAL;
    case D3D10_DDI_COMPARISON_GREATER:       return VK_COMPARE_OP_GREATER;
    case D3D10_DDI_COMPARISON_NOT_EQUAL:     return VK_COMPARE_OP_NOT_EQUAL;
    case D3D10_DDI_COMPARISON_GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case D3D10_DDI_COMPARISON_ALWAYS:        return VK_COMPARE_OP_ALWAYS;
    default:                                 return VK_COMPARE_OP_ALWAYS;
    }
}

static inline VkStencilOp EpiVkStencilOp(D3D10_DDI_STENCIL_OP op)
{
    switch (op) {
    case D3D10_DDI_STENCIL_OP_KEEP:     return VK_STENCIL_OP_KEEP;
    case D3D10_DDI_STENCIL_OP_ZERO:     return VK_STENCIL_OP_ZERO;
    case D3D10_DDI_STENCIL_OP_REPLACE:  return VK_STENCIL_OP_REPLACE;
    case D3D10_DDI_STENCIL_OP_INCR_SAT: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case D3D10_DDI_STENCIL_OP_DECR_SAT: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case D3D10_DDI_STENCIL_OP_INVERT:   return VK_STENCIL_OP_INVERT;
    case D3D10_DDI_STENCIL_OP_INCR:     return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case D3D10_DDI_STENCIL_OP_DECR:     return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default:                            return VK_STENCIL_OP_KEEP;
    }
}

static inline VkSamplerAddressMode EpiVkAddressMode(D3D10_DDI_TEXTURE_ADDRESS_MODE m)
{
    switch (m) {
    case D3D10_DDI_TEXTURE_ADDRESS_WRAP:       return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case D3D10_DDI_TEXTURE_ADDRESS_MIRROR:     return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case D3D10_DDI_TEXTURE_ADDRESS_CLAMP:      return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case D3D10_DDI_TEXTURE_ADDRESS_BORDER:     return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case D3D10_DDI_TEXTURE_ADDRESS_MIRRORONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default:                                   return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

static inline VkPrimitiveTopology EpiVkTopology(D3D10_DDI_PRIMITIVE_TOPOLOGY t)
{
    switch (t) {
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_POINTLIST:     return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST:      return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINESTRIP:     return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    default:                                         return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}
