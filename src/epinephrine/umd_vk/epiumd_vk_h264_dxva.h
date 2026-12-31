// SPDX-License-Identifier: MIT
// Pure C++ H.264 DXVA -> Annex-B SPS/PPS + slice assembler (ISO/IEC 14496-10).
// Converts DXVA_PicParams_H264 + optional DXVA_Qmatrix_H264 + DXVA_Slice_H264_Short[] + bitstream
// into a standards-compliant Annex-B access unit suitable for any hardware VPU decoder.
//
// Wire structs are mirrored under #pragma pack(push, 1) to avoid Windows SDK dxva.h clang-cl shift error;
// exact sizeof() and offsetof() equality with Microsoft dxva.h is static_assert-verified in umd_vk_test.cxx.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <vector>

#pragma pack(push, 1)
struct EpiDxvaPicEntryH264 {
    union {
        struct {
            uint8_t Index7Bits     : 7;
            uint8_t AssociatedFlag : 1;
        };
        uint8_t bPicEntry;
    };
};

struct EpiDxvaPicParamsH264 {
    uint16_t wFrameWidthInMbsMinus1;
    uint16_t wFrameHeightInMbsMinus1;
    EpiDxvaPicEntryH264 CurrPic;
    uint8_t  num_ref_frames;
    union {
        struct {
            uint16_t field_pic_flag                 : 1;
            uint16_t MbaffFrameFlag                 : 1;
            uint16_t residual_colour_transform_flag : 1;
            uint16_t sp_for_switch_flag             : 1;
            uint16_t chroma_format_idc              : 2;
            uint16_t RefPicFlag                     : 1;
            uint16_t constrained_intra_pred_flag    : 1;
            uint16_t weighted_pred_flag             : 1;
            uint16_t weighted_bipred_idc            : 2;
            uint16_t MbsConsecutiveFlag             : 1;
            uint16_t frame_mbs_only_flag            : 1;
            uint16_t transform_8x8_mode_flag        : 1;
            uint16_t MinLumaBipredSize8x8Flag       : 1;
            uint16_t IntraPicFlag                   : 1;
        };
        uint16_t wBitFields;
    };
    uint8_t  bit_depth_luma_minus8;
    uint8_t  bit_depth_chroma_minus8;
    uint16_t Reserved16Bits;
    uint32_t StatusReportFeedbackNumber;
    EpiDxvaPicEntryH264 RefFrameList[16];
    int32_t  CurrFieldOrderCnt[2];
    int32_t  FieldOrderCntList[16][2];
    int8_t   pic_init_qs_minus26;
    int8_t   chroma_qp_index_offset;
    int8_t   second_chroma_qp_index_offset;
    uint8_t  ContinuationFlag;
    int8_t   pic_init_qp_minus26;
    uint8_t  num_ref_idx_l0_active_minus1;
    uint8_t  num_ref_idx_l1_active_minus1;
    uint8_t  Reserved8BitsA;
    uint16_t FrameNumList[16];
    uint32_t UsedForReferenceFlags;
    uint16_t NonExistingFrameFlags;
    uint16_t frame_num;
    uint8_t  log2_max_frame_num_minus4;
    uint8_t  pic_order_cnt_type;
    uint8_t  log2_max_pic_order_cnt_lsb_minus4;
    uint8_t  delta_pic_order_always_zero_flag;
    uint8_t  direct_8x8_inference_flag;
    uint8_t  entropy_coding_mode_flag;
    uint8_t  pic_order_present_flag;
    uint8_t  num_slice_groups_minus1;
    uint8_t  slice_group_map_type;
    uint8_t  deblocking_filter_control_present_flag;
    uint8_t  redundant_pic_cnt_present_flag;
    uint8_t  Reserved8BitsB;
    uint16_t slice_group_change_rate_minus1;
    uint8_t  SliceGroupMap[810];
};

struct EpiDxvaQmatrixH264 {
    uint8_t bScalingLists4x4[6][16];
    uint8_t bScalingLists8x8[2][64];
};

struct EpiDxvaSliceH264Short {
    uint32_t BSNALunitDataLocation;
    uint32_t SliceBytesInBuffer;
    uint16_t wBadSliceChopping;
};

struct EpiDxvaPicEntryVPx {
    union {
        struct {
            uint8_t Index7Bits     : 7;
            uint8_t AssociatedFlag : 1;
        };
        uint8_t bPicEntry;
    };
};

struct EpiDxvaSegmentationVP9 {
    union {
        struct {
            uint8_t enabled              : 1;
            uint8_t update_map           : 1;
            uint8_t temporal_update      : 1;
            uint8_t abs_delta            : 1;
            uint8_t ReservedSegmentFlags : 4;
        };
        uint8_t wSegmentInfoFlags;
    };
    uint8_t tree_probs[7];
    uint8_t pred_probs[3];
    int16_t feature_data[8][4];
    uint8_t feature_mask[8];
};

struct EpiDxvaPicParamsVP9 {
    EpiDxvaPicEntryVPx CurrPic;
    uint8_t profile;
    union {
        struct {
            uint16_t frame_type                   : 1;
            uint16_t show_frame                   : 1;
            uint16_t error_resilient_mode         : 1;
            uint16_t subsampling_x                : 1;
            uint16_t subsampling_y                : 1;
            uint16_t extra_plane                  : 1;
            uint16_t refresh_frame_context        : 1;
            uint16_t frame_parallel_decoding_mode : 1;
            uint16_t intra_only                   : 1;
            uint16_t frame_context_idx            : 2;
            uint16_t reset_frame_context          : 2;
            uint16_t allow_high_precision_mv      : 1;
            uint16_t ReservedFormatInfo2Bits      : 2;
        };
        uint16_t wFormatAndPictureInfoFlags;
    };
    uint32_t width;
    uint32_t height;
    uint8_t  BitDepthMinus8Luma;
    uint8_t  BitDepthMinus8Chroma;
    uint8_t  interp_filter;
    uint8_t  Reserved8Bits;
    EpiDxvaPicEntryVPx ref_frame_map[8];
    uint32_t ref_frame_coded_width[8];
    uint32_t ref_frame_coded_height[8];
    EpiDxvaPicEntryVPx frame_refs[3];
    int8_t   ref_frame_sign_bias[4];
    int8_t   filter_level;
    int8_t   sharpness_level;
    union {
        struct {
            uint8_t mode_ref_delta_enabled   : 1;
            uint8_t mode_ref_delta_update    : 1;
            uint8_t use_prev_in_find_mv_refs : 1;
            uint8_t ReservedControlInfo5Bits : 5;
        };
        uint8_t wControlInfoFlags;
    };
    int8_t   ref_deltas[4];
    int8_t   mode_deltas[2];
    int16_t  base_qindex;
    int8_t   y_dc_delta_q;
    int8_t   uv_dc_delta_q;
    int8_t   uv_ac_delta_q;
    EpiDxvaSegmentationVP9 stVP9Segments;
    uint8_t  log2_tile_cols;
    uint8_t  log2_tile_rows;
    uint16_t uncompressed_header_size_byte_aligned;
    uint16_t first_partition_size;
    uint16_t Reserved16Bits;
    uint32_t Reserved32Bits;
    uint32_t StatusReportFeedbackNumber;
};
#pragma pack(pop)

class EpiH264BitWriter {
public:
    std::vector<uint8_t> buf;
    uint8_t cur = 0;
    int bits = 0;

    void WriteBit(uint32_t b)
    {
        cur = (uint8_t)((cur << 1) | (b & 1u));
        if (++bits == 8) {
            buf.push_back(cur);
            cur = 0;
            bits = 0;
        }
    }

    void WriteBits(uint32_t val, int count)
    {
        for (int i = count - 1; i >= 0; --i) WriteBit((val >> i) & 1u);
    }

    void WriteUe(uint32_t val)
    {
        const uint32_t code = val + 1u;
        int len = 0;
        for (uint32_t t = code; t; t >>= 1) ++len;
        for (int i = 0; i < len - 1; ++i) WriteBit(0u);
        WriteBits(code, len);
    }

    void WriteSe(int32_t val)
    {
        const uint32_t code = (val <= 0) ? (uint32_t)(-2 * (int64_t)val) : (uint32_t)(2 * (int64_t)val - 1);
        WriteUe(code);
    }

    void WriteRbspTrailingBits()
    {
        WriteBit(1u);
        while (bits != 0) WriteBit(0u);
    }
};

class EpiH264BitReader {
public:
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t bytePos = 0;
    int bitPos = 0;
    int zeroCount = 0;
    uint8_t curByte = 0;
    bool hasByte = false;
    bool eof = false;

    EpiH264BitReader(const uint8_t* d, size_t s) : data(d), size(s) {}

    bool NextRbspByte(uint8_t& out)
    {
        while (bytePos < size) {
            const uint8_t b = data[bytePos++];
            if (zeroCount == 2 && b == 0x03u) {
                zeroCount = 0;
                continue; // skip emulation prevention byte
            }
            if (b == 0x00u) ++zeroCount;
            else zeroCount = 0;
            out = b;
            return true;
        }
        eof = true;
        return false;
    }

    uint32_t ReadBit()
    {
        if (!hasByte) {
            if (!NextRbspByte(curByte)) return 0u;
            hasByte = true;
            bitPos = 0;
        }
        const uint32_t bit = (curByte >> (7 - bitPos)) & 1u;
        if (++bitPos == 8) hasByte = false;
        return bit;
    }

    uint32_t ReadBits(int count)
    {
        uint32_t v = 0u;
        for (int i = 0; i < count; ++i) v = (v << 1) | ReadBit();
        return v;
    }

    uint32_t ReadUe()
    {
        int zeros = 0;
        while (!eof && ReadBit() == 0u && zeros < 31) ++zeros;
        if (zeros == 0) return 0u;
        return ((1u << zeros) - 1u) + ReadBits(zeros);
    }

    int32_t ReadSe()
    {
        const uint32_t code = ReadUe();
        const int32_t mag = (int32_t)((code + 1u) >> 1);
        return (code & 1u) ? mag : -mag;
    }
};

struct EpiH264SliceHeaderInfo {
    bool valid = false;
    uint8_t nalHeader = 0;
    uint8_t nalUnitType = 0;
    uint32_t firstMbInSlice = 0;
    uint32_t sliceType = 0;
    uint32_t ppsId = 0;
};

static inline void EpiH264SkipStartCode(const uint8_t* ptr, size_t len, size_t& outOffset)
{
    if (len >= 4u && ptr[0] == 0u && ptr[1] == 0u && ptr[2] == 0u && ptr[3] == 1u) outOffset = 4u;
    else if (len >= 3u && ptr[0] == 0u && ptr[1] == 0u && ptr[2] == 1u) outOffset = 3u;
    else outOffset = 0u;
}

static inline EpiH264SliceHeaderInfo EpiH264ParseSliceHeader(const uint8_t* nalu, size_t len)
{
    EpiH264SliceHeaderInfo info = {};
    size_t off = 0u;
    EpiH264SkipStartCode(nalu, len, off);
    if (off >= len) return info;
    info.nalHeader = nalu[off];
    info.nalUnitType = (uint8_t)(info.nalHeader & 0x1Fu);
    if (info.nalUnitType < 1u || info.nalUnitType > 5u || off + 1u >= len) return info;
    EpiH264BitReader br(nalu + off + 1u, len - (off + 1u));
    info.firstMbInSlice = br.ReadUe();
    info.sliceType = br.ReadUe();
    info.ppsId = br.ReadUe();
    info.valid = !br.eof && info.ppsId < 256u;
    return info;
}

static inline void EpiH264EmitAnnexBNalu(std::vector<uint8_t>& out, uint8_t nalHeader,
                                         const uint8_t* rbsp, size_t rbspLen)
{
    out.push_back(0x00u);
    out.push_back(0x00u);
    out.push_back(0x00u);
    out.push_back(0x01u);
    out.push_back(nalHeader);
    int zeroCount = 0;
    for (size_t i = 0; i < rbspLen; ++i) {
        const uint8_t b = rbsp[i];
        if (zeroCount == 2 && b <= 0x03u) {
            out.push_back(0x03u);
            zeroCount = 0;
        }
        out.push_back(b);
        if (b == 0x00u) ++zeroCount;
        else zeroCount = 0;
    }
}

static inline uint8_t EpiH264PickLevelIdc(uint32_t mbW, uint32_t mbH, uint32_t numRefFrames)
{
    struct LevelEntry { uint8_t idc; uint32_t maxFs; uint32_t maxDpbMbs; };
    static const LevelEntry kLevels[] = {
        { 30u,  1620u,   8100u },
        { 31u,  3600u,  18000u },
        { 32u,  5120u,  20480u },
        { 40u,  8192u,  32768u },
        { 41u,  8192u,  32768u },
        { 42u,  8704u,  34816u },
        { 50u, 22080u, 110400u },
        { 51u, 36864u, 184320u },
        { 52u, 36864u, 184320u },
    };
    const uint32_t fs = mbW * mbH;
    const uint32_t dpbMbs = fs * std::max<uint32_t>(numRefFrames, 4u);
    for (const auto& lv : kLevels) {
        if (fs <= lv.maxFs && dpbMbs <= lv.maxDpbMbs) return lv.idc;
    }
    return 52u;
}

static inline void EpiH264WriteScalingList(EpiH264BitWriter& bw, const uint8_t* list, int size)
{
    int lastScale = 8;
    int nextScale = 8;
    for (int j = 0; j < size; ++j) {
        if (nextScale != 0) {
            const int target = (int)list[j];
            int delta = target - lastScale;
            if (delta < -128) delta += 256;
            else if (delta > 127) delta -= 256;
            bw.WriteSe(delta);
            nextScale = (lastScale + delta + 256) & 0xFF;
        }
        lastScale = (nextScale == 0) ? lastScale : nextScale;
    }
}

static inline bool EpiH264IsFlatScalingList(const EpiDxvaQmatrixH264* qm)
{
    if (!qm) return true;
    for (int i = 0; i < 6; ++i)
        for (int j = 0; j < 16; ++j)
            if (qm->bScalingLists4x4[i][j] != 16u) return false;
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 64; ++j)
            if (qm->bScalingLists8x8[i][j] != 16u) return false;
    return true;
}

static inline void EpiH264BuildSpsRbsp(const EpiDxvaPicParamsH264& pp, uint32_t displayW, uint32_t displayH,
                                        bool highProfile, std::vector<uint8_t>& outRbsp)
{
    const uint32_t mbW = (uint32_t)pp.wFrameWidthInMbsMinus1 + 1u;
    const uint32_t mbH = (uint32_t)pp.wFrameHeightInMbsMinus1 + 1u;
    const bool mainProfile = pp.entropy_coding_mode_flag || pp.weighted_pred_flag ||
                             pp.weighted_bipred_idc != 0 || pp.direct_8x8_inference_flag;
    const uint8_t profileIdc = highProfile ? 100u : (mainProfile ? 77u : 66u);
    const uint8_t constraints = (profileIdc == 66u) ? 0xC0u : 0x00u;
    const uint8_t levelIdc = EpiH264PickLevelIdc(mbW, mbH, pp.num_ref_frames);

    EpiH264BitWriter bw;
    bw.WriteBits(profileIdc, 8);
    bw.WriteBits(constraints, 8);
    bw.WriteBits(levelIdc, 8);
    bw.WriteUe(0u); // seq_parameter_set_id
    if (profileIdc == 100u) {
        const uint32_t chromaFmt = pp.chroma_format_idc ? (uint32_t)pp.chroma_format_idc : 1u;
        bw.WriteUe(chromaFmt);
        if (chromaFmt == 3u) bw.WriteBit(0u);
        bw.WriteUe(pp.bit_depth_luma_minus8);
        bw.WriteUe(pp.bit_depth_chroma_minus8);
        bw.WriteBit(0u); // qpprime_y_zero_transform_bypass_flag
        bw.WriteBit(0u); // seq_scaling_matrix_present_flag (custom lists go in PPS)
    }
    bw.WriteUe(pp.log2_max_frame_num_minus4);
    bw.WriteUe(pp.pic_order_cnt_type);
    if (pp.pic_order_cnt_type == 0u) {
        bw.WriteUe(pp.log2_max_pic_order_cnt_lsb_minus4);
    } else if (pp.pic_order_cnt_type == 1u) {
        bw.WriteBit(pp.delta_pic_order_always_zero_flag ? 1u : 0u);
        bw.WriteSe(0);
        bw.WriteSe(0);
        bw.WriteUe(0u);
    }
    bw.WriteUe(std::min<uint32_t>(pp.num_ref_frames, 16u));
    bw.WriteBit(0u); // gaps_in_frame_num_value_allowed_flag
    bw.WriteUe(pp.wFrameWidthInMbsMinus1);
    bw.WriteUe(pp.wFrameHeightInMbsMinus1);
    const uint32_t frameMbsOnly = pp.frame_mbs_only_flag ? 1u : 0u;
    bw.WriteBit(frameMbsOnly);
    if (!frameMbsOnly) bw.WriteBit(pp.MbaffFrameFlag ? 1u : 0u);
    bw.WriteBit(pp.direct_8x8_inference_flag ? 1u : 0u);

    const uint32_t codedW = mbW * 16u;
    const uint32_t codedH = (2u - frameMbsOnly) * mbH * 16u;
    const uint32_t cropUnitX = 2u;
    const uint32_t cropUnitY = 2u * (2u - frameMbsOnly);
    const uint32_t cropRight = (displayW > 0u && displayW < codedW) ? ((codedW - displayW) / cropUnitX) : 0u;
    const uint32_t cropBottom = (displayH > 0u && displayH < codedH) ? ((codedH - displayH) / cropUnitY) : 0u;
    if (cropRight || cropBottom) {
        bw.WriteBit(1u);
        bw.WriteUe(0u);
        bw.WriteUe(cropRight);
        bw.WriteUe(0u);
        bw.WriteUe(cropBottom);
    } else {
        bw.WriteBit(0u);
    }
    bw.WriteBit(0u); // vui_parameters_present_flag
    bw.WriteRbspTrailingBits();
    outRbsp.swap(bw.buf);
}

static inline void EpiH264BuildPpsRbsp(const EpiDxvaPicParamsH264& pp, const EpiDxvaQmatrixH264* qm,
                                        uint32_t ppsId, bool highProfile, bool emitScaling,
                                        std::vector<uint8_t>& outRbsp)
{
    EpiH264BitWriter bw;
    bw.WriteUe(ppsId);
    bw.WriteUe(0u); // seq_parameter_set_id
    bw.WriteBit(pp.entropy_coding_mode_flag ? 1u : 0u);
    bw.WriteBit(pp.pic_order_present_flag ? 1u : 0u);
    bw.WriteUe(0u); // num_slice_groups_minus1
    bw.WriteUe(pp.num_ref_idx_l0_active_minus1);
    bw.WriteUe(pp.num_ref_idx_l1_active_minus1);
    bw.WriteBit(pp.weighted_pred_flag ? 1u : 0u);
    bw.WriteBits(pp.weighted_bipred_idc, 2);
    bw.WriteSe(pp.pic_init_qp_minus26);
    bw.WriteSe(pp.pic_init_qs_minus26);
    bw.WriteSe(pp.chroma_qp_index_offset);
    bw.WriteBit(pp.deblocking_filter_control_present_flag ? 1u : 0u);
    bw.WriteBit(pp.constrained_intra_pred_flag ? 1u : 0u);
    bw.WriteBit(pp.redundant_pic_cnt_present_flag ? 1u : 0u);
    if (highProfile || emitScaling) {
        bw.WriteBit(pp.transform_8x8_mode_flag ? 1u : 0u);
        bw.WriteBit((emitScaling && qm) ? 1u : 0u);
        if (emitScaling && qm) {
            const int listCount = pp.transform_8x8_mode_flag ? 8 : 6;
            for (int i = 0; i < listCount; ++i) {
                bw.WriteBit(1u);
                if (i < 6) EpiH264WriteScalingList(bw, qm->bScalingLists4x4[i], 16);
                else EpiH264WriteScalingList(bw, qm->bScalingLists8x8[i - 6], 64);
            }
        }
        bw.WriteSe(pp.second_chroma_qp_index_offset);
    }
    bw.WriteRbspTrailingBits();
    outRbsp.swap(bw.buf);
}

class EpiH264DxvaAssembler {
public:
    std::vector<uint8_t> lastSps;
    std::vector<uint8_t> lastPps;
    bool hasEmitted = false;

    void Reset()
    {
        lastSps.clear();
        lastPps.clear();
        hasEmitted = false;
    }

    bool Assemble(const EpiDxvaPicParamsH264& pp,
                  const EpiDxvaQmatrixH264* qm,
                  const EpiDxvaSliceH264Short* slices,
                  size_t sliceCount,
                  const uint8_t* bsData,
                  size_t bsSize,
                  uint32_t displayW,
                  uint32_t displayH,
                  std::vector<uint8_t>& outAnnexB,
                  bool* outEmittedSpsPps = nullptr,
                  bool* outIsIdr = nullptr)
    {
        outAnnexB.clear();
        if (outEmittedSpsPps) *outEmittedSpsPps = false;
        if (outIsIdr) *outIsIdr = false;
        if (!slices || sliceCount == 0u || !bsData || bsSize == 0u) return false;

        EpiH264SliceHeaderInfo firstSh = {};
        bool isIdr = (pp.IntraPicFlag != 0u);
        for (size_t i = 0; i < sliceCount; ++i) {
            const uint32_t loc = slices[i].BSNALunitDataLocation;
            const uint32_t len = slices[i].SliceBytesInBuffer;
            if (loc >= bsSize || len == 0u) continue;
            const size_t avail = std::min<size_t>(len, bsSize - loc);
            const EpiH264SliceHeaderInfo sh = EpiH264ParseSliceHeader(bsData + loc, avail);
            if (sh.valid) {
                if (!firstSh.valid) firstSh = sh;
                if (sh.nalUnitType == 5u) isIdr = true;
            }
        }
        const uint32_t ppsId = firstSh.valid ? firstSh.ppsId : 0u;
        const bool emitScaling = (qm != nullptr) && !EpiH264IsFlatScalingList(qm);
        const bool highProfile = pp.transform_8x8_mode_flag != 0u ||
                                 pp.second_chroma_qp_index_offset != pp.chroma_qp_index_offset ||
                                 emitScaling ||
                                 pp.bit_depth_luma_minus8 != 0u ||
                                 pp.bit_depth_chroma_minus8 != 0u;

        std::vector<uint8_t> spsRbsp, ppsRbsp;
        EpiH264BuildSpsRbsp(pp, displayW, displayH, highProfile, spsRbsp);
        EpiH264BuildPpsRbsp(pp, qm, ppsId, highProfile, emitScaling, ppsRbsp);

        const bool needHeaders = !hasEmitted || isIdr || spsRbsp != lastSps || ppsRbsp != lastPps;
        if (needHeaders) {
            EpiH264EmitAnnexBNalu(outAnnexB, 0x67u, spsRbsp.data(), spsRbsp.size());
            EpiH264EmitAnnexBNalu(outAnnexB, 0x68u, ppsRbsp.data(), ppsRbsp.size());
            lastSps = std::move(spsRbsp);
            lastPps = std::move(ppsRbsp);
            hasEmitted = true;
        }
        if (outEmittedSpsPps) *outEmittedSpsPps = needHeaders;
        if (outIsIdr) *outIsIdr = isIdr;

        size_t emittedSlices = 0u;
        for (size_t i = 0; i < sliceCount; ++i) {
            const uint32_t loc = slices[i].BSNALunitDataLocation;
            const uint32_t len = slices[i].SliceBytesInBuffer;
            if (loc >= bsSize || len == 0u) continue;
            const size_t avail = std::min<size_t>(len, bsSize - loc);
            size_t scOff = 0u;
            EpiH264SkipStartCode(bsData + loc, avail, scOff);
            if (scOff >= avail) continue;
            outAnnexB.push_back(0x00u);
            outAnnexB.push_back(0x00u);
            outAnnexB.push_back(0x00u);
            outAnnexB.push_back(0x01u);
            outAnnexB.insert(outAnnexB.end(), bsData + loc + scOff, bsData + loc + avail);
            ++emittedSlices;
        }
        return emittedSlices > 0u;
    }
};
