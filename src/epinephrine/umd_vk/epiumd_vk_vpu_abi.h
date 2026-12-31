// SPDX-License-Identifier: MIT
// SoC-agnostic VPU IOCTL ABI v5 mirror for dynamic backend discovery (GUID_DEVINTERFACE_EPIVENUS).
// Zero SoC-specific registers, clocks, or addresses.
#pragma once

#include <stddef.h>
#include <stdint.h>
#ifndef CTL_CODE
#include <winioctl.h>
#endif

static constexpr uint32_t EPI_VPU_FILE_DEVICE = 0x0000800Bu;
static constexpr uint32_t EPI_VPU_ABI_VERSION = 5u;

// {7A4E9C21-5B38-4D6F-A219-8C3E6F10B452}
static constexpr GUID EPI_VPU_DEVINTERFACE_GUID =
    { 0x7A4E9C21u, 0x5B38u, 0x4D6Fu, { 0xA2, 0x19, 0x8C, 0x3E, 0x6F, 0x10, 0xB4, 0x52 } };

#define EPI_VPU_IOCTL_GET_INFO    CTL_CODE(EPI_VPU_FILE_DEVICE, 0x803u, METHOD_BUFFERED,   FILE_READ_ACCESS)
#define EPI_VPU_IOCTL_DEC_OPEN    CTL_CODE(EPI_VPU_FILE_DEVICE, 0x810u, METHOD_BUFFERED,   FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define EPI_VPU_IOCTL_DEC_SUBMIT  CTL_CODE(EPI_VPU_FILE_DEVICE, 0x811u, METHOD_BUFFERED,   FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define EPI_VPU_IOCTL_DEC_DEQUEUE CTL_CODE(EPI_VPU_FILE_DEVICE, 0x812u, METHOD_OUT_DIRECT, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define EPI_VPU_IOCTL_DEC_FLUSH   CTL_CODE(EPI_VPU_FILE_DEVICE, 0x813u, METHOD_BUFFERED,   FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define EPI_VPU_IOCTL_DEC_CLOSE   CTL_CODE(EPI_VPU_FILE_DEVICE, 0x814u, METHOD_BUFFERED,   FILE_READ_ACCESS | FILE_WRITE_ACCESS)

// Standard wire codec IDs for VPU ABI v5
static constexpr uint32_t EPI_VPU_CODEC_H264  = 0x00000002u;
static constexpr uint32_t EPI_VPU_CODEC_MPEG2 = 0x00000010u;
static constexpr uint32_t EPI_VPU_CODEC_VP8   = 0x00001000u;
static constexpr uint32_t EPI_VPU_CODEC_HEVC  = 0x00002000u;
static constexpr uint32_t EPI_VPU_CODEC_VP9   = 0x00004000u;

// Submit / Dequeue frame flags
static constexpr uint32_t EPI_VPU_FRAME_EOS         = 0x00000001u;
static constexpr uint32_t EPI_VPU_FRAME_DATACORRUPT = 0x00000008u;
static constexpr uint32_t EPI_VPU_FRAME_KEYFRAME    = 0x00000020u;
static constexpr uint32_t EPI_VPU_FRAME_CODECCONFIG = 0x00000080u;

// Open flags
static constexpr uint32_t EPI_VPU_OPEN_FLAG_DECODE_ORDER   = 0x00000010u;
static constexpr uint32_t EPI_VPU_OPEN_FLAG_UNCACHED_OPB   = 0x00000020u;
static constexpr uint32_t EPI_VPU_OPEN_OUT_DECODE_ACTIVE   = 0x00000001u;
static constexpr uint32_t EPI_VPU_OPEN_OUT_DECODE_FALLBACK = 0x00000002u;
static constexpr uint32_t EPI_VPU_OPEN_OUT_OPB_CACHED      = 0x00000004u;
static constexpr uint32_t EPI_VPU_OPEN_OUT_DECODE_SUPPORT  = 0x00000008u;

// Info capFlags
static constexpr uint32_t EPI_VPU_CAP_DECODE_ORDER = 0x00000001u;
static constexpr uint32_t EPI_VPU_CAP_CACHED_OPB   = 0x00000002u;
static constexpr uint32_t EPI_VPU_CAP_DIRECT_DEQ   = 0x00000004u;
static constexpr uint32_t EPI_VPU_CAP_USER_TAG     = 0x00000008u;

#pragma pack(push, 8)
struct EPI_VPU_INFO_OUT {
    uint32_t abiVersion;
    uint32_t structSize;
    uint32_t supportedDecCodecs;
    uint32_t supportedEncCodecs;
    uint32_t maxWidth;
    uint32_t maxHeight;
    uint32_t capFlags;
    uint32_t maxOppIndex;
    uint32_t defaultOppIndex;
    uint32_t reserved;
    char     socName[32];
};

struct EPI_VPU_DEC_OPEN_IN {
    uint32_t abiVersion;
    uint32_t codec;
    uint32_t initWidth;
    uint32_t initHeight;
    uint32_t oppIndex;
    uint32_t flags;
};

struct EPI_VPU_DEC_OPEN_OUT {
    uint32_t sessionId;
    uint32_t ntStatus;
    uint32_t rawError;
    uint32_t failStep;
    uint32_t width;
    uint32_t height;
    uint32_t yStride;
    uint32_t yScanlines;
    uint32_t nv12Size;
    uint32_t dpbSize;
    uint32_t dpbCount;
    uint32_t opbCount;
    uint32_t flags;
    uint32_t abiVersion;
    uint32_t decCodecMask;
    uint32_t maxWidth;
    uint32_t maxHeight;
    uint32_t reserved;
};

struct EPI_VPU_DEC_SUBMIT_IN {
    uint32_t sessionId;
    uint32_t flags;
    uint64_t timestampUs;
    uint32_t dataBytes;
    uint32_t timeoutMs;
    uint64_t userTag;
};

struct EPI_VPU_DEC_SUBMIT_OUT {
    uint32_t ntStatus;
    uint32_t rawError;
    uint32_t failStep;
    uint32_t reconfigCount;
    uint32_t width;
    uint32_t height;
    uint32_t yStride;
    uint32_t yScanlines;
    uint32_t nv12Size;
    uint32_t readyFrames;
    uint32_t eosReached;
    uint32_t reserved;
};

struct EPI_VPU_DEC_DEQUEUE_IN {
    uint32_t sessionId;
    uint32_t timeoutMs;
    uint32_t packTightNv12;
    uint32_t reserved;
};

struct EPI_VPU_DEC_DEQUEUE_OUT {
    uint32_t ntStatus;
    uint32_t rawError;
    uint32_t hasFrame;
    uint32_t eosReached;
    uint32_t width;
    uint32_t height;
    uint32_t yStride;
    uint32_t yScanlines;
    uint32_t cropX;
    uint32_t cropY;
    uint32_t cropW;
    uint32_t cropH;
    uint64_t timestampUs;
    uint32_t flags;
    uint32_t pictureType;
    uint32_t payloadBytes;
    uint32_t readyRemaining;
    uint64_t userTag;
};

struct EPI_VPU_DEC_SESSION_ID_IN {
    uint32_t sessionId;
    uint32_t flags;
};
#pragma pack(pop)

static_assert(sizeof(EPI_VPU_INFO_OUT) == 72u, "EPI_VPU_INFO_OUT size mismatch");
static_assert(sizeof(EPI_VPU_DEC_OPEN_IN) == 24u, "EPI_VPU_DEC_OPEN_IN size mismatch");
static_assert(sizeof(EPI_VPU_DEC_OPEN_OUT) == 72u, "EPI_VPU_DEC_OPEN_OUT size mismatch");
static_assert(sizeof(EPI_VPU_DEC_SUBMIT_IN) == 32u, "EPI_VPU_DEC_SUBMIT_IN size mismatch");
static_assert(sizeof(EPI_VPU_DEC_SUBMIT_OUT) == 48u, "EPI_VPU_DEC_SUBMIT_OUT size mismatch");
static_assert(sizeof(EPI_VPU_DEC_DEQUEUE_IN) == 16u, "EPI_VPU_DEC_DEQUEUE_IN size mismatch");
static_assert(sizeof(EPI_VPU_DEC_DEQUEUE_OUT) == 80u, "EPI_VPU_DEC_DEQUEUE_OUT size mismatch");
static_assert(sizeof(EPI_VPU_DEC_SESSION_ID_IN) == 8u, "EPI_VPU_DEC_SESSION_ID_IN size mismatch");
