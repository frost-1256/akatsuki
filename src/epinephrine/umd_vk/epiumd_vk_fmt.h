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
#include "epiumd_vk_util.h"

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
static const ULONG EPI_VK_ALLOC_TRAILER = EPI_ALLOC_TRAILER;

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
    // D3D returns stencil in green, Vulkan in red
    const VkComponentMapping s8 = {
        VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_R,
        VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE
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
    case DXGI_FORMAT_NV12:
        // Y plane is R8_UNORM (W x H); UV plane is stored in EpiVkResBody::nv12UvImg as R8G8_UNORM (W/2 x H/2).
        return { VK_FORMAT_R8_UNORM, 1, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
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
        return { VK_FORMAT_D24_UNORM_S8_UINT, 1, 1, 4, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, id, false, false, false };
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        return { VK_FORMAT_D24_UNORM_S8_UINT, 1, 1, 4, VK_IMAGE_ASPECT_DEPTH_BIT, id, false, false, false };
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        return { VK_FORMAT_D24_UNORM_S8_UINT, 1, 1, 4, VK_IMAGE_ASPECT_STENCIL_BIT, s8, false, false, false };
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
        return { VK_FORMAT_D32_SFLOAT_S8_UINT, 1, 1, 8, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, id, false, false, false };
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        return { VK_FORMAT_D32_SFLOAT_S8_UINT, 1, 1, 8, VK_IMAGE_ASPECT_DEPTH_BIT, id, false, false, false };
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        return { VK_FORMAT_D32_SFLOAT_S8_UINT, 1, 1, 8, VK_IMAGE_ASPECT_STENCIL_BIT, s8, false, false, false };
    case DXGI_FORMAT_B5G6R5_UNORM:
        return { VK_FORMAT_R5G6B5_UNORM_PACK16, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_B5G5R5A1_UNORM:
        return { VK_FORMAT_A1R5G5B5_UNORM_PACK16, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_B4G4R4A4_UNORM:
        return { VK_FORMAT_A4R4G4B4_UNORM_PACK16, 1, 1, 2, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
        return { VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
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
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_TYPELESS:
        return { VK_FORMAT_BC6H_UFLOAT_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC6H_SF16:
        return { VK_FORMAT_BC6H_SFLOAT_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_TYPELESS:
        return { VK_FORMAT_BC7_UNORM_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return { VK_FORMAT_BC7_SRGB_BLOCK, 4, 4, 16, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, true };
    default:
        return { VK_FORMAT_UNDEFINED, 1, 1, 4, VK_IMAGE_ASPECT_COLOR_BIT, id, false, false, false };
    }
}

static inline bool EpiVkIsNv12(DXGI_FORMAT fmt) { return fmt == DXGI_FORMAT_NV12; }

// Names for reading one aspect of a depth buffer. Such a view is never a depth buffer itself.
static inline bool EpiVkIsDepthReadFormat(DXGI_FORMAT f)
{
    return f == DXGI_FORMAT_R24_UNORM_X8_TYPELESS || f == DXGI_FORMAT_X24_TYPELESS_G8_UINT ||
           f == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS || f == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
}

// Format of the image behind a texture. Typeless textures that can be bound as a depth buffer need the depth format.
static inline DXGI_FORMAT EpiVkImageFormat(DXGI_FORMAT f, bool depthStencil)
{
    if (!depthStencil) return f;
    switch (f) {
    case DXGI_FORMAT_R32_TYPELESS:      return DXGI_FORMAT_D32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS:      return DXGI_FORMAT_D16_UNORM;
    case DXGI_FORMAT_R24G8_TYPELESS:    return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    default:                            return f;
    }
}

static inline VkImageCreateFlags EpiVkImageBaseFlags(bool depth, uint32_t blockW)
{
    VkImageCreateFlags flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (!depth && blockW == 1u) flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    return flags;
}

static inline bool EpiVkIsTypelessFormat(DXGI_FORMAT fmt)
{
    switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC4_TYPELESS:
    case DXGI_FORMAT_BC5_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_BC6H_TYPELESS:
    case DXGI_FORMAT_BC7_TYPELESS:
        return true;
    default:
        return false;
    }
}

// Compatible Vulkan view formats for a color typeless DXGI format. Passing an explicit VkImageFormatListCreateInfo
// lets Turnip keep TILE6_3 + UBWC on B8G8R8A8/B8G8R8X8_TYPELESS and TILE6_3 macrotiling on other typeless formats
// instead of falling back to TILE6_LINEAR when fmt_list == nullptr.
static inline uint32_t EpiVkMutableFormatList(DXGI_FORMAT fmt, VkFormat out[6])
{
    switch (fmt) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        out[0] = VK_FORMAT_B8G8R8A8_UNORM;
        out[1] = VK_FORMAT_B8G8R8A8_SRGB;
        return 2u;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        out[0] = VK_FORMAT_R8G8B8A8_UNORM;
        out[1] = VK_FORMAT_R8G8B8A8_SRGB;
        out[2] = VK_FORMAT_R8G8B8A8_UINT;
        out[3] = VK_FORMAT_R8G8B8A8_SNORM;
        out[4] = VK_FORMAT_R8G8B8A8_SINT;
        return 5u;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        out[0] = VK_FORMAT_R16G16B16A16_SFLOAT;
        out[1] = VK_FORMAT_R16G16B16A16_UNORM;
        out[2] = VK_FORMAT_R16G16B16A16_UINT;
        out[3] = VK_FORMAT_R16G16B16A16_SNORM;
        out[4] = VK_FORMAT_R16G16B16A16_SINT;
        return 5u;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        out[0] = VK_FORMAT_R32G32B32A32_SFLOAT;
        out[1] = VK_FORMAT_R32G32B32A32_UINT;
        out[2] = VK_FORMAT_R32G32B32A32_SINT;
        return 3u;
    case DXGI_FORMAT_R32G32B32_TYPELESS:
        out[0] = VK_FORMAT_R32G32B32_SFLOAT;
        out[1] = VK_FORMAT_R32G32B32_UINT;
        out[2] = VK_FORMAT_R32G32B32_SINT;
        return 3u;
    case DXGI_FORMAT_R32G32_TYPELESS:
        out[0] = VK_FORMAT_R32G32_SFLOAT;
        out[1] = VK_FORMAT_R32G32_UINT;
        out[2] = VK_FORMAT_R32G32_SINT;
        return 3u;
    case DXGI_FORMAT_R32_TYPELESS:
        out[0] = VK_FORMAT_R32_SFLOAT;
        out[1] = VK_FORMAT_R32_UINT;
        out[2] = VK_FORMAT_R32_SINT;
        return 3u;
    case DXGI_FORMAT_R16G16_TYPELESS:
        out[0] = VK_FORMAT_R16G16_SFLOAT;
        out[1] = VK_FORMAT_R16G16_UNORM;
        out[2] = VK_FORMAT_R16G16_UINT;
        out[3] = VK_FORMAT_R16G16_SNORM;
        out[4] = VK_FORMAT_R16G16_SINT;
        return 5u;
    case DXGI_FORMAT_R16_TYPELESS:
        out[0] = VK_FORMAT_R16_SFLOAT;
        out[1] = VK_FORMAT_R16_UNORM;
        out[2] = VK_FORMAT_R16_UINT;
        out[3] = VK_FORMAT_R16_SNORM;
        out[4] = VK_FORMAT_R16_SINT;
        return 5u;
    case DXGI_FORMAT_R8G8_TYPELESS:
        out[0] = VK_FORMAT_R8G8_UNORM;
        out[1] = VK_FORMAT_R8G8_UINT;
        out[2] = VK_FORMAT_R8G8_SNORM;
        out[3] = VK_FORMAT_R8G8_SINT;
        return 4u;
    case DXGI_FORMAT_R8_TYPELESS:
        out[0] = VK_FORMAT_R8_UNORM;
        out[1] = VK_FORMAT_R8_UINT;
        out[2] = VK_FORMAT_R8_SNORM;
        out[3] = VK_FORMAT_R8_SINT;
        return 4u;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        out[0] = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        out[1] = VK_FORMAT_A2B10G10R10_UINT_PACK32;
        return 2u;
    case DXGI_FORMAT_BC1_TYPELESS:
        out[0] = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        out[1] = VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC2_TYPELESS:
        out[0] = VK_FORMAT_BC2_UNORM_BLOCK;
        out[1] = VK_FORMAT_BC2_SRGB_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC3_TYPELESS:
        out[0] = VK_FORMAT_BC3_UNORM_BLOCK;
        out[1] = VK_FORMAT_BC3_SRGB_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC4_TYPELESS:
        out[0] = VK_FORMAT_BC4_UNORM_BLOCK;
        out[1] = VK_FORMAT_BC4_SNORM_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC5_TYPELESS:
        out[0] = VK_FORMAT_BC5_UNORM_BLOCK;
        out[1] = VK_FORMAT_BC5_SNORM_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC6H_TYPELESS:
        out[0] = VK_FORMAT_BC6H_UFLOAT_BLOCK;
        out[1] = VK_FORMAT_BC6H_SFLOAT_BLOCK;
        return 2u;
    case DXGI_FORMAT_BC7_TYPELESS:
        out[0] = VK_FORMAT_BC7_UNORM_BLOCK;
        out[1] = VK_FORMAT_BC7_SRGB_BLOCK;
        return 2u;
    default:
        return 0u;
    }
}

// Non-swapped mutable view format list safe for Turnip a6xx TILE6_3 sparse residency images.
// Excludes swapped BGRA/BGRX and 96-bit formats so Turnip never triggers force_linear_tile on SPARSE_RESIDENCY images.
static inline uint32_t EpiVkSparseMutableFormatList(DXGI_FORMAT fmt, VkFormat out[6])
{
    if (fmt == DXGI_FORMAT_B8G8R8A8_TYPELESS || fmt == DXGI_FORMAT_B8G8R8X8_TYPELESS ||
        fmt == DXGI_FORMAT_R32G32B32_TYPELESS) {
        return 0u;
    }
    return EpiVkMutableFormatList(fmt, out);
}

// Whether a DXGI format can be used in a 2D tiled resource (D3DWDDM1_3DDI_FORMAT_SUPPORT_TILED).
// Requires power-of-2 texel/block byte size (64 KiB tile divisibility) and single-plane Turnip TILE6_3 layout.
static inline bool EpiVkFormatSupportsTiled(DXGI_FORMAT fmt)
{
    if (EpiVkIsNv12(fmt)) return false;
    const EpiVkFormatInfo f = EpiVkGetFormatInfo(fmt);
    if (f.vkFmt == VK_FORMAT_UNDEFINED || EpiVkIsTypelessFormat(fmt) || EpiVkIsDepthReadFormat(fmt)) return false;
    if (f.blockBytes != 1u && f.blockBytes != 2u && f.blockBytes != 4u && f.blockBytes != 8u && f.blockBytes != 16u) {
        return false;
    }
    // Exclude 2-plane 64-bit depth/stencil (VK_FORMAT_D32_SFLOAT_S8_UINT has separate depth + stencil planes).
    if (fmt == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) return false;
    return true;
}

// Whether a DXGI format supports Typed UAV Loads (D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS).
static inline bool EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT fmt, VkFormatFeatureFlags imgFeats,
                                                   VkFormatFeatureFlags bufFeats, bool hasReadWithoutFormat)
{
    if (EpiVkIsNv12(fmt)) return false;
    const EpiVkFormatInfo f = EpiVkGetFormatInfo(fmt);
    if (f.vkFmt == VK_FORMAT_UNDEFINED || f.isA8 || f.isSrgb || EpiVkIsTypelessFormat(fmt)) return false;
    if (f.aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) return false;
    const bool hasStorage = ((imgFeats & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0u) ||
                            ((bufFeats & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT) != 0u);
    if (!hasStorage) return false;
    if (hasReadWithoutFormat) return true;
    return fmt == DXGI_FORMAT_R32_FLOAT || fmt == DXGI_FORMAT_R32_UINT || fmt == DXGI_FORMAT_R32_SINT;
}

// Standard 64 KiB 2D tile extent in texels (matching D3D11/D3D12 standard tile shapes & Turnip granularity).
static inline VkExtent3D EpiVkDefaultTileExtent2D(const EpiVkFormatInfo& f, uint32_t sampleCount = 1u)
{
    if (f.blockW > 1u || f.blockH > 1u) {
        // BC1/BC4 (8B per 4x4 block): 512x256 texels; BC2/3/5/6H/7 (16B per 4x4 block): 256x256 texels.
        return f.blockBytes <= 8u ? VkExtent3D{ 512u, 256u, 1u } : VkExtent3D{ 256u, 256u, 1u };
    }
    uint32_t w = 128u, h = 128u;
    switch (f.blockBytes) {
    case 1u:  w = 256u; h = 256u; break;
    case 2u:  w = 256u; h = 128u; break;
    case 4u:  w = 128u; h = 128u; break;
    case 8u:  w = 128u; h =  64u; break;
    case 16u: w =  64u; h =  64u; break;
    default:  w = 128u; h = 128u; break;
    }
    if (sampleCount >= 8u)      { w /= 4u; h /= 2u; }
    else if (sampleCount >= 4u) { w /= 2u; h /= 2u; }
    else if (sampleCount >= 2u) { w /= 2u; }
    return { w ? w : 1u, h ? h : 1u, 1u };
}

// Compile-time check that pure host-testable constants in epiumd_vk_util.h match WDK d3d10umddi.h exactly.
static_assert(EPI_VK_3DPIPELINELEVEL_10_0 == (uint32_t)D3D11DDI_3DPIPELINELEVEL_10_0, "FL 10_0 mismatch");
static_assert(EPI_VK_3DPIPELINELEVEL_10_1 == (uint32_t)D3D11DDI_3DPIPELINELEVEL_10_1, "FL 10_1 mismatch");
static_assert(EPI_VK_3DPIPELINELEVEL_11_0 == (uint32_t)D3D11DDI_3DPIPELINELEVEL_11_0, "FL 11_0 mismatch");
static_assert(EPI_VK_3DPIPELINELEVEL_11_1 == (uint32_t)D3D11_1DDI_3DPIPELINELEVEL_11_1, "FL 11_1 mismatch");
static_assert(EPI_VK_3DPIPELINELEVEL_9_1  == (uint32_t)D3D11_1DDI_3DPIPELINELEVEL_9_1, "FL 9_1 mismatch");
static_assert(EPI_VK_3DPIPELINELEVEL_9_2  == (uint32_t)D3D11_1DDI_3DPIPELINELEVEL_9_2, "FL 9_2 mismatch");
static_assert(EPI_VK_3DPIPELINELEVEL_9_3  == (uint32_t)D3D11_1DDI_3DPIPELINELEVEL_9_3, "FL 9_3 mismatch");
static_assert(EPI_VK_3DPIPELINELEVEL_12_0 == (uint32_t)D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0, "FL 12_0 mismatch");
static_assert(EPI_VK_TILED_TIER_1 == (uint32_t)D3DWDDM1_3DDI_TILED_RESOURCES_TIER_1_SUPPORTED, "Tiled T1 mismatch");
static_assert(EPI_VK_TILED_TIER_2 == (uint32_t)D3DWDDM1_3DDI_TILED_RESOURCES_TIER_2_SUPPORTED, "Tiled T2 mismatch");
static_assert(EPI_VK_SHADER_CAP_COMPUTE_4X == (uint32_t)D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X, "Shader compute4x mismatch");
static_assert(EPI_VK_SHADER_CAP_DEBUGGABLE == (uint32_t)D3D11DDICAPS_SHADER_DEBUGGABLE, "Shader debuggable mismatch");
static_assert(EPI_VK_SHADER_CAP_TYPED_UAV_LOAD_ADDL == (uint32_t)D3D11DDICAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS, "Shader typed UAV load mismatch");
static_assert(EPI_VK_CONSERVATIVE_RAST_NONE == (uint32_t)D3DWDDM2_0DDI_CONSERVATIVE_RASTERIZATION_NOT_SUPPORTED, "Conservative rast mismatch");

// Format of a view. An image with a depth format can only be read with that format, whatever the D3D view is called.
static inline EpiVkFormatInfo EpiVkViewFormat(DXGI_FORMAT view, const EpiVkFormatInfo& image)
{
    EpiVkFormatInfo fi = EpiVkGetFormatInfo(view);
    if (fi.vkFmt == VK_FORMAT_UNDEFINED) return image;
    const VkImageAspectFlags ds = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (image.aspect & ds) {
        fi.vkFmt = image.vkFmt;
        if (!(fi.aspect & ds)) fi.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        fi.aspect &= image.aspect;
    }
    return fi;
}

enum class EpiVkNumeric : uint8_t { Float, Uint, Sint };

static inline EpiVkNumeric EpiVkNumericKind(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        return EpiVkNumeric::Uint;
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32_SINT: case VK_FORMAT_R32G32B32A32_SINT:
        return EpiVkNumeric::Sint;
    default:
        return EpiVkNumeric::Float;
    }
}

static inline bool EpiVkSupportsLogicOp(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_A1R5G5B5_UNORM_PACK16: case VK_FORMAT_A4R4G4B4_UNORM_PACK16:
    case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8B8A8_SNORM:
    case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16B16A16_SNORM:
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32_SINT: case VK_FORMAT_R32G32B32A32_SINT:
        return true;
    default:
        return false;
    }
}

// Channels of the formats that typed buffer UAVs and integer clears can have, from the lowest bit up
enum class EpiVkChannel : uint8_t { None, Raw, Unorm, Snorm, Float };
struct EpiVkTexelLayout { EpiVkChannel kind; uint8_t count; uint8_t bits[4]; };

static inline EpiVkTexelLayout EpiVkGetTexelLayout(VkFormat f)
{
    const auto same = [](EpiVkChannel k, uint8_t n, uint8_t b) { return EpiVkTexelLayout{ k, n, { b, b, b, b } }; };
    switch (f) {
    case VK_FORMAT_R8_UINT:  case VK_FORMAT_R8_SINT:                  return same(EpiVkChannel::Raw, 1, 8);
    case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT:               return same(EpiVkChannel::Raw, 2, 8);
    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT:       return same(EpiVkChannel::Raw, 4, 8);
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:                 return same(EpiVkChannel::Raw, 1, 16);
    case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT:           return same(EpiVkChannel::Raw, 2, 16);
    case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT: return same(EpiVkChannel::Raw, 4, 16);
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R32_SFLOAT: return same(EpiVkChannel::Raw, 1, 32);
    case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32_SFLOAT: return same(EpiVkChannel::Raw, 2, 32);
    case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: case VK_FORMAT_R32G32B32A32_SFLOAT: return same(EpiVkChannel::Raw, 4, 32);
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:                           return { EpiVkChannel::Raw, 4, { 10, 10, 10, 2 } };
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:                          return { EpiVkChannel::Unorm, 4, { 10, 10, 10, 2 } };
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:                           return { EpiVkChannel::Float, 3, { 11, 11, 10, 0 } };
    case VK_FORMAT_R8_UNORM:                                          return same(EpiVkChannel::Unorm, 1, 8);
    case VK_FORMAT_R8G8_UNORM:                                        return same(EpiVkChannel::Unorm, 2, 8);
    case VK_FORMAT_R8G8B8A8_UNORM:                                    return same(EpiVkChannel::Unorm, 4, 8);
    case VK_FORMAT_R16_UNORM:                                         return same(EpiVkChannel::Unorm, 1, 16);
    case VK_FORMAT_R16G16_UNORM:                                      return same(EpiVkChannel::Unorm, 2, 16);
    case VK_FORMAT_R16G16B16A16_UNORM:                                return same(EpiVkChannel::Unorm, 4, 16);
    case VK_FORMAT_R8_SNORM:                                          return same(EpiVkChannel::Snorm, 1, 8);
    case VK_FORMAT_R8G8_SNORM:                                        return same(EpiVkChannel::Snorm, 2, 8);
    case VK_FORMAT_R8G8B8A8_SNORM:                                    return same(EpiVkChannel::Snorm, 4, 8);
    case VK_FORMAT_R16_SNORM:                                         return same(EpiVkChannel::Snorm, 1, 16);
    case VK_FORMAT_R16G16_SNORM:                                      return same(EpiVkChannel::Snorm, 2, 16);
    case VK_FORMAT_R16G16B16A16_SNORM:                                return same(EpiVkChannel::Snorm, 4, 16);
    case VK_FORMAT_R16_SFLOAT:                                        return same(EpiVkChannel::Float, 1, 16);
    case VK_FORMAT_R16G16_SFLOAT:                                     return same(EpiVkChannel::Float, 2, 16);
    case VK_FORMAT_R16G16B16A16_SFLOAT:                               return same(EpiVkChannel::Float, 4, 16);
    default:                                                          return { EpiVkChannel::None, 0, {} };
    }
}

static inline uint32_t EpiVkFloatToUint(float f, uint32_t bits)
{
    if (!(f > 0.0f)) return 0u;   // <= 0 and NaN become 0
    if (bits >= 32u) return f >= 4294967040.0f ? 0xFFFFFFFFu : (uint32_t)f;
    const uint32_t max = (1u << bits) - 1u;
    return f >= (float)max ? max : (uint32_t)f;
}

static inline int32_t EpiVkFloatToSint(float f, uint32_t bits)
{
    if (!(f == f)) return 0;      // NaN becomes 0
    if (bits >= 32u) return f <= -2147483648.0f ? INT32_MIN : f >= 2147483520.0f ? INT32_MAX : (int32_t)f;
    const int32_t minVal = -(int32_t)(1u << (bits - 1u));
    const int32_t maxVal = (int32_t)((1u << (bits - 1u)) - 1u);
    return f <= (float)minVal ? minVal : f >= (float)maxVal ? maxVal : (int32_t)f;
}

// ClearRenderTargetView and ClearView pass floats, also for integer formats. Formats without alpha are read back as 1.
static inline VkClearColorValue EpiVkClearColor(const EpiVkFormatInfo& fi, const FLOAT c[4])
{
    VkClearColorValue v = {};
    const EpiVkTexelLayout l = EpiVkGetTexelLayout(fi.vkFmt);
    switch (EpiVkNumericKind(fi.vkFmt)) {
    case EpiVkNumeric::Uint:
        for (int i = 0; i < 4; ++i) v.uint32[i] = EpiVkFloatToUint(c[i], (uint32_t)i < l.count ? l.bits[i] : 32u);
        break;
    case EpiVkNumeric::Sint:
        for (int i = 0; i < 4; ++i) v.int32[i] = EpiVkFloatToSint(c[i], (uint32_t)i < l.count ? l.bits[i] : 32u);
        break;
    default:
        for (int i = 0; i < 4; ++i) v.float32[i] = c[i];
        if (fi.isA8) v.float32[0] = c[3];
        if (fi.isX8) v.float32[3] = 1.0f;
        break;
    }
    return v;
}

// ClearUnorderedAccessViewUint writes the low bits of each value into the channel, whatever the format is.
static inline VkClearColorValue EpiVkClearUintColor(VkFormat f, const UINT c[4])
{
    VkClearColorValue v = {};
    uint32_t n = 4;
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_B8G8R8A8_UNORM:
        for (uint32_t i = 0; i < n; ++i) v.float32[i] = EpiVkUnorm(c[i], 8);
        break;
    case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8B8A8_SNORM:
        for (uint32_t i = 0; i < n; ++i) v.float32[i] = EpiVkSnorm(c[i], 8);
        break;
    case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16B16A16_UNORM:
        for (uint32_t i = 0; i < n; ++i) v.float32[i] = EpiVkUnorm(c[i], 16);
        break;
    case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16B16A16_SNORM:
        for (uint32_t i = 0; i < n; ++i) v.float32[i] = EpiVkSnorm(c[i], 16);
        break;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        for (uint32_t i = 0; i < 3; ++i) v.float32[i] = EpiVkUnorm(c[i], 10);
        v.float32[3] = EpiVkUnorm(c[3], 2);
        break;
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16B16A16_SFLOAT:
        for (uint32_t i = 0; i < n; ++i) v.float32[i] = EpiVkSmallFloat(c[i], 10, true);
        break;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        v.float32[0] = EpiVkSmallFloat(c[0], 6, false);
        v.float32[1] = EpiVkSmallFloat(c[1], 6, false);
        v.float32[2] = EpiVkSmallFloat(c[2], 5, false);
        break;
    default:
        // Integer channels, and 32-bit floats whose bits are taken as they are
        for (uint32_t i = 0; i < n; ++i) v.uint32[i] = c[i];
        break;
    }
    return v;
}

// Texel with the low bits of each value in its channel. Returns its size in bytes, 0 for formats without a layout.
static inline UINT EpiVkTexelFromUint(VkFormat f, const UINT c[4], uint8_t out[16])
{
    const EpiVkTexelLayout l = EpiVkGetTexelLayout(f);
    uint32_t w[4] = {};
    UINT at = 0;
    for (UINT i = 0; i < l.count; at += l.bits[i], ++i) {
        w[at / 32u] |= (l.bits[i] == 32u ? c[i] : c[i] & ((1u << l.bits[i]) - 1u)) << (at % 32u);
    }
    memcpy(out, w, sizeof(w));
    return at / 8u;
}

static inline UINT EpiVkTexelFromFloat(VkFormat f, const FLOAT c[4], uint8_t out[16])
{
    const EpiVkTexelLayout l = EpiVkGetTexelLayout(f);
    const EpiVkNumeric num = EpiVkNumericKind(f);
    UINT raw[4] = {};
    for (UINT i = 0; i < l.count; ++i) {
        switch (l.kind) {
        case EpiVkChannel::Unorm: raw[i] = EpiVkToUnorm(c[i], l.bits[i]); break;
        case EpiVkChannel::Snorm: raw[i] = EpiVkToSnorm(c[i], l.bits[i]); break;
        case EpiVkChannel::Float: raw[i] = l.bits[i] == 16u ? EpiVkToSmallFloat(c[i], 10, true) : EpiVkToSmallFloat(c[i], l.bits[i] - 5u, false); break;
        case EpiVkChannel::Raw:
            if (num == EpiVkNumeric::Uint) raw[i] = EpiVkFloatToUint(c[i], l.bits[i]);
            else if (num == EpiVkNumeric::Sint) raw[i] = (uint32_t)EpiVkFloatToSint(c[i], l.bits[i]);
            else memcpy(&raw[i], &c[i], 4);
            break;
        default: break;
        }
    }
    return EpiVkTexelFromUint(f, raw, out);
}

// The same memory layout without the sRGB curve
static inline VkFormat EpiVkWithoutSrgb(VkFormat f)
{
    return f == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : f == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : f;
}
static inline VkFormat EpiVkWithSrgb(VkFormat f)
{
    return f == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_R8G8B8A8_SRGB : f == VK_FORMAT_B8G8R8A8_UNORM ? VK_FORMAT_B8G8R8A8_SRGB : f;
}

static const D3DDDIFORMAT EPI_D3DDDIFMT_NV12 =
    static_cast<D3DDDIFORMAT>((UINT)'N' | ((UINT)'V' << 8) | ((UINT)'1' << 16) | ((UINT)'2' << 24));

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
    case DXGI_FORMAT_NV12:
        return EPI_D3DDDIFMT_NV12;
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

// Number of control points per patch, or 0
static inline UINT EpiVkPatchPoints(D3D10_DDI_PRIMITIVE_TOPOLOGY t)
{
    const UINT v = (UINT)t, first = (UINT)D3D11_DDI_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST;
    return (v >= first && v < first + 32u) ? v - first + 1u : 0u;
}

static inline VkPrimitiveTopology EpiVkTopology(D3D10_DDI_PRIMITIVE_TOPOLOGY t)
{
    if (EpiVkPatchPoints(t)) return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    switch (t) {
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_POINTLIST:         return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST:          return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINESTRIP:         return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST:      return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:     return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:      return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:     return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    default:                                             return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

// Index 0xFFFF / 0xFFFFFFFF restarts strips in D3D11, always. Vulkan does not allow it for lists.
static inline bool EpiVkTopologyRestarts(VkPrimitiveTopology t)
{
    return t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
           t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
}

static inline VkLogicOp EpiVkLogicOp(D3D11_1_DDI_LOGIC_OP op)
{
    switch (op) {
    case D3D11_1_DDI_LOGIC_OP_CLEAR:         return VK_LOGIC_OP_CLEAR;
    case D3D11_1_DDI_LOGIC_OP_SET:           return VK_LOGIC_OP_SET;
    case D3D11_1_DDI_LOGIC_OP_COPY:          return VK_LOGIC_OP_COPY;
    case D3D11_1_DDI_LOGIC_OP_COPY_INVERTED: return VK_LOGIC_OP_COPY_INVERTED;
    case D3D11_1_DDI_LOGIC_OP_NOOP:          return VK_LOGIC_OP_NO_OP;
    case D3D11_1_DDI_LOGIC_OP_INVERT:        return VK_LOGIC_OP_INVERT;
    case D3D11_1_DDI_LOGIC_OP_AND:           return VK_LOGIC_OP_AND;
    case D3D11_1_DDI_LOGIC_OP_NAND:          return VK_LOGIC_OP_NAND;
    case D3D11_1_DDI_LOGIC_OP_OR:            return VK_LOGIC_OP_OR;
    case D3D11_1_DDI_LOGIC_OP_NOR:           return VK_LOGIC_OP_NOR;
    case D3D11_1_DDI_LOGIC_OP_XOR:           return VK_LOGIC_OP_XOR;
    case D3D11_1_DDI_LOGIC_OP_EQUIV:         return VK_LOGIC_OP_EQUIVALENT;
    case D3D11_1_DDI_LOGIC_OP_AND_REVERSE:   return VK_LOGIC_OP_AND_REVERSE;
    case D3D11_1_DDI_LOGIC_OP_AND_INVERTED:  return VK_LOGIC_OP_AND_INVERTED;
    case D3D11_1_DDI_LOGIC_OP_OR_REVERSE:    return VK_LOGIC_OP_OR_REVERSE;
    case D3D11_1_DDI_LOGIC_OP_OR_INVERTED:   return VK_LOGIC_OP_OR_INVERTED;
    default:                                 return VK_LOGIC_OP_COPY;
    }
}

// Blend factors for render targets whose memory differs from what D3D shows:
//  - A8 uses R8 images, so the alpha equation runs in colour channel 0, where the shader's red is its alpha.
//  - X8 formats have a real alpha channel, but the destination alpha has to count as 1.
static inline VkBlendFactor EpiVkBlendFactorA8(D3D10_DDI_BLEND b)
{
    switch (b) {
    case D3D10_DDI_BLEND_SRC_ALPHA:       return VK_BLEND_FACTOR_SRC_COLOR;
    case D3D10_DDI_BLEND_INV_SRC_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D10_DDI_BLEND_SRC_ALPHASAT:    return VK_BLEND_FACTOR_ONE;
    case D3D10_DDI_BLEND_BLEND_FACTOR:    return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case D3D10_DDI_BLEND_INVBLEND_FACTOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    case D3D10_DDI_BLEND_DEST_ALPHA:      return VK_BLEND_FACTOR_DST_COLOR;
    case D3D10_DDI_BLEND_INV_DEST_ALPHA:  return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    default:                              return EpiVkBlendFactor(b);
    }
}

static inline VkBlendFactor EpiVkBlendFactorX8(D3D10_DDI_BLEND b)
{
    switch (b) {
    case D3D10_DDI_BLEND_DEST_ALPHA:     return VK_BLEND_FACTOR_ONE;
    case D3D10_DDI_BLEND_INV_DEST_ALPHA: return VK_BLEND_FACTOR_ZERO;
    case D3D10_DDI_BLEND_SRC_ALPHASAT:   return VK_BLEND_FACTOR_ZERO;   // min(As, 1 - Ad); D3D uses it for colours only
    default:                             return EpiVkBlendFactor(b);
    }
}
