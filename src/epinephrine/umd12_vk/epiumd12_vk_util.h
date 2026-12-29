// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD (epiumd12_vk.dll) - pure math, format, layout, handle & config helpers.
// No D3D12 DDI or Vulkan header dependencies so umd12_host_test.cpp can run on the x64 host.
#pragma once

#include "../umd/epi_umd_cfg.hxx"

#include <stdint.h>
#include <stddef.h>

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
