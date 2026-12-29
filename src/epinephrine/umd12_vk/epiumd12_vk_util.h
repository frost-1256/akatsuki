// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD (epiumd12_vk.dll) - pure math, format, layout, handle & config helpers.
// No D3D12 DDI or Vulkan header dependencies so umd12_host_test.cpp can run on the x64 host.
#pragma once

#include "../umd/epi_umd_cfg.hxx"

#include <stdint.h>
#include <stddef.h>
#include <vector>

// ---- Opt-in process filter ----

// umd.cfg [umd] D3d12Apps=: default empty so OS/inbox apps safely stay on WARP until explicitly opted in.
#define EPI_D3D12_APPS_DEFAULT L""

static inline BOOL EpiVk12D3d12AppsAllows(const WCHAR* List, const WCHAR* ExeNameOrPath)
{
    if (!List || !List[0] || !ExeNameOrPath || !ExeNameOrPath[0]) return FALSE;
    return EpiAppListAllows(List, EpiBaseName(ExeNameOrPath));
}

// ---- Alignment & resource layout math ----

static constexpr uint64_t EPI_VK12_RESOURCE_ALIGN        = 65536u; // 64 KiB (D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT)
static constexpr uint64_t EPI_VK12_SMALL_RESOURCE_ALIGN  = 4096u;  // 4 KiB
static constexpr uint32_t EPI_VK12_ROW_PITCH_ALIGN       = 256u;   // D3D12_TEXTURE_DATA_PITCH_ALIGNMENT
static constexpr uint32_t EPI_VK12_PLACEMENT_ALIGN       = 512u;   // D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT

static inline uint64_t EpiVk12AlignUp(uint64_t v, uint64_t align)
{
    if (align <= 1u) return v;
    return (v + align - 1u) / align * align;
}

static inline uint32_t EpiVk12MipDim(uint32_t dim, uint32_t mip)
{
    if (mip >= 32u) return 1u;
    const uint32_t v = dim >> mip;
    return v ? v : 1u;
}

// ---- Format mapping (DXGI_FORMAT numeric values -> VkFormat numeric values) ----
// Uses raw uint32_t codes when included without dxgiformat.h / vulkan.h on the host test,
// and exact enum values matching Windows SDK DXGI_FORMAT and Vulkan VkFormat.

enum EpiVk12AspectBits : uint32_t {
    EPI_VK12_ASPECT_COLOR   = 0x00000001u, // VK_IMAGE_ASPECT_COLOR_BIT
    EPI_VK12_ASPECT_DEPTH   = 0x00000002u, // VK_IMAGE_ASPECT_DEPTH_BIT
    EPI_VK12_ASPECT_STENCIL = 0x00000004u, // VK_IMAGE_ASPECT_STENCIL_BIT
};

struct EpiVk12FormatInfo {
    uint32_t vkFmt;      // VkFormat value (0 == VK_FORMAT_UNDEFINED)
    uint32_t blockW;
    uint32_t blockH;
    uint32_t blockBytes;
    uint32_t aspect;     // EpiVk12AspectBits
    bool isSrgb;
    bool isDepth;
    bool isStencil;
    bool isTypeless;
};

static inline EpiVk12FormatInfo EpiVk12GetFormatInfo(uint32_t dxgiFmt)
{
    // Exact DXGI_FORMAT and VkFormat integer values (verified against dxgiformat.h and vulkan_core.h).
    switch (dxgiFmt) {
    // 32-bit RGBA / BGRA
    case 87:  return { 44,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // B8G8R8A8_UNORM -> VK_FORMAT_B8G8R8A8_UNORM
    case 90:  return { 44,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // B8G8R8A8_TYPELESS
    case 91:  return { 50,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, true,  false, false, false }; // B8G8R8A8_UNORM_SRGB -> VK_FORMAT_B8G8R8A8_SRGB
    case 88:  return { 44,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // B8G8R8X8_UNORM -> VK_FORMAT_B8G8R8A8_UNORM
    case 92:  return { 44,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // B8G8R8X8_TYPELESS
    case 93:  return { 50,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, true,  false, false, false }; // B8G8R8X8_UNORM_SRGB -> VK_FORMAT_B8G8R8A8_SRGB
    case 28:  return { 37,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8G8B8A8_UNORM -> VK_FORMAT_R8G8B8A8_UNORM
    case 27:  return { 37,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R8G8B8A8_TYPELESS
    case 29:  return { 43,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, true,  false, false, false }; // R8G8B8A8_UNORM_SRGB -> VK_FORMAT_R8G8B8A8_SRGB
    case 30:  return { 41,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8G8B8A8_UINT -> VK_FORMAT_R8G8B8A8_UINT
    case 31:  return { 38,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8G8B8A8_SNORM -> VK_FORMAT_R8G8B8A8_SNORM
    case 32:  return { 42,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8G8B8A8_SINT -> VK_FORMAT_R8G8B8A8_SINT

    // 8-bit / 16-bit / 64-bit / 128-bit color
    case 65:  return { 9,   1, 1, 1,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // A8_UNORM -> VK_FORMAT_R8_UNORM
    case 61:  return { 9,   1, 1, 1,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8_UNORM -> VK_FORMAT_R8_UNORM
    case 60:  return { 9,   1, 1, 1,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R8_TYPELESS
    case 62:  return { 13,  1, 1, 1,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8_UINT -> VK_FORMAT_R8_UINT
    case 63:  return { 10,  1, 1, 1,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8_SNORM -> VK_FORMAT_R8_SNORM
    case 64:  return { 14,  1, 1, 1,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8_SINT -> VK_FORMAT_R8_SINT
    case 49:  return { 16,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8G8_UNORM -> VK_FORMAT_R8G8_UNORM
    case 48:  return { 16,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R8G8_TYPELESS
    case 50:  return { 20,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8G8_UINT -> VK_FORMAT_R8G8_UINT
    case 51:  return { 17,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8G8_SNORM -> VK_FORMAT_R8G8_SNORM
    case 52:  return { 21,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R8G8_SINT -> VK_FORMAT_R8G8_SINT
    case 54:  return { 76,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16_FLOAT -> VK_FORMAT_R16_SFLOAT
    case 53:  return { 76,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R16_TYPELESS
    case 56:  return { 70,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16_UNORM -> VK_FORMAT_R16_UNORM
    case 57:  return { 74,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16_UINT -> VK_FORMAT_R16_UINT
    case 58:  return { 71,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16_SNORM -> VK_FORMAT_R16_SNORM
    case 59:  return { 75,  1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16_SINT -> VK_FORMAT_R16_SINT
    case 34:  return { 83,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16_FLOAT -> VK_FORMAT_R16G16_SFLOAT
    case 33:  return { 83,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R16G16_TYPELESS
    case 35:  return { 77,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16_UNORM -> VK_FORMAT_R16G16_UNORM
    case 36:  return { 81,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16_UINT -> VK_FORMAT_R16G16_UINT
    case 37:  return { 78,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16_SNORM -> VK_FORMAT_R16G16_SNORM
    case 38:  return { 82,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16_SINT -> VK_FORMAT_R16G16_SINT
    case 10:  return { 97,  1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16B16A16_FLOAT -> VK_FORMAT_R16G16B16A16_SFLOAT
    case 9:   return { 97,  1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R16G16B16A16_TYPELESS
    case 11:  return { 91,  1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16B16A16_UNORM -> VK_FORMAT_R16G16B16A16_UNORM
    case 12:  return { 95,  1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16B16A16_UINT -> VK_FORMAT_R16G16B16A16_UINT
    case 13:  return { 92,  1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16B16A16_SNORM -> VK_FORMAT_R16G16B16A16_SNORM
    case 14:  return { 96,  1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R16G16B16A16_SINT -> VK_FORMAT_R16G16B16A16_SINT
    case 24:  return { 64,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R10G10B10A2_UNORM -> VK_FORMAT_A2B10G10R10_UNORM_PACK32
    case 23:  return { 64,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R10G10B10A2_TYPELESS
    case 25:  return { 68,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R10G10B10A2_UINT -> VK_FORMAT_A2B10G10R10_UINT_PACK32
    case 26:  return { 122, 1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R11G11B10_FLOAT -> VK_FORMAT_B10G11R11_UFLOAT_PACK32
    case 41:  return { 100, 1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32_FLOAT -> VK_FORMAT_R32_SFLOAT
    case 39:  return { 100, 1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R32_TYPELESS
    case 42:  return { 98,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32_UINT -> VK_FORMAT_R32_UINT
    case 43:  return { 99,  1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32_SINT -> VK_FORMAT_R32_SINT
    case 16:  return { 103, 1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32_FLOAT -> VK_FORMAT_R32G32_SFLOAT
    case 15:  return { 103, 1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R32G32_TYPELESS
    case 17:  return { 101, 1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32_UINT -> VK_FORMAT_R32G32_UINT
    case 18:  return { 102, 1, 1, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32_SINT -> VK_FORMAT_R32G32_SINT
    case 6:   return { 106, 1, 1, 12, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32B32_FLOAT -> VK_FORMAT_R32G32B32_SFLOAT
    case 5:   return { 106, 1, 1, 12, EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R32G32B32_TYPELESS
    case 7:   return { 104, 1, 1, 12, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32B32_UINT -> VK_FORMAT_R32G32B32_UINT
    case 8:   return { 105, 1, 1, 12, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32B32_SINT -> VK_FORMAT_R32G32B32_SINT
    case 2:   return { 109, 1, 1, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32B32A32_FLOAT -> VK_FORMAT_R32G32B32A32_SFLOAT
    case 1:   return { 109, 1, 1, 16, EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // R32G32B32A32_TYPELESS
    case 3:   return { 107, 1, 1, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32B32A32_UINT -> VK_FORMAT_R32G32B32A32_UINT
    case 4:   return { 108, 1, 1, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R32G32B32A32_SINT -> VK_FORMAT_R32G32B32A32_SINT

    // Depth / Stencil
    case 40:  return { 126, 1, 1, 4,  EPI_VK12_ASPECT_DEPTH, false, true, false, false }; // D32_FLOAT -> VK_FORMAT_D32_SFLOAT
    case 55:  return { 124, 1, 1, 2,  EPI_VK12_ASPECT_DEPTH, false, true, false, false }; // D16_UNORM -> VK_FORMAT_D16_UNORM
    case 45:  return { 129, 1, 1, 4,  EPI_VK12_ASPECT_DEPTH | EPI_VK12_ASPECT_STENCIL, false, true, true, false }; // D24_UNORM_S8_UINT
    case 44:  return { 129, 1, 1, 4,  EPI_VK12_ASPECT_DEPTH | EPI_VK12_ASPECT_STENCIL, false, true, true, true  }; // R24G8_TYPELESS
    case 46:  return { 129, 1, 1, 4,  EPI_VK12_ASPECT_DEPTH,   false, true, false, false }; // R24_UNORM_X8_TYPELESS
    case 47:  return { 129, 1, 1, 4,  EPI_VK12_ASPECT_STENCIL, false, false, true, false }; // X24_TYPELESS_G8_UINT
    case 20:  return { 130, 1, 1, 8,  EPI_VK12_ASPECT_DEPTH | EPI_VK12_ASPECT_STENCIL, false, true, true, false }; // D32_FLOAT_S8X24_UINT
    case 19:  return { 130, 1, 1, 8,  EPI_VK12_ASPECT_DEPTH | EPI_VK12_ASPECT_STENCIL, false, true, true, true  }; // R32G8X24_TYPELESS
    case 21:  return { 130, 1, 1, 8,  EPI_VK12_ASPECT_DEPTH,   false, true, false, false }; // R32_FLOAT_X8X24_TYPELESS
    case 22:  return { 130, 1, 1, 8,  EPI_VK12_ASPECT_STENCIL, false, false, true, false }; // X32_TYPELESS_G8X24_UINT

    // Packed 16-bit & shared exp
    case 85:  return { 4,   1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // B5G6R5_UNORM -> VK_FORMAT_R5G6B5_UNORM_PACK16
    case 86:  return { 8,   1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // B5G5R5A1_UNORM -> VK_FORMAT_A1R5G5B5_UNORM_PACK16
    case 115: return { 1,   1, 1, 2,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // B4G4R4A4_UNORM -> VK_FORMAT_A4R4G4B4_UNORM_PACK16
    case 67:  return { 123, 1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // R9G9B9E5_SHAREDEXP -> VK_FORMAT_E5B9G9R9_UFLOAT_PACK32

    // BC1-BC7
    case 71:  return { 133, 4, 4, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC1_UNORM -> VK_FORMAT_BC1_RGBA_UNORM_BLOCK
    case 70:  return { 133, 4, 4, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // BC1_TYPELESS
    case 72:  return { 134, 4, 4, 8,  EPI_VK12_ASPECT_COLOR, true,  false, false, false }; // BC1_UNORM_SRGB
    case 74:  return { 135, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC2_UNORM
    case 73:  return { 135, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // BC2_TYPELESS
    case 75:  return { 136, 4, 4, 16, EPI_VK12_ASPECT_COLOR, true,  false, false, false }; // BC2_UNORM_SRGB
    case 77:  return { 137, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC3_UNORM
    case 76:  return { 137, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // BC3_TYPELESS
    case 78:  return { 138, 4, 4, 16, EPI_VK12_ASPECT_COLOR, true,  false, false, false }; // BC3_UNORM_SRGB
    case 80:  return { 139, 4, 4, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC4_UNORM
    case 79:  return { 139, 4, 4, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // BC4_TYPELESS
    case 81:  return { 140, 4, 4, 8,  EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC4_SNORM
    case 83:  return { 141, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC5_UNORM
    case 82:  return { 141, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // BC5_TYPELESS
    case 84:  return { 142, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC5_SNORM
    case 95:  return { 143, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC6H_UF16
    case 94:  return { 143, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // BC6H_TYPELESS
    case 96:  return { 144, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC6H_SF16
    case 98:  return { 145, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, false }; // BC7_UNORM
    case 97:  return { 145, 4, 4, 16, EPI_VK12_ASPECT_COLOR, false, false, false, true  }; // BC7_TYPELESS
    case 99:  return { 146, 4, 4, 16, EPI_VK12_ASPECT_COLOR, true,  false, false, false }; // BC7_UNORM_SRGB
    default:  return { 0,   1, 1, 4,  EPI_VK12_ASPECT_COLOR, false, false, false, false };
    }
}

// ---- Subresource & allocation footprint math ----

struct EpiVk12SubresourceLayout {
    uint64_t offset;
    uint64_t rowStride;
    uint64_t depthStride;
    uint64_t sizeBytes;
    uint32_t mipWidth;
    uint32_t mipHeight;
    uint32_t mipDepth;
    uint32_t numRows;
};

static inline EpiVk12SubresourceLayout EpiVk12CalcSubresourceLayout(
    uint32_t width, uint32_t height, uint32_t depth,
    uint32_t mipLevels, uint32_t arraySize,
    uint32_t dxgiFmt, bool is3D, uint32_t subresource)
{
    const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo(dxgiFmt);
    const uint32_t mips = mipLevels ? mipLevels : 1u;
    const uint32_t layers = is3D ? 1u : (arraySize ? arraySize : 1u);
    const uint32_t mip = subresource % mips;
    const uint32_t layer = (subresource / mips) % layers;

    auto mipSize = [&](uint32_t m, uint64_t* outRowStride, uint64_t* outDepthStride, uint32_t* outRows) -> uint64_t {
        const uint32_t mw = EpiVk12MipDim(width, m);
        const uint32_t mh = EpiVk12MipDim(height, m);
        const uint32_t md = is3D ? EpiVk12MipDim(depth, m) : 1u;
        const uint32_t bx = (mw + fi.blockW - 1u) / fi.blockW;
        const uint32_t by = (mh + fi.blockH - 1u) / fi.blockH;
        const uint64_t rowBytes = (uint64_t)bx * fi.blockBytes;
        const uint64_t rowStride = EpiVk12AlignUp(rowBytes, EPI_VK12_ROW_PITCH_ALIGN);
        const uint64_t depthStride = rowStride * by;
        if (outRowStride) *outRowStride = rowStride;
        if (outDepthStride) *outDepthStride = depthStride;
        if (outRows) *outRows = by;
        return depthStride * md;
    };

    uint64_t layerBytes = 0;
    uint64_t mipOffset = 0;
    for (uint32_t m = 0; m < mips; ++m) {
        if (m == mip) mipOffset = layerBytes;
        layerBytes += EpiVk12AlignUp(mipSize(m, nullptr, nullptr, nullptr), EPI_VK12_PLACEMENT_ALIGN);
    }

    EpiVk12SubresourceLayout out = {};
    out.mipWidth = EpiVk12MipDim(width, mip);
    out.mipHeight = EpiVk12MipDim(height, mip);
    out.mipDepth = is3D ? EpiVk12MipDim(depth, mip) : 1u;
    out.sizeBytes = mipSize(mip, &out.rowStride, &out.depthStride, &out.numRows);
    out.offset = layerBytes * layer + mipOffset;
    return out;
}

static inline uint64_t EpiVk12CalcResourceTotalBytes(
    bool isBuffer, uint64_t width, uint32_t height, uint32_t depthOrArray,
    uint32_t mipLevels, uint32_t dxgiFmt, bool is3D, uint32_t alignment)
{
    const uint64_t align = alignment ? (uint64_t)alignment : EPI_VK12_RESOURCE_ALIGN;
    if (isBuffer) {
        return EpiVk12AlignUp(width ? width : 1u, align);
    }
    const uint32_t mips = mipLevels ? mipLevels : 1u;
    const uint32_t layers = is3D ? 1u : (depthOrArray ? depthOrArray : 1u);
    const uint32_t depth = is3D ? (depthOrArray ? depthOrArray : 1u) : 1u;
    const uint32_t lastSub = mips * layers - 1u;
    const EpiVk12SubresourceLayout last = EpiVk12CalcSubresourceLayout(
        (uint32_t)width, height ? height : 1u, depth, mips, layers, dxgiFmt, is3D, lastSub);
    return EpiVk12AlignUp(last.offset + last.sizeBytes, align);
}

// ---- Descriptor handle encoding / decoding ----
// Every descriptor heap stores a flat array of fixed-size `EpiVk12Descriptor` slots (64 bytes each).
// CPU handle = uintptr_t(&heap->slots[index])
// GPU handle = uint64_t(heapBaseGpuToken | (index * EPI_VK12_DESCRIPTOR_STRIDE))
// Keeping GPU handles aligned to the same 64-byte stride allows D3D12 apps to offset GPU handles by
// `index * GetDescriptorHandleIncrementSize(type)` just like CPU handles!

static constexpr uint32_t EPI_VK12_DESCRIPTOR_STRIDE = 64u;
static constexpr uint64_t EPI_VK12_GPU_HANDLE_HEAP_SHIFT = 32u;
static constexpr uint64_t EPI_VK12_GPU_HANDLE_OFFSET_MASK = 0xFFFFFFFFULL;

static inline uintptr_t EpiVk12EncodeCpuHandle(uintptr_t heapSlotsBase, uint32_t index)
{
    return heapSlotsBase + (uintptr_t)index * EPI_VK12_DESCRIPTOR_STRIDE;
}

static inline bool EpiVk12DecodeCpuHandle(uintptr_t cpuHandle, uintptr_t heapSlotsBase, uint32_t numDescriptors, uint32_t* outIndex)
{
    if (cpuHandle < heapSlotsBase) return false;
    const uintptr_t diff = cpuHandle - heapSlotsBase;
    if ((diff % EPI_VK12_DESCRIPTOR_STRIDE) != 0) return false;
    const uint64_t idx = (uint64_t)(diff / EPI_VK12_DESCRIPTOR_STRIDE);
    if (idx >= numDescriptors) return false;
    if (outIndex) *outIndex = (uint32_t)idx;
    return true;
}

static inline uint64_t EpiVk12EncodeGpuHandle(uint32_t heapId, uint32_t index)
{
    return ((uint64_t)(heapId & 0x7FFFFFFFu) << EPI_VK12_GPU_HANDLE_HEAP_SHIFT) |
           ((uint64_t)index * EPI_VK12_DESCRIPTOR_STRIDE);
}

static inline bool EpiVk12DecodeGpuHandle(uint64_t gpuHandle, uint32_t* outHeapId, uint32_t* outIndex)
{
    const uint32_t heapId = (uint32_t)(gpuHandle >> EPI_VK12_GPU_HANDLE_HEAP_SHIFT);
    const uint64_t byteOff = gpuHandle & EPI_VK12_GPU_HANDLE_OFFSET_MASK;
    if (heapId == 0u || (byteOff % EPI_VK12_DESCRIPTOR_STRIDE) != 0) return false;
    if (outHeapId) *outHeapId = heapId;
    if (outIndex) *outIndex = (uint32_t)(byteOff / EPI_VK12_DESCRIPTOR_STRIDE);
    return true;
}

// ---- D3D12 resource state -> Vulkan Sync2 stage/access flags (raw uint64_t for host testability) ----

struct EpiVk12Sync2State {
    uint64_t stageMask;   // VkPipelineStageFlags2
    uint64_t accessMask;  // VkAccessFlags2
    uint32_t imageLayout; // VkImageLayout (we keep images in VK_IMAGE_LAYOUT_GENERAL = 1)
};

// Matches Vulkan 1.3 VK_PIPELINE_STAGE_2_* and VK_ACCESS_2_* constants.
static inline EpiVk12Sync2State EpiVk12StateToSync2(uint32_t d3d12State)
{
    constexpr uint64_t STAGE_ALL_COMMANDS       = 0x00010000ULL;
    constexpr uint64_t STAGE_VERTEX_INPUT       = 0x00000004ULL;
    constexpr uint64_t STAGE_VERTEX_SHADER      = 0x00000008ULL;
    constexpr uint64_t STAGE_FRAGMENT_SHADER    = 0x00000080ULL;
    constexpr uint64_t STAGE_EARLY_LATE_Z       = 0x00000100ULL | 0x00000200ULL;
    constexpr uint64_t STAGE_COLOR_ATTACH       = 0x00000400ULL;
    constexpr uint64_t STAGE_COMPUTE_SHADER     = 0x00000800ULL;
    constexpr uint64_t STAGE_TRANSFER           = 0x00001000ULL;
    constexpr uint64_t STAGE_DRAW_INDIRECT      = 0x00000002ULL;

    constexpr uint64_t ACCESS_INDIRECT_READ     = 0x00000001ULL;
    constexpr uint64_t ACCESS_INDEX_READ        = 0x00000002ULL;
    constexpr uint64_t ACCESS_VERTEX_READ       = 0x00000004ULL;
    constexpr uint64_t ACCESS_UNIFORM_READ      = 0x00000008ULL;
    constexpr uint64_t ACCESS_SHADER_READ       = 0x00000020ULL;
    constexpr uint64_t ACCESS_SHADER_WRITE      = 0x00000040ULL;
    constexpr uint64_t ACCESS_COLOR_READ        = 0x00000080ULL;
    constexpr uint64_t ACCESS_COLOR_WRITE       = 0x00000100ULL;
    constexpr uint64_t ACCESS_DS_READ           = 0x00000200ULL;
    constexpr uint64_t ACCESS_DS_WRITE          = 0x00000400ULL;
    constexpr uint64_t ACCESS_TRANSFER_READ     = 0x00000800ULL;
    constexpr uint64_t ACCESS_TRANSFER_WRITE    = 0x00001000ULL;
    constexpr uint64_t ACCESS_MEMORY_READ       = 0x00008000ULL;
    constexpr uint64_t ACCESS_MEMORY_WRITE      = 0x00010000ULL;

    EpiVk12Sync2State s = { 0, 0, 1u /* VK_IMAGE_LAYOUT_GENERAL */ };
    if (d3d12State == 0u) {
        s.stageMask = STAGE_ALL_COMMANDS;
        s.accessMask = ACCESS_MEMORY_READ | ACCESS_MEMORY_WRITE;
        return s;
    }
    if (d3d12State & 0x0001u) { s.stageMask |= STAGE_VERTEX_INPUT | STAGE_VERTEX_SHADER | STAGE_FRAGMENT_SHADER | STAGE_COMPUTE_SHADER; s.accessMask |= ACCESS_VERTEX_READ | ACCESS_UNIFORM_READ; }
    if (d3d12State & 0x0002u) { s.stageMask |= STAGE_VERTEX_INPUT; s.accessMask |= ACCESS_INDEX_READ; }
    if (d3d12State & 0x0004u) { s.stageMask |= STAGE_COLOR_ATTACH; s.accessMask |= ACCESS_COLOR_READ | ACCESS_COLOR_WRITE; }
    if (d3d12State & 0x0008u) { s.stageMask |= STAGE_VERTEX_SHADER | STAGE_FRAGMENT_SHADER | STAGE_COMPUTE_SHADER; s.accessMask |= ACCESS_SHADER_READ | ACCESS_SHADER_WRITE; }
    if (d3d12State & 0x0010u) { s.stageMask |= STAGE_EARLY_LATE_Z; s.accessMask |= ACCESS_DS_READ | ACCESS_DS_WRITE; }
    if (d3d12State & 0x0020u) { s.stageMask |= STAGE_EARLY_LATE_Z; s.accessMask |= ACCESS_DS_READ; }
    if (d3d12State & 0x0040u) { s.stageMask |= STAGE_VERTEX_SHADER | STAGE_COMPUTE_SHADER; s.accessMask |= ACCESS_SHADER_READ; }
    if (d3d12State & 0x0080u) { s.stageMask |= STAGE_FRAGMENT_SHADER; s.accessMask |= ACCESS_SHADER_READ; }
    if (d3d12State & 0x0200u) { s.stageMask |= STAGE_DRAW_INDIRECT; s.accessMask |= ACCESS_INDIRECT_READ; }
    if (d3d12State & 0x0400u) { s.stageMask |= STAGE_TRANSFER; s.accessMask |= ACCESS_TRANSFER_WRITE; }
    if (d3d12State & 0x0800u) { s.stageMask |= STAGE_TRANSFER; s.accessMask |= ACCESS_TRANSFER_READ; }
    if (d3d12State & 0x1000u) { s.stageMask |= STAGE_TRANSFER; s.accessMask |= ACCESS_TRANSFER_WRITE; }
    if (d3d12State & 0x2000u) { s.stageMask |= STAGE_TRANSFER; s.accessMask |= ACCESS_TRANSFER_READ; }
    if (s.stageMask == 0u) {
        s.stageMask = STAGE_ALL_COMMANDS;
        s.accessMask = ACCESS_MEMORY_READ | ACCESS_MEMORY_WRITE;
    }
    return s;
}

// ---- CommandSignature parsing & validation (pure C++, host-testable) ----

enum class EpiVk12IndirectOp : uint8_t {
    None        = 0,
    Draw        = 1,
    DrawIndexed = 2,
    Dispatch    = 3,
};

// Matches D3D12DDI_INDIRECT_ARGUMENT_TYPE numeric values from d3d12umddi.h.
enum EpiVk12IndirectArgType : uint32_t {
    EPI_VK12_INDIRECT_DRAW                = 0u,
    EPI_VK12_INDIRECT_DRAW_INDEXED        = 1u,
    EPI_VK12_INDIRECT_DISPATCH            = 2u,
    EPI_VK12_INDIRECT_VERTEX_BUFFER_VIEW  = 3u,
    EPI_VK12_INDIRECT_INDEX_BUFFER_VIEW   = 4u,
    EPI_VK12_INDIRECT_CONSTANT            = 5u,
    EPI_VK12_INDIRECT_CBV                 = 6u,
    EPI_VK12_INDIRECT_SRV                 = 7u,
    EPI_VK12_INDIRECT_UAV                 = 8u,
};

struct EpiVk12IndirectArgInput {
    uint32_t type;
    uint32_t num32BitValues; // used only when type == EPI_VK12_INDIRECT_CONSTANT
};

struct EpiVk12CmdSigLayout {
    uint32_t          byteStride = 0;
    uint32_t          packedBytes = 0;
    EpiVk12IndirectOp actionOp = EpiVk12IndirectOp::None;
    uint32_t          actionOffset = 0;
    bool              hasStateChanges = false;
    bool              valid = false;
};

static inline uint32_t EpiVk12IndirectArgByteSize(uint32_t argType, uint32_t num32BitValues)
{
    switch (argType) {
    case EPI_VK12_INDIRECT_DRAW:               return 16u; // 4 x uint32
    case EPI_VK12_INDIRECT_DRAW_INDEXED:       return 20u; // 5 x uint32
    case EPI_VK12_INDIRECT_DISPATCH:           return 12u; // 3 x uint32
    case EPI_VK12_INDIRECT_VERTEX_BUFFER_VIEW: return 16u; // uint64 va + uint32 size + uint32 stride
    case EPI_VK12_INDIRECT_INDEX_BUFFER_VIEW:  return 16u; // uint64 va + uint32 size + uint32 format
    case EPI_VK12_INDIRECT_CONSTANT:           return (num32BitValues > 0u && num32BitValues <= 64u) ? (num32BitValues * 4u) : 0u;
    case EPI_VK12_INDIRECT_CBV:
    case EPI_VK12_INDIRECT_SRV:
    case EPI_VK12_INDIRECT_UAV:                return 8u;  // uint64 gpuVa
    default:                                   return 0u;
    }
}

static inline bool EpiVk12ParseCommandSignature(
    uint32_t byteStride,
    const EpiVk12IndirectArgInput* args,
    uint32_t numArgs,
    bool hasRootSig,
    EpiVk12CmdSigLayout& out)
{
    out = {};
    if (!args || numArgs == 0u || numArgs > 64u || byteStride == 0u || (byteStride & 3u) != 0u) {
        return false;
    }

    uint32_t offset = 0u;
    bool needsRootSig = false;
    for (uint32_t i = 0; i < numArgs; ++i) {
        const uint32_t sz = EpiVk12IndirectArgByteSize(args[i].type, args[i].num32BitValues);
        if (sz == 0u) return false;
        const bool isLast = (i + 1u == numArgs);

        EpiVk12IndirectOp op = EpiVk12IndirectOp::None;
        if (args[i].type == EPI_VK12_INDIRECT_DRAW) op = EpiVk12IndirectOp::Draw;
        else if (args[i].type == EPI_VK12_INDIRECT_DRAW_INDEXED) op = EpiVk12IndirectOp::DrawIndexed;
        else if (args[i].type == EPI_VK12_INDIRECT_DISPATCH) op = EpiVk12IndirectOp::Dispatch;

        if (op != EpiVk12IndirectOp::None) {
            if (!isLast || out.actionOp != EpiVk12IndirectOp::None) return false;
            out.actionOp = op;
            out.actionOffset = offset;
        } else {
            if (isLast) return false; // terminal action must be last
            out.hasStateChanges = true;
            if (args[i].type == EPI_VK12_INDIRECT_CONSTANT ||
                args[i].type == EPI_VK12_INDIRECT_CBV ||
                args[i].type == EPI_VK12_INDIRECT_SRV ||
                args[i].type == EPI_VK12_INDIRECT_UAV) {
                needsRootSig = true;
            }
        }

        if (offset > 0xFFFFFFFFu - sz) return false;
        offset += sz;
    }

    if (out.actionOp == EpiVk12IndirectOp::None) return false;
    if (offset > byteStride) return false;
    if (needsRootSig && !hasRootSig) return false;

    out.byteStride = byteStride;
    out.packedBytes = offset;
    out.valid = true;
    return true;
}

// ---- QueryHeap type / result stride / range validation (pure C++, host-testable) ----

static constexpr uint32_t EPI_VK12_VK_QUERY_TYPE_OCCLUSION           = 0u; // VK_QUERY_TYPE_OCCLUSION
static constexpr uint32_t EPI_VK12_VK_QUERY_TYPE_PIPELINE_STATISTICS = 1u; // VK_QUERY_TYPE_PIPELINE_STATISTICS
static constexpr uint32_t EPI_VK12_VK_QUERY_TYPE_TIMESTAMP           = 2u; // VK_QUERY_TYPE_TIMESTAMP
static constexpr uint32_t EPI_VK12_VK_QUERY_TYPE_UNSUPPORTED         = 0xFFFFFFFFu;

// Maps D3D12DDI_QUERY_HEAP_TYPE numeric value -> VkQueryType numeric value.
static inline uint32_t EpiVk12QueryHeapTypeToVk(uint32_t d3dHeapType)
{
    switch (d3dHeapType) {
    case 0u: return EPI_VK12_VK_QUERY_TYPE_OCCLUSION;           // D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION
    case 1u: return EPI_VK12_VK_QUERY_TYPE_TIMESTAMP;           // D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP
    case 2u: return EPI_VK12_VK_QUERY_TYPE_PIPELINE_STATISTICS; // D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS
    case 5u: return EPI_VK12_VK_QUERY_TYPE_TIMESTAMP;           // D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP
    default: return EPI_VK12_VK_QUERY_TYPE_UNSUPPORTED;
    }
}

// Maps D3D12DDI_QUERY_TYPE numeric value -> resolved result stride in bytes.
static inline uint32_t EpiVk12QueryResultStride(uint32_t d3dQueryType)
{
    switch (d3dQueryType) {
    case 0u: // D3D12DDI_QUERY_TYPE_OCCLUSION
    case 1u: // D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION
    case 2u: // D3D12DDI_QUERY_TYPE_TIMESTAMP
        return 8u;
    case 3u: // D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS (11 x UINT64)
        return 88u;
    case 4u: // D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0
    case 5u: // STREAM1
    case 6u: // STREAM2
    case 7u: // STREAM3
        return 16u;
    default:
        return 0u;
    }
}

static inline bool EpiVk12ValidateQueryRange(uint32_t heapCount, uint32_t startElement, uint32_t elementCount)
{
    if (heapCount == 0u || elementCount == 0u) return false;
    if (startElement >= heapCount) return false;
    return elementCount <= (heapCount - startElement);
}

// ---- Feature Level 12_0 capability negotiation & graceful fallback (pure C++, host-testable) ----

// Matches D3D12DDI_3DPIPELINELEVEL numeric values from d3d12umddi.h.
static constexpr uint32_t EPI_VK12_3DPIPELINELEVEL_11_0 = 10u;
static constexpr uint32_t EPI_VK12_3DPIPELINELEVEL_11_1 = 11u;
static constexpr uint32_t EPI_VK12_3DPIPELINELEVEL_12_0 = 12u;

// Matches D3D12DDI_RESOURCE_BINDING_TIER and D3D12DDI_TILED_RESOURCES_TIER numeric values.
static constexpr uint32_t EPI_VK12_RESOURCE_BINDING_TIER_1 = 1u;
static constexpr uint32_t EPI_VK12_RESOURCE_BINDING_TIER_2 = 2u;
static constexpr uint32_t EPI_VK12_TILED_RESOURCES_TIER_NOT_SUPPORTED = 0u;
static constexpr uint32_t EPI_VK12_TILED_RESOURCES_TIER_2 = 2u;

// Tier 2 Resource Binding hardware thresholds per D3D12 specification.
static constexpr uint32_t EPI_VK12_TIER2_MIN_CBVS_PER_STAGE     = 14u;
static constexpr uint32_t EPI_VK12_TIER2_MIN_SRVS_PER_STAGE     = 128u;
static constexpr uint32_t EPI_VK12_TIER2_MIN_UAVS_ALL_STAGES    = 64u;
static constexpr uint32_t EPI_VK12_TIER2_MIN_SAMPLERS_PER_STAGE = 16u;

struct EpiVk12VkProbeCaps {
    bool gpuUsable = false;
    bool hasLogicOp = false;
    bool hasVertexPipelineStoresAndAtomics = false;
    bool hasStorageImageReadWithoutFormat = false;
    bool hasStorageImageWriteWithoutFormat = false;
    bool hasDescriptorIndexing = false;
    bool hasDescriptorPartiallyBound = false;
    bool hasNullDescriptor = false;
    bool hasRobustBufferAccess = false;
    bool hasSamplerFilterMinmax = false;
    bool hasShaderResourceResidency = false;
    bool hasShaderResourceMinLod = false;
    bool hasSparseBinding = false;
    bool hasSparseResidencyBuffer = false;
    bool hasSparseResidencyImage2DFeature = false; // Raw VkPhysicalDeviceFeatures.sparseResidencyImage2D
    bool hasSparseResidencyImage2DProbed = false;  // Live 2D sparse image probe succeeded (e.g. Turnip A642L)
    bool hasSparseResidencyAliased = false;
    bool hasSparseQueue = false;
    bool hasInt64 = false;
    uint32_t maxPerStageUniformBuffers = 0u;
    uint32_t maxPerStageSampledImages = 0u;
    uint32_t maxPerStageStorageBuffers = 0u;
    uint32_t maxPerStageStorageImages = 0u;
    uint32_t maxPerStageSamplers = 0u;

    bool HasSparseImage2D() const
    {
        return hasSparseResidencyImage2DFeature || hasSparseResidencyImage2DProbed;
    }
};

struct EpiVk12D3d12Caps {
    uint32_t pipelineLevel = EPI_VK12_3DPIPELINELEVEL_11_0;
    uint32_t resourceBindingTier = EPI_VK12_RESOURCE_BINDING_TIER_1;
    uint32_t tiledResourcesTier = EPI_VK12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
    bool outputMergerLogicOp = false;
    bool typedUavLoadAdditionalFormats = false;
    bool int64Ops = false;
};

static inline EpiVk12D3d12Caps EpiVk12ComputeD3d12Caps(const EpiVk12VkProbeCaps& vk)
{
    EpiVk12D3d12Caps out = {};
    if (!vk.gpuUsable) return out;

    out.outputMergerLogicOp = vk.hasLogicOp;
    out.typedUavLoadAdditionalFormats = vk.hasStorageImageReadWithoutFormat;
    out.int64Ops = vk.hasInt64;

    const bool bindingTier2Ok =
        vk.maxPerStageUniformBuffers >= EPI_VK12_TIER2_MIN_CBVS_PER_STAGE &&
        vk.maxPerStageSampledImages  >= EPI_VK12_TIER2_MIN_SRVS_PER_STAGE &&
        vk.maxPerStageStorageBuffers >= EPI_VK12_TIER2_MIN_UAVS_ALL_STAGES &&
        vk.maxPerStageStorageImages  >= EPI_VK12_TIER2_MIN_UAVS_ALL_STAGES &&
        vk.maxPerStageSamplers       >= EPI_VK12_TIER2_MIN_SAMPLERS_PER_STAGE &&
        (vk.hasDescriptorPartiallyBound || vk.hasNullDescriptor);
    out.resourceBindingTier = bindingTier2Ok ? EPI_VK12_RESOURCE_BINDING_TIER_2 : EPI_VK12_RESOURCE_BINDING_TIER_1;

    const bool tiledTier2Ok =
        vk.hasSparseBinding &&
        vk.hasSparseResidencyBuffer &&
        vk.HasSparseImage2D() &&
        vk.hasSparseResidencyAliased &&
        vk.hasSparseQueue &&
        vk.hasSamplerFilterMinmax &&
        vk.hasShaderResourceResidency &&
        vk.hasShaderResourceMinLod;
    out.tiledResourcesTier = tiledTier2Ok ? EPI_VK12_TILED_RESOURCES_TIER_2 : EPI_VK12_TILED_RESOURCES_TIER_NOT_SUPPORTED;

    // D3D12 Feature Level 12_0 mandates: OutputMergerLogicOp, VertexPipelineStoresAndAtomics (64 UAVs),
    // ResourceBindingTier >= 2, TiledResourcesTier >= 2, and TypedUAVLoadAdditionalFormats.
    // If any prerequisite (e.g. Vulkan sparse support) is unavailable, degrade cleanly to FL 11_0.
    const bool fl12_0Ok =
        out.outputMergerLogicOp &&
        vk.hasVertexPipelineStoresAndAtomics &&
        out.resourceBindingTier >= EPI_VK12_RESOURCE_BINDING_TIER_2 &&
        out.tiledResourcesTier  >= EPI_VK12_TILED_RESOURCES_TIER_2 &&
        out.typedUavLoadAdditionalFormats;
    out.pipelineLevel = fl12_0Ok ? EPI_VK12_3DPIPELINELEVEL_12_0 : EPI_VK12_3DPIPELINELEVEL_11_0;
    return out;
}

static inline bool EpiVk12FormatSupportsTiled(uint32_t dxgiFmt)
{
    const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo(dxgiFmt);
    if (fi.vkFmt == 0u || fi.isTypeless) return false;
    // Tiled resources require power-of-2 element/block byte sizes (1, 2, 4, 8, 16; excludes 96-bit R32G32B32_*).
    if (fi.blockBytes != 1u && fi.blockBytes != 2u && fi.blockBytes != 4u &&
        fi.blockBytes != 8u && fi.blockBytes != 16u) {
        return false;
    }
    // Exclude 2-plane 64-bit depth/stencil and depth/stencil SRV alias views.
    if (dxgiFmt == 20u || dxgiFmt == 21u || dxgiFmt == 22u || dxgiFmt == 46u || dxgiFmt == 47u) {
        return false;
    }
    return true;
}

// ---- Tiled / Reserved Resources (64 KiB tiles) & vkQueueBindSparse translation (pure C++, host-testable) ----

static constexpr uint64_t EPI_VK12_TILE_BYTES = 65536ULL; // 64 KiB standard D3D12 tile size

struct EpiVk12TileShape {
    uint32_t widthInTexels = 128u;
    uint32_t heightInTexels = 128u;
    uint32_t depthInTexels = 1u;
};

// Standard D3D12 64 KiB 2D tile shapes (matches Vulkan sparseResidencyStandard2DBlockShape & Turnip).
static inline EpiVk12TileShape EpiVk12Standard2DTileShape(uint32_t dxgiFmt, uint32_t sampleCount = 1u)
{
    const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo(dxgiFmt);
    uint32_t w = 128u, h = 128u;
    if (fi.blockW == 4u && fi.blockH == 4u) {
        // BC1/BC4 = 8 bytes/block -> 128x64 blocks = 512x256 texels; BC2/BC3/BC5/BC6H/BC7 = 16 bytes/block -> 256x256 texels.
        w = (fi.blockBytes <= 8u) ? 512u : 256u;
        h = 256u;
    } else {
        switch (fi.blockBytes) {
        case 1u:  w = 256u; h = 256u; break;
        case 2u:  w = 256u; h = 128u; break;
        case 4u:  w = 128u; h = 128u; break;
        case 8u:  w = 128u; h = 64u;  break;
        case 16u: w = 64u;  h = 64u;  break;
        default:  w = 128u; h = 128u; break;
        }
        // MSAA reduces tile texel extents by sample count (2x -> /2 W, 4x -> /2 W /2 H, 8x -> /4 W /2 H).
        if (sampleCount >= 8u)      { w /= 4u; h /= 2u; }
        else if (sampleCount >= 4u) { w /= 2u; h /= 2u; }
        else if (sampleCount >= 2u) { w /= 2u; }
    }
    return { w ? w : 1u, h ? h : 1u, 1u };
}

struct EpiVk12MipTileInfo {
    uint32_t widthInTiles = 0u;
    uint32_t heightInTiles = 0u;
    uint32_t depthInTiles = 1u;
    uint32_t startTileInSlice = 0u; // relative to array slice start
    bool isPacked = false;
};

struct EpiVk12TiledResourceLayout {
    bool isBuffer = false;
    uint64_t totalBytes = 0u;       // aligned to 64 KiB
    uint32_t width = 1u;
    uint32_t height = 1u;
    uint32_t depth = 1u;
    uint32_t mipLevels = 1u;
    uint32_t arraySize = 1u;
    uint32_t aspectMask = EPI_VK12_ASPECT_COLOR;
    EpiVk12TileShape tileShape = {};

    // Packed mip tail metadata (from VkSparseImageMemoryRequirements or standard layout)
    uint32_t numStandardMips = 1u;
    uint32_t numPackedMips = 0u;
    uint32_t numTilesForPackedMips = 0u;
    uint64_t mipTailOffset = 0u;
    uint64_t mipTailSize = 0u;
    uint64_t mipTailStride = 0u;
    bool mipTailSingle = false;

    uint32_t tilesPerSliceStandard = 0u;
    uint32_t tilesPerSliceTotal = 0u;
    uint32_t totalTiles = 0u;
    std::vector<EpiVk12MipTileInfo> mips; // size = mipLevels
};

static inline EpiVk12TiledResourceLayout EpiVk12BuildTiledBufferLayout(uint64_t byteWidth)
{
    EpiVk12TiledResourceLayout l = {};
    l.isBuffer = true;
    l.totalBytes = EpiVk12AlignUp(byteWidth ? byteWidth : 1ULL, EPI_VK12_TILE_BYTES);
    l.width = (uint32_t)(l.totalBytes / EPI_VK12_TILE_BYTES);
    l.height = 1u;
    l.depth = 1u;
    l.mipLevels = 1u;
    l.arraySize = 1u;
    l.tileShape = { (uint32_t)EPI_VK12_TILE_BYTES, 1u, 1u };
    l.numStandardMips = 1u;
    l.tilesPerSliceStandard = l.width;
    l.tilesPerSliceTotal = l.width;
    l.totalTiles = l.width;
    l.mips.push_back({ l.width, 1u, 1u, 0u, false });
    return l;
}

static inline EpiVk12TiledResourceLayout EpiVk12BuildTiledTexture2DLayout(
    uint32_t width, uint32_t height, uint32_t mipLevels, uint32_t arraySize,
    uint32_t dxgiFmt, uint32_t sampleCount,
    const EpiVk12TileShape* vkGranularity = nullptr,
    uint32_t vkMipTailFirstLod = 0xFFFFFFFFu,
    uint64_t vkMipTailOffset = 0u,
    uint64_t vkMipTailSize = 0u,
    uint64_t vkMipTailStride = 0u,
    bool vkMipTailSingle = false)
{
    EpiVk12TiledResourceLayout l = {};
    const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo(dxgiFmt);
    l.isBuffer = false;
    l.width = width ? width : 1u;
    l.height = height ? height : 1u;
    l.depth = 1u;
    l.mipLevels = mipLevels ? mipLevels : 1u;
    l.arraySize = arraySize ? arraySize : 1u;
    l.aspectMask = fi.aspect ? fi.aspect : (uint32_t)EPI_VK12_ASPECT_COLOR;

    if (vkGranularity && vkGranularity->widthInTexels > 0u && vkGranularity->heightInTexels > 0u) {
        l.tileShape = *vkGranularity;
    } else {
        l.tileShape = EpiVk12Standard2DTileShape(dxgiFmt, sampleCount ? sampleCount : 1u);
    }

    uint32_t firstPacked = l.mipLevels;
    if (vkMipTailFirstLod != 0xFFFFFFFFu) {
        firstPacked = (vkMipTailFirstLod < l.mipLevels) ? vkMipTailFirstLod : l.mipLevels;
    } else {
        // Default D3D12 rule: first mip whose width or height is smaller than one tile starts the packed mip tail.
        for (uint32_t m = 0; m < l.mipLevels; ++m) {
            if (EpiVk12MipDim(l.width, m) < l.tileShape.widthInTexels ||
                EpiVk12MipDim(l.height, m) < l.tileShape.heightInTexels) {
                firstPacked = m;
                break;
            }
        }
    }

    l.numStandardMips = firstPacked;
    l.numPackedMips = l.mipLevels - firstPacked;
    l.mipTailOffset = vkMipTailOffset;
    l.mipTailStride = vkMipTailStride;
    l.mipTailSingle = vkMipTailSingle;
    if (l.numPackedMips > 0u) {
        const uint64_t tailBytes = vkMipTailSize ? EpiVk12AlignUp(vkMipTailSize, EPI_VK12_TILE_BYTES) : EPI_VK12_TILE_BYTES;
        l.mipTailSize = tailBytes;
        l.numTilesForPackedMips = (uint32_t)(tailBytes / EPI_VK12_TILE_BYTES);
    }

    l.mips.resize(l.mipLevels);
    uint32_t cursor = 0u;
    for (uint32_t m = 0; m < l.mipLevels; ++m) {
        auto& mi = l.mips[m];
        mi.startTileInSlice = cursor;
        if (m < l.numStandardMips) {
            const uint32_t mw = EpiVk12MipDim(l.width, m);
            const uint32_t mh = EpiVk12MipDim(l.height, m);
            mi.widthInTiles = (mw + l.tileShape.widthInTexels - 1u) / l.tileShape.widthInTexels;
            mi.heightInTiles = (mh + l.tileShape.heightInTexels - 1u) / l.tileShape.heightInTexels;
            mi.depthInTiles = 1u;
            mi.isPacked = false;
            cursor += mi.widthInTiles * mi.heightInTiles;
        } else {
            mi.widthInTiles = l.numTilesForPackedMips;
            mi.heightInTiles = 1u;
            mi.depthInTiles = 1u;
            mi.isPacked = true;
            mi.startTileInSlice = cursor; // all packed mips share the mip tail tiles at cursor
        }
    }
    l.tilesPerSliceStandard = cursor;
    l.tilesPerSliceTotal = cursor + (l.mipTailSingle ? 0u : l.numTilesForPackedMips);
    l.totalTiles = l.tilesPerSliceTotal * l.arraySize + (l.mipTailSingle ? l.numTilesForPackedMips : 0u);
    l.totalBytes = (uint64_t)l.totalTiles * EPI_VK12_TILE_BYTES;
    return l;
}

struct EpiVk12TileBinding {
    uint64_t memHandle = 0u; // 0 == unmapped / NULL (PRR zero reads, dropped writes)
    uint64_t memOffset = 0u; // byte offset in VkDeviceMemory (multiple of 64 KiB)
};

struct EpiVk12TileCoord {
    uint32_t x = 0u;
    uint32_t y = 0u;
    uint32_t z = 0u;
    uint32_t subresource = 0u;
};

struct EpiVk12TileRegion {
    uint32_t numTiles = 0u;
    bool useBox = false;
    uint32_t width = 0u;
    uint16_t height = 1u;
    uint16_t depth = 1u;
};

enum EpiVk12TileRangeFlags : uint32_t {
    EPI_VK12_TILE_RANGE_NONE              = 0x0u,
    EPI_VK12_TILE_RANGE_NULL              = 0x1u,
    EPI_VK12_TILE_RANGE_SKIP              = 0x2u,
    EPI_VK12_TILE_RANGE_REUSE_SINGLE_TILE = 0x4u,
};

struct EpiVk12SparseBindOp {
    bool isImageTile = false;      // false -> buffer or opaque image mip-tail bind; true -> 2D image tile bind
    uint64_t resourceOffset = 0u;  // byte offset (for buffer or opaque mip tail)
    uint64_t sizeBytes = 0u;       // byte size (for buffer or opaque mip tail)
    uint32_t mipLevel = 0u;        // for image tile bind
    uint32_t arrayLayer = 0u;      // for image tile bind
    uint32_t texelX = 0u;          // for image tile bind
    uint32_t texelY = 0u;          // for image tile bind
    uint32_t texelW = 0u;          // for image tile bind
    uint32_t texelH = 0u;          // for image tile bind
    uint64_t memHandle = 0u;       // 0 -> VK_NULL_HANDLE (unbind -> PRR zero)
    uint64_t memOffset = 0u;       // byte offset in VkDeviceMemory
};

namespace epi_tile_detail {

struct TileLoc {
    uint32_t linearIdx = 0u;
    bool isImageTile = false;
    uint64_t resourceOffset = 0u;
    uint32_t mipLevel = 0u;
    uint32_t arrayLayer = 0u;
    uint32_t tileX = 0u;
    uint32_t tileY = 0u;
    bool valid = false;
};

static inline TileLoc ResolveTileCoord(const EpiVk12TiledResourceLayout& l,
                                       uint32_t subresource, uint32_t x, uint32_t y, uint32_t z)
{
    TileLoc out = {};
    if (l.isBuffer) {
        if (x >= l.totalTiles) return out;
        out.linearIdx = x;
        out.isImageTile = false;
        out.resourceOffset = (uint64_t)x * EPI_VK12_TILE_BYTES;
        out.valid = true;
        return out;
    }
    const uint32_t mip = subresource % l.mipLevels;
    const uint32_t slice = (subresource / l.mipLevels) + z;
    if (mip >= l.mipLevels || slice >= l.arraySize) return out;
    const auto& mi = l.mips[mip];
    if (mi.isPacked) {
        if (x >= l.numTilesForPackedMips) return out;
        const uint32_t base = l.mipTailSingle
                                  ? (l.tilesPerSliceStandard * l.arraySize)
                                  : (slice * l.tilesPerSliceTotal + l.tilesPerSliceStandard);
        const uint64_t tailBase = l.mipTailOffset + (l.mipTailSingle ? 0ULL : (uint64_t)slice * l.mipTailStride);
        out.linearIdx = base + x;
        out.isImageTile = false;
        out.resourceOffset = tailBase + (uint64_t)x * EPI_VK12_TILE_BYTES;
        out.mipLevel = mip;
        out.arrayLayer = slice;
        out.valid = (out.linearIdx < l.totalTiles);
        return out;
    }
    if (x >= mi.widthInTiles || y >= mi.heightInTiles) return out;
    const uint32_t idxInMip = y * mi.widthInTiles + x;
    out.linearIdx = slice * l.tilesPerSliceTotal + mi.startTileInSlice + idxInMip;
    out.isImageTile = true;
    out.mipLevel = mip;
    out.arrayLayer = slice;
    out.tileX = x;
    out.tileY = y;
    out.valid = (out.linearIdx < l.totalTiles);
    return out;
}

static inline TileLoc ResolveLinearTileIndex(const EpiVk12TiledResourceLayout& l, uint32_t linearIdx)
{
    TileLoc out = {};
    if (linearIdx >= l.totalTiles) return out;
    if (l.isBuffer) {
        out.linearIdx = linearIdx;
        out.isImageTile = false;
        out.resourceOffset = (uint64_t)linearIdx * EPI_VK12_TILE_BYTES;
        out.valid = true;
        return out;
    }
    if (l.mipTailSingle && linearIdx >= l.tilesPerSliceStandard * l.arraySize) {
        const uint32_t tailIdx = linearIdx - l.tilesPerSliceStandard * l.arraySize;
        out.linearIdx = linearIdx;
        out.isImageTile = false;
        out.resourceOffset = l.mipTailOffset + (uint64_t)tailIdx * EPI_VK12_TILE_BYTES;
        out.mipLevel = l.numStandardMips;
        out.arrayLayer = 0u;
        out.valid = true;
        return out;
    }
    const uint32_t slice = l.tilesPerSliceTotal ? (linearIdx / l.tilesPerSliceTotal) : 0u;
    const uint32_t inSlice = l.tilesPerSliceTotal ? (linearIdx % l.tilesPerSliceTotal) : 0u;
    if (slice >= l.arraySize) return out;
    if (inSlice >= l.tilesPerSliceStandard) {
        const uint32_t tailIdx = inSlice - l.tilesPerSliceStandard;
        out.linearIdx = linearIdx;
        out.isImageTile = false;
        out.resourceOffset = l.mipTailOffset + (uint64_t)slice * l.mipTailStride + (uint64_t)tailIdx * EPI_VK12_TILE_BYTES;
        out.mipLevel = l.numStandardMips;
        out.arrayLayer = slice;
        out.valid = true;
        return out;
    }
    for (uint32_t m = 0; m < l.numStandardMips; ++m) {
        const auto& mi = l.mips[m];
        const uint32_t cnt = mi.widthInTiles * mi.heightInTiles;
        if (inSlice >= mi.startTileInSlice && inSlice < mi.startTileInSlice + cnt) {
            const uint32_t local = inSlice - mi.startTileInSlice;
            out.linearIdx = linearIdx;
            out.isImageTile = true;
            out.mipLevel = m;
            out.arrayLayer = slice;
            out.tileX = local % mi.widthInTiles;
            out.tileY = local / mi.widthInTiles;
            out.valid = true;
            return out;
        }
    }
    return out;
}

static inline void ExpandRegionTiles(
    const EpiVk12TiledResourceLayout& l,
    const EpiVk12TileCoord& start,
    const EpiVk12TileRegion* reg,
    bool singleRegionDefaultWhole,
    std::vector<TileLoc>& outTiles)
{
    if (!reg) {
        if (singleRegionDefaultWhole) {
            for (uint32_t i = 0; i < l.totalTiles; ++i) {
                TileLoc tl = ResolveLinearTileIndex(l, i);
                if (tl.valid) outTiles.push_back(tl);
            }
        } else {
            TileLoc tl = ResolveTileCoord(l, start.subresource, start.x, start.y, start.z);
            if (tl.valid) outTiles.push_back(tl);
        }
        return;
    }

    if (reg->useBox) {
        const uint32_t bw = reg->width ? reg->width : 1u;
        const uint32_t bh = reg->height ? reg->height : 1u;
        const uint32_t bd = reg->depth ? reg->depth : 1u;
        for (uint32_t dz = 0; dz < bd; ++dz) {
            for (uint32_t dy = 0; dy < bh; ++dy) {
                for (uint32_t dx = 0; dx < bw; ++dx) {
                    TileLoc tl = ResolveTileCoord(l, start.subresource, start.x + dx, start.y + dy, start.z + dz);
                    if (tl.valid) outTiles.push_back(tl);
                }
            }
        }
    } else {
        const TileLoc first = ResolveTileCoord(l, start.subresource, start.x, start.y, start.z);
        if (!first.valid) return;
        const uint32_t count = reg->numTiles ? reg->numTiles : (l.totalTiles - first.linearIdx);
        for (uint32_t i = 0; i < count && (first.linearIdx + i) < l.totalTiles; ++i) {
            TileLoc tl = ResolveLinearTileIndex(l, first.linearIdx + i);
            if (tl.valid) outTiles.push_back(tl);
        }
    }
}

static inline void EmitSparseBindOp(
    const EpiVk12TiledResourceLayout& l,
    const TileLoc& tl,
    uint64_t memHandle,
    uint64_t memOffset,
    std::vector<EpiVk12SparseBindOp>& outOps)
{
    if (!tl.isImageTile) {
        const uint64_t sz = EPI_VK12_TILE_BYTES;
        // Coalesce contiguous buffer / opaque mip-tail binds on the same VkDeviceMemory (or both NULL).
        if (!outOps.empty()) {
            auto& prev = outOps.back();
            if (!prev.isImageTile &&
                prev.memHandle == memHandle &&
                prev.resourceOffset + prev.sizeBytes == tl.resourceOffset &&
                (memHandle == 0u || prev.memOffset + prev.sizeBytes == memOffset)) {
                prev.sizeBytes += sz;
                return;
            }
        }
        EpiVk12SparseBindOp op = {};
        op.isImageTile = false;
        op.resourceOffset = tl.resourceOffset;
        op.sizeBytes = sz;
        op.memHandle = memHandle;
        op.memOffset = memHandle ? memOffset : 0u;
        outOps.push_back(op);
    } else {
        const uint32_t mw = EpiVk12MipDim(l.width, tl.mipLevel);
        const uint32_t mh = EpiVk12MipDim(l.height, tl.mipLevel);
        const uint32_t ox = tl.tileX * l.tileShape.widthInTexels;
        const uint32_t oy = tl.tileY * l.tileShape.heightInTexels;
        const uint32_t ex = (ox + l.tileShape.widthInTexels <= mw) ? l.tileShape.widthInTexels : (mw - ox);
        const uint32_t ey = (oy + l.tileShape.heightInTexels <= mh) ? l.tileShape.heightInTexels : (mh - oy);
        EpiVk12SparseBindOp op = {};
        op.isImageTile = true;
        op.mipLevel = tl.mipLevel;
        op.arrayLayer = tl.arrayLayer;
        op.texelX = ox;
        op.texelY = oy;
        op.texelW = ex ? ex : 1u;
        op.texelH = ey ? ey : 1u;
        op.memHandle = memHandle;
        op.memOffset = memHandle ? memOffset : 0u;
        outOps.push_back(op);
    }
}

} // namespace epi_tile_detail

static inline bool EpiVk12TranslateUpdateTileMappings(
    const EpiVk12TiledResourceLayout& layout,
    std::vector<EpiVk12TileBinding>& tileMappings,
    uint32_t numRegions,
    const EpiVk12TileCoord* regionCoords,
    const EpiVk12TileRegion* regionSizes,
    uint64_t heapMemHandle,
    uint64_t heapSizeBytes,
    uint32_t numRanges,
    const uint32_t* rangeFlags,
    const uint32_t* heapStartOffsets,
    const uint32_t* rangeTileCounts,
    std::vector<EpiVk12SparseBindOp>& outOps)
{
    outOps.clear();
    if (layout.totalTiles == 0u || numRegions == 0u) return false;
    if (tileMappings.size() < layout.totalTiles) tileMappings.resize(layout.totalTiles);

    std::vector<epi_tile_detail::TileLoc> tiles;
    const bool singleWhole = (numRegions == 1u);
    for (uint32_t r = 0; r < numRegions; ++r) {
        const EpiVk12TileCoord coord = regionCoords ? regionCoords[r] : EpiVk12TileCoord{};
        const EpiVk12TileRegion* reg = regionSizes ? &regionSizes[r] : nullptr;
        epi_tile_detail::ExpandRegionTiles(layout, coord, reg, singleWhole, tiles);
    }
    if (tiles.empty()) return true;

    const uint32_t effRanges = numRanges ? numRanges : 1u;
    const uint64_t maxHeapTiles = heapMemHandle ? (heapSizeBytes / EPI_VK12_TILE_BYTES) : 0ULL;
    size_t tileCursor = 0;
    uint64_t seqHeapTile = 0;

    for (uint32_t ri = 0; ri < effRanges && tileCursor < tiles.size(); ++ri) {
        const uint32_t fl = rangeFlags ? rangeFlags[ri] : (uint32_t)EPI_VK12_TILE_RANGE_NONE;
        const uint32_t count = rangeTileCounts ? rangeTileCounts[ri] : (uint32_t)(tiles.size() - tileCursor);
        const uint64_t baseHeapTile = heapStartOffsets ? (uint64_t)heapStartOffsets[ri] : seqHeapTile;

        if (fl & EPI_VK12_TILE_RANGE_SKIP) {
            tileCursor += (count < tiles.size() - tileCursor) ? count : (tiles.size() - tileCursor);
            continue;
        }

        const bool isNull = (fl & EPI_VK12_TILE_RANGE_NULL) != 0 || heapMemHandle == 0u;
        const bool isReuse = (fl & EPI_VK12_TILE_RANGE_REUSE_SINGLE_TILE) != 0;

        for (uint32_t k = 0; k < count && tileCursor < tiles.size(); ++k, ++tileCursor) {
            const auto& tl = tiles[tileCursor];
            uint64_t memH = 0u;
            uint64_t memOff = 0u;
            if (!isNull) {
                const uint64_t heapTile = isReuse ? baseHeapTile : (baseHeapTile + (uint64_t)k);
                if (heapTile >= maxHeapTiles) return false; // OOB heap tile offset rejected safely
                memH = heapMemHandle;
                memOff = heapTile * EPI_VK12_TILE_BYTES;
            }
            tileMappings[tl.linearIdx] = { memH, memOff };
            epi_tile_detail::EmitSparseBindOp(layout, tl, memH, memOff, outOps);
        }
        if (!isNull && !heapStartOffsets) {
            seqHeapTile = isReuse ? (baseHeapTile + 1u) : (baseHeapTile + count);
        }
    }
    return true;
}

static inline bool EpiVk12TranslateCopyTileMappings(
    const EpiVk12TiledResourceLayout& dstLayout,
    std::vector<EpiVk12TileBinding>& dstMappings,
    const EpiVk12TileCoord& dstStart,
    const EpiVk12TiledResourceLayout& srcLayout,
    const std::vector<EpiVk12TileBinding>& srcMappings,
    const EpiVk12TileCoord& srcStart,
    const EpiVk12TileRegion& regionSize,
    std::vector<EpiVk12SparseBindOp>& outOps)
{
    outOps.clear();
    if (dstLayout.totalTiles == 0u || srcLayout.totalTiles == 0u) return false;
    if (dstMappings.size() < dstLayout.totalTiles) dstMappings.resize(dstLayout.totalTiles);

    std::vector<epi_tile_detail::TileLoc> dstTiles;
    std::vector<epi_tile_detail::TileLoc> srcTiles;
    epi_tile_detail::ExpandRegionTiles(dstLayout, dstStart, &regionSize, false, dstTiles);
    epi_tile_detail::ExpandRegionTiles(srcLayout, srcStart, &regionSize, false, srcTiles);

    const size_t n = dstTiles.size() < srcTiles.size() ? dstTiles.size() : srcTiles.size();
    for (size_t i = 0; i < n; ++i) {
        const auto& dt = dstTiles[i];
        const auto& st = srcTiles[i];
        const EpiVk12TileBinding b = (st.linearIdx < srcMappings.size()) ? srcMappings[st.linearIdx] : EpiVk12TileBinding{};
        dstMappings[dt.linearIdx] = b;
        epi_tile_detail::EmitSparseBindOp(dstLayout, dt, b.memHandle, b.memOffset, outOps);
    }
    return true;
}
