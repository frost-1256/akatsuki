// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - SoC-agnostic hardware video decode backend interface.
//
// Design goals:
//   - Zero SoC-specific constants, addresses, or codec quirks in akatsuki.
//   - Default backend discovers any compatible VPU driver dynamically via GUID_DEVINTERFACE_EPIVENUS
//     (CM_Get_Device_Interface_ListW) speaking the SoC-agnostic IOCTL ABI v5.
//   - On any Adreno WoA device without a compatible VPU driver, ProbeCapabilities() returns codecMask == 0
//     and ID3D11VideoDevice::GetVideoDecoderProfileCount() cleanly reports 0 while DXGI_FORMAT_NV12 and
//     ID3D11VideoProcessor continue working on every GPU.
#pragma once

#include <stddef.h>
#include <stdint.h>

// Codec capability bits reported by a VPU backend (SoC-agnostic).
static constexpr uint32_t EPI_VDEC_CODEC_H264   = 1u << 0;
static constexpr uint32_t EPI_VDEC_CODEC_HEVC   = 1u << 1;
static constexpr uint32_t EPI_VDEC_CODEC_VP9    = 1u << 2;
static constexpr uint32_t EPI_VDEC_CODEC_VP8    = 1u << 3;
static constexpr uint32_t EPI_VDEC_CODEC_AV1    = 1u << 4;
static constexpr uint32_t EPI_VDEC_CODEC_HEVC10 = 1u << 5;
static constexpr uint32_t EPI_VDEC_CODEC_VP9_10 = 1u << 6;

// Output pixel format bits reported by a VPU backend.
static constexpr uint32_t EPI_VDEC_FMT_NV12 = 1u << 0;
static constexpr uint32_t EPI_VDEC_FMT_P010 = 1u << 1;

// Submit flags for SubmitAccessUnit.
static constexpr uint32_t EPI_VDEC_SUBMIT_CONFIG     = 1u << 0;
static constexpr uint32_t EPI_VDEC_SUBMIT_END_OF_SEQ = 1u << 1;

struct EpiVideoBackendCaps {
    uint32_t abiVersion = 0;           // Expected: 5 for generic VPU ABI v5
    uint32_t codecMask = 0;            // Bitmask of EPI_VDEC_CODEC_*
    uint32_t outputFormatMask = 0;     // Bitmask of EPI_VDEC_FMT_*
    uint32_t maxWidth = 0;
    uint32_t maxHeight = 0;
    uint32_t maxMacroblocksPerSec = 0;
    uint32_t minDpbBuffers = 4;
    bool supportsRawBitstream = false; // ConfigBitstreamRaw = 1/2
    bool supportsDecodeOrder = false;  // 1-to-1 decode-order output (zero reorder lag)
};

struct EpiVideoSessionDesc {
    uint32_t codec = 0;              // One of EPI_VDEC_CODEC_*
    uint32_t outputFormat = 0;       // One of EPI_VDEC_FMT_*
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t dpbCount = 4;
    bool requestDecodeOrder = true;
};

struct EpiVideoSessionInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t nv12Size = 0;
    bool decodeOrderActive = false;
};

struct EpiVideoSubmitResult {
    uint32_t readyFrames = 0;
    uint32_t reconfigCount = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t nv12Size = 0;
    bool eosReached = false;
};

struct EpiVideoFrameOut {
    const uint8_t* yPlane = nullptr;
    const uint8_t* uvPlane = nullptr;
    uint32_t width = 0;              // Visible cropped width
    uint32_t height = 0;             // Visible cropped height
    uint32_t codedWidth = 0;         // Coded plane width
    uint32_t codedHeight = 0;        // Coded plane height
    uint32_t yStride = 0;
    uint32_t uvStride = 0;
    uint64_t pts = 0;
    uint64_t userTag = 0;
    uint32_t pictureType = 0;
    uint32_t bufferToken = 0;
    uint32_t flags = 0;
    uint32_t readyRemaining = 0;
};

// Abstract SoC-agnostic VPU decoder backend vtable.
struct EpiVideoBackend {
    void* ctx = nullptr;
    bool (*ProbeCapabilities)(void* ctx, EpiVideoBackendCaps* outCaps) = nullptr;
    bool (*OpenSession)(void* ctx, const EpiVideoSessionDesc* desc, void** outSession, EpiVideoSessionInfo* outInfo) = nullptr;
    bool (*SubmitAccessUnit)(void* ctx, void* session, const void* data, size_t size,
                             uint64_t pts, uint64_t userTag, uint32_t flags, EpiVideoSubmitResult* outRes) = nullptr;
    bool (*DequeueFrame)(void* ctx, void* session, EpiVideoFrameOut* outFrame, uint32_t timeoutMs) = nullptr;
    void (*Flush)(void* ctx, void* session) = nullptr;
    void (*CloseSession)(void* ctx, void* session) = nullptr;
    void (*Destroy)(void* ctx) = nullptr;

    bool IsValid() const
    {
        return ProbeCapabilities && OpenSession && SubmitAccessUnit && DequeueFrame && Flush && CloseSession;
    }
};

// Pure helper: returns the number of D3D11 decoder profiles exposed by a backend capability struct.
// Exposes VP9_VLD_PROFILE0, H264_VLD_NOFGT, and HEVC_VLD_MAIN.
static inline uint32_t EpiVideoCountProfiles(const EpiVideoBackendCaps& caps)
{
    if (!caps.supportsRawBitstream || !(caps.outputFormatMask & EPI_VDEC_FMT_NV12)) return 0u;
    uint32_t n = 0u;
    if (caps.codecMask & EPI_VDEC_CODEC_VP9)  ++n;
    if (caps.codecMask & EPI_VDEC_CODEC_H264) ++n;
    if (caps.codecMask & EPI_VDEC_CODEC_HEVC) ++n;
    return n;
}
