// SPDX-License-Identifier: MIT
// Pure C++ HEVC (H.265) DXVA -> Annex-B VPS/SPS/PPS + slice assembler (ISO/IEC 23008-2).
// Converts DXVA_PicParams_HEVC + optional DXVA_Qmatrix_HEVC + DXVA_Slice_HEVC_Short[] + bitstream
// into a standards-compliant Annex-B access unit suitable for any hardware VPU decoder.
//
// Why short-term RPS inlining is required:
//   DXVA_PicParams_HEVC omits the SPS st_ref_pic_set(i) delta-POC arrays, while most real HEVC
//   bitstreams set short_term_ref_pic_set_sps_flag = 1 in slice headers. We synthesize SPS with
//   num_short_term_ref_pic_sets = 0 and rewrite each non-IDR slice header's short-term RPS up to
//   byte_alignment() to inline st_ref_pic_set(0) derived directly from CurrPicOrderCntVal,
//   PicOrderCntValList[15], RefPicList[15], RefPicSetStCurrBefore[8], and RefPicSetStCurrAfter[8],
//   leaving the byte-aligned CABAC slice_segment_data untouched.
//
// Wire structs are mirrored under #pragma pack(push, 1) to avoid Windows SDK dxva.h clang-cl shift error;
// exact sizeof() and offsetof() equality with Microsoft dxva.h is static_assert-verified in umd_vk_test.cxx.
#pragma once

#include "epiumd_vk_h264_dxva.h"

#pragma pack(push, 1)
struct EpiDxvaPicEntryHEVC {
    union {
        struct {
            uint8_t Index7Bits     : 7;
            uint8_t AssociatedFlag : 1;
        };
        uint8_t bPicEntry;
    };
};

struct EpiDxvaPicParamsHEVC {
    uint16_t PicWidthInMinCbsY;
    uint16_t PicHeightInMinCbsY;
    union {
        struct {
            uint16_t chroma_format_idc                 : 2;
            uint16_t separate_colour_plane_flag        : 1;
            uint16_t bit_depth_luma_minus8             : 3;
            uint16_t bit_depth_chroma_minus8           : 3;
            uint16_t log2_max_pic_order_cnt_lsb_minus4 : 4;
            uint16_t NoPicReorderingFlag               : 1;
            uint16_t NoBiPredFlag                      : 1;
            uint16_t ReservedBits1                     : 1;
        };
        uint16_t wFormatAndSequenceInfoFlags;
    };
    EpiDxvaPicEntryHEVC CurrPic;
    uint8_t  sps_max_dec_pic_buffering_minus1;
    uint8_t  log2_min_luma_coding_block_size_minus3;
    uint8_t  log2_diff_max_min_luma_coding_block_size;
    uint8_t  log2_min_transform_block_size_minus2;
    uint8_t  log2_diff_max_min_transform_block_size;
    uint8_t  max_transform_hierarchy_depth_inter;
    uint8_t  max_transform_hierarchy_depth_intra;
    uint8_t  num_short_term_ref_pic_sets;
    uint8_t  num_long_term_ref_pics_sps;
    uint8_t  num_ref_idx_l0_default_active_minus1;
    uint8_t  num_ref_idx_l1_default_active_minus1;
    int8_t   init_qp_minus26;
    uint8_t  ucNumDeltaPocsOfRefRpsIdx;
    uint16_t wNumBitsForShortTermRPSInSlice;
    uint16_t ReservedBits2;
    union {
        struct {
            uint32_t scaling_list_enabled_flag                    : 1;
            uint32_t amp_enabled_flag                             : 1;
            uint32_t sample_adaptive_offset_enabled_flag          : 1;
            uint32_t pcm_enabled_flag                             : 1;
            uint32_t pcm_sample_bit_depth_luma_minus1             : 4;
            uint32_t pcm_sample_bit_depth_chroma_minus1           : 4;
            uint32_t log2_min_pcm_luma_coding_block_size_minus3   : 2;
            uint32_t log2_diff_max_min_pcm_luma_coding_block_size : 2;
            uint32_t pcm_loop_filter_disabled_flag                : 1;
            uint32_t long_term_ref_pics_present_flag              : 1;
            uint32_t sps_temporal_mvp_enabled_flag                : 1;
            uint32_t strong_intra_smoothing_enabled_flag          : 1;
            uint32_t dependent_slice_segments_enabled_flag        : 1;
            uint32_t output_flag_present_flag                     : 1;
            uint32_t num_extra_slice_header_bits                  : 3;
            uint32_t sign_data_hiding_enabled_flag                : 1;
            uint32_t cabac_init_present_flag                      : 1;
            uint32_t ReservedBits3                                : 5;
        };
        uint32_t dwCodingParamToolFlags;
    };
    union {
        struct {
            uint32_t constrained_intra_pred_flag                 : 1;
            uint32_t transform_skip_enabled_flag                 : 1;
            uint32_t cu_qp_delta_enabled_flag                    : 1;
            uint32_t pps_slice_chroma_qp_offsets_present_flag    : 1;
            uint32_t weighted_pred_flag                          : 1;
            uint32_t weighted_bipred_flag                        : 1;
            uint32_t transquant_bypass_enabled_flag              : 1;
            uint32_t tiles_enabled_flag                          : 1;
            uint32_t entropy_coding_sync_enabled_flag            : 1;
            uint32_t uniform_spacing_flag                        : 1;
            uint32_t loop_filter_across_tiles_enabled_flag       : 1;
            uint32_t pps_loop_filter_across_slices_enabled_flag  : 1;
            uint32_t deblocking_filter_override_enabled_flag     : 1;
            uint32_t pps_deblocking_filter_disabled_flag         : 1;
            uint32_t lists_modification_present_flag             : 1;
            uint32_t slice_segment_header_extension_present_flag : 1;
            uint32_t IrapPicFlag                                 : 1;
            uint32_t IdrPicFlag                                  : 1;
            uint32_t IntraPicFlag                                : 1;
            uint32_t ReservedBits4                               : 13;
        };
        uint32_t dwCodingSettingPicturePropertyFlags;
    };
    int8_t   pps_cb_qp_offset;
    int8_t   pps_cr_qp_offset;
    uint8_t  num_tile_columns_minus1;
    uint8_t  num_tile_rows_minus1;
    uint16_t column_width_minus1[19];
    uint16_t row_height_minus1[21];
    uint8_t  diff_cu_qp_delta_depth;
    int8_t   pps_beta_offset_div2;
    int8_t   pps_tc_offset_div2;
    uint8_t  log2_parallel_merge_level_minus2;
    int32_t  CurrPicOrderCntVal;
    EpiDxvaPicEntryHEVC RefPicList[15];
    uint8_t  ReservedBits5;
    int32_t  PicOrderCntValList[15];
    uint8_t  RefPicSetStCurrBefore[8];
    uint8_t  RefPicSetStCurrAfter[8];
    uint8_t  RefPicSetLtCurr[8];
    union {
        struct {
            uint16_t EncoderBitrateHint : 8;
            uint16_t EncoderQualityHint : 5;
            uint16_t ContentAwareHint   : 3;
        };
        uint16_t ReservedBits6;
    };
    uint16_t ReservedBits7;
    uint32_t StatusReportFeedbackNumber;
};

struct EpiDxvaQmatrixHEVC {
    uint8_t ucScalingLists0[6][16];
    uint8_t ucScalingLists1[6][64];
    uint8_t ucScalingLists2[6][64];
    uint8_t ucScalingLists3[2][64];
    uint8_t ucScalingListDCCoefSizeID2[6];
    uint8_t ucScalingListDCCoefSizeID3[2];
};

struct EpiDxvaSliceShort {
    uint32_t BSNALunitDataLocation;
    uint32_t SliceBytesInBuffer;
    uint16_t wBadSliceChopping;
};
#pragma pack(pop)

// Emulation-prevention-aware bit reader that records the exact raw byte offset and zero-run state
// at the end of each consumed RBSP byte so byte-aligned CABAC payloads can be spliced without copying.
class EpiHevcRawBitReader {
public:
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t bytePos = 0;
    int bitPos = 0;
    int zeroCount = 0;
    uint8_t curByte = 0;
    bool hasByte = false;
    bool eof = false;
    size_t curByteRawEnd = 0;
    int curByteZeroCountAfter = 0;

    EpiHevcRawBitReader(const uint8_t* d, size_t s) : data(d), size(s) {}

    bool NextRbspByte(uint8_t& out)
    {
        while (bytePos < size) {
            const uint8_t b = data[bytePos++];
            if (zeroCount == 2 && b == 0x03u) {
                zeroCount = 0;
                continue;
            }
            if (b == 0x00u) ++zeroCount;
            else zeroCount = 0;
            out = b;
            curByteRawEnd = bytePos;
            curByteZeroCountAfter = zeroCount;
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

    uint32_t CopyBit(EpiH264BitWriter& bw)
    {
        const uint32_t b = ReadBit();
        bw.WriteBit(b);
        return b;
    }

    uint32_t CopyBits(EpiH264BitWriter& bw, int count)
    {
        uint32_t v = 0u;
        for (int i = 0; i < count; ++i) v = (v << 1) | CopyBit(bw);
        return v;
    }

    uint32_t CopyUe(EpiH264BitWriter& bw)
    {
        int zeros = 0;
        while (!eof && CopyBit(bw) == 0u && zeros < 31) ++zeros;
        if (zeros == 0) return 0u;
        return ((1u << zeros) - 1u) + CopyBits(bw, zeros);
    }

    int32_t CopySe(EpiH264BitWriter& bw)
    {
        const uint32_t code = CopyUe(bw);
        const int32_t mag = (int32_t)((code + 1u) >> 1);
        return (code & 1u) ? mag : -mag;
    }
};

struct EpiHevcSliceHeaderInfo {
    bool valid = false;
    uint8_t nalHdr0 = 0;
    uint8_t nalHdr1 = 0;
    uint8_t nalUnitType = 0;
    bool firstSliceInPic = false;
    uint32_t ppsId = 0;
};

struct EpiHevcStRpsEntry {
    int64_t deltaPoc = 0;
    bool used = false;
};

static inline int EpiHevcCeilLog2(uint32_t v)
{
    if (v <= 1u) return 0;
    int r = 0;
    uint32_t x = v - 1u;
    while (x > 0u) { ++r; x >>= 1; }
    return r;
}

static inline uint32_t EpiHevcCodedWidth(const EpiDxvaPicParamsHEVC& pp)
{
    const uint32_t log2MinCb = (uint32_t)pp.log2_min_luma_coding_block_size_minus3 + 3u;
    return (uint32_t)pp.PicWidthInMinCbsY << std::min<uint32_t>(log2MinCb, 6u);
}

static inline uint32_t EpiHevcCodedHeight(const EpiDxvaPicParamsHEVC& pp)
{
    const uint32_t log2MinCb = (uint32_t)pp.log2_min_luma_coding_block_size_minus3 + 3u;
    return (uint32_t)pp.PicHeightInMinCbsY << std::min<uint32_t>(log2MinCb, 6u);
}

static inline uint8_t EpiHevcPickLevelIdc(uint32_t codedW, uint32_t codedH)
{
    struct LevelEntry { uint8_t idc; uint64_t maxLumaPs; };
    static const LevelEntry kLevels[] = {
        { 90u,    552960ULL }, // 3.0
        { 93u,    983040ULL }, // 3.1 (720p)
        { 120u,  2228224ULL }, // 4.0 (1080p)
        { 123u,  2228224ULL }, // 4.1
        { 150u,  8912896ULL }, // 5.0 (4K)
        { 153u,  8912896ULL }, // 5.1
        { 156u,  8912896ULL }, // 5.2
        { 180u, 35651584ULL }, // 6.0 (8K)
    };
    const uint64_t lumaPs = (uint64_t)codedW * (uint64_t)codedH;
    for (const auto& lv : kLevels) {
        if (lumaPs <= lv.maxLumaPs) return lv.idc;
    }
    return 180u;
}

static inline void EpiHevcEmitAnnexBNalu(std::vector<uint8_t>& out, uint8_t nalHdr0, uint8_t nalHdr1,
                                         const uint8_t* rbsp, size_t rbspLen)
{
    out.push_back(0x00u);
    out.push_back(0x00u);
    out.push_back(0x00u);
    out.push_back(0x01u);
    out.push_back(nalHdr0);
    out.push_back(nalHdr1);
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

static inline EpiHevcSliceHeaderInfo EpiHevcParseSliceHeaderPrefix(const uint8_t* nalu, size_t len)
{
    EpiHevcSliceHeaderInfo info = {};
    size_t off = 0u;
    EpiH264SkipStartCode(nalu, len, off);
    if (off + 2u > len) return info;
    info.nalHdr0 = nalu[off];
    info.nalHdr1 = nalu[off + 1u];
    info.nalUnitType = (uint8_t)((info.nalHdr0 >> 1) & 0x3Fu);
    if (info.nalUnitType > 31u || off + 2u >= len) return info;

    EpiHevcRawBitReader br(nalu + off + 2u, len - (off + 2u));
    info.firstSliceInPic = (br.ReadBit() != 0u);
    if (info.nalUnitType >= 16u && info.nalUnitType <= 23u) {
        (void)br.ReadBit(); // no_output_of_prior_pics_flag
    }
    info.ppsId = br.ReadUe();
    info.valid = !br.eof && info.ppsId < 64u;
    return info;
}

static inline void EpiHevcWriteProfileTierLevel(EpiH264BitWriter& bw, uint8_t levelIdc)
{
    bw.WriteBits(0u, 2);           // general_profile_space
    bw.WriteBit(0u);               // general_tier_flag (Main tier)
    bw.WriteBits(1u, 5);           // general_profile_idc (Main = 1)
    bw.WriteBits(0x60000000u, 32); // compatible with Main (1) and Main 10 (2)
    bw.WriteBit(1u);               // general_progressive_source_flag
    bw.WriteBit(0u);               // general_interlaced_source_flag
    bw.WriteBit(1u);               // general_non_packed_constraint_flag
    bw.WriteBit(1u);               // general_frame_only_constraint_flag
    bw.WriteBits(0u, 12);          // general_reserved_zero_44bits (high 12)
    bw.WriteBits(0u, 32);          // general_reserved_zero_44bits (low 32)
    bw.WriteBits(levelIdc, 8);     // general_level_idc
}

static inline void EpiHevcWriteScalingListData(EpiH264BitWriter& bw, const EpiDxvaQmatrixHEVC& qm)
{
    for (int sizeId = 0; sizeId < 4; ++sizeId) {
        const int step = (sizeId == 3) ? 3 : 1;
        const int coefNum = (sizeId == 0) ? 16 : 64;
        for (int matrixId = 0; matrixId < 6; matrixId += step) {
            bw.WriteBit(1u); // scaling_list_pred_mode_flag = explicit coefficients
            int nextCoef = 8;
            if (sizeId >= 2) {
                const uint8_t dc = (sizeId == 2) ? qm.ucScalingListDCCoefSizeID2[matrixId]
                                                 : qm.ucScalingListDCCoefSizeID3[matrixId / 3];
                const int dcMinus8 = (int)dc - 8;
                bw.WriteSe(dcMinus8);
                nextCoef = (int)dc;
            }
            const uint8_t* list = nullptr;
            if (sizeId == 0) list = qm.ucScalingLists0[matrixId];
            else if (sizeId == 1) list = qm.ucScalingLists1[matrixId];
            else if (sizeId == 2) list = qm.ucScalingLists2[matrixId];
            else list = qm.ucScalingLists3[matrixId / 3];
            for (int i = 0; i < coefNum; ++i) {
                int delta = (int)list[i] - nextCoef;
                if (delta < -128) delta += 256;
                else if (delta > 127) delta -= 256;
                bw.WriteSe(delta);
                nextCoef = (nextCoef + delta + 256) & 0xFF;
            }
        }
    }
}

static inline void EpiHevcBuildVpsRbsp(const EpiDxvaPicParamsHEVC& pp, std::vector<uint8_t>& outRbsp)
{
    const uint32_t codedW = EpiHevcCodedWidth(pp);
    const uint32_t codedH = EpiHevcCodedHeight(pp);
    const uint8_t levelIdc = EpiHevcPickLevelIdc(codedW, codedH);
    const uint32_t maxDpbMinus1 = std::min<uint32_t>(pp.sps_max_dec_pic_buffering_minus1, 15u);

    EpiH264BitWriter bw;
    bw.WriteBits(0u, 4);      // vps_video_parameter_set_id
    bw.WriteBit(1u);          // vps_base_layer_internal_flag
    bw.WriteBit(1u);          // vps_base_layer_available_flag
    bw.WriteBits(0u, 6);      // vps_max_layers_minus1
    bw.WriteBits(0u, 3);      // vps_max_sub_layers_minus1
    bw.WriteBit(1u);          // vps_temporal_id_nesting_flag
    bw.WriteBits(0xFFFFu, 16);// vps_reserved_0xffff_16bits
    EpiHevcWriteProfileTierLevel(bw, levelIdc);
    bw.WriteBit(0u);          // vps_sub_layer_ordering_info_present_flag
    bw.WriteUe(maxDpbMinus1); // vps_max_dec_pic_buffering_minus1[0]
    bw.WriteUe(pp.NoPicReorderingFlag ? 0u : maxDpbMinus1); // vps_max_num_reorder_pics[0]
    bw.WriteUe(0u);           // vps_max_latency_increase_plus1[0]
    bw.WriteBits(0u, 6);      // vps_max_layer_id
    bw.WriteUe(0u);           // vps_num_layer_sets_minus1
    bw.WriteBit(0u);          // vps_timing_info_present_flag
    bw.WriteBit(0u);          // vps_extension_flag
    bw.WriteRbspTrailingBits();
    outRbsp.swap(bw.buf);
}

static inline void EpiHevcBuildSpsRbsp(const EpiDxvaPicParamsHEVC& pp, const EpiDxvaQmatrixHEVC* qm,
                                       uint32_t displayW, uint32_t displayH, std::vector<uint8_t>& outRbsp)
{
    const uint32_t codedW = EpiHevcCodedWidth(pp);
    const uint32_t codedH = EpiHevcCodedHeight(pp);
    const uint8_t levelIdc = EpiHevcPickLevelIdc(codedW, codedH);
    const uint32_t maxDpbMinus1 = std::min<uint32_t>(pp.sps_max_dec_pic_buffering_minus1, 15u);
    const uint32_t chroma = (uint32_t)pp.chroma_format_idc;
    const uint32_t pocBits = std::min<uint32_t>((uint32_t)pp.log2_max_pic_order_cnt_lsb_minus4 + 4u, 16u);

    EpiH264BitWriter bw;
    bw.WriteBits(0u, 4); // sps_video_parameter_set_id
    bw.WriteBits(0u, 3); // sps_max_sub_layers_minus1
    bw.WriteBit(1u);     // sps_temporal_id_nesting_flag
    EpiHevcWriteProfileTierLevel(bw, levelIdc);
    bw.WriteUe(0u);      // sps_seq_parameter_set_id
    bw.WriteUe(chroma);
    if (chroma == 3u) bw.WriteBit(pp.separate_colour_plane_flag ? 1u : 0u);
    bw.WriteUe(codedW);
    bw.WriteUe(codedH);

    const uint32_t subW = (chroma == 1u || chroma == 2u) ? 2u : 1u;
    const uint32_t subH = (chroma == 1u) ? 2u : 1u;
    const uint32_t cropRight = (displayW > 0u && displayW < codedW) ? ((codedW - displayW) / subW) : 0u;
    const uint32_t cropBottom = (displayH > 0u && displayH < codedH) ? ((codedH - displayH) / subH) : 0u;
    if (cropRight || cropBottom) {
        bw.WriteBit(1u); // conformance_window_flag
        bw.WriteUe(0u);
        bw.WriteUe(cropRight);
        bw.WriteUe(0u);
        bw.WriteUe(cropBottom);
    } else {
        bw.WriteBit(0u);
    }

    bw.WriteUe(pp.bit_depth_luma_minus8);
    bw.WriteUe(pp.bit_depth_chroma_minus8);
    bw.WriteUe(pp.log2_max_pic_order_cnt_lsb_minus4);
    bw.WriteBit(0u); // sps_sub_layer_ordering_info_present_flag
    bw.WriteUe(maxDpbMinus1);
    bw.WriteUe(pp.NoPicReorderingFlag ? 0u : maxDpbMinus1);
    bw.WriteUe(0u);
    bw.WriteUe(pp.log2_min_luma_coding_block_size_minus3);
    bw.WriteUe(pp.log2_diff_max_min_luma_coding_block_size);
    bw.WriteUe(pp.log2_min_transform_block_size_minus2);
    bw.WriteUe(pp.log2_diff_max_min_transform_block_size);
    bw.WriteUe(pp.max_transform_hierarchy_depth_inter);
    bw.WriteUe(pp.max_transform_hierarchy_depth_intra);

    bw.WriteBit(pp.scaling_list_enabled_flag ? 1u : 0u);
    if (pp.scaling_list_enabled_flag) {
        const bool hasQm = (qm != nullptr);
        bw.WriteBit(hasQm ? 1u : 0u); // sps_scaling_list_data_present_flag
        if (hasQm) EpiHevcWriteScalingListData(bw, *qm);
    }

    bw.WriteBit(pp.amp_enabled_flag ? 1u : 0u);
    bw.WriteBit(pp.sample_adaptive_offset_enabled_flag ? 1u : 0u);
    bw.WriteBit(pp.pcm_enabled_flag ? 1u : 0u);
    if (pp.pcm_enabled_flag) {
        bw.WriteBits(pp.pcm_sample_bit_depth_luma_minus1, 4);
        bw.WriteBits(pp.pcm_sample_bit_depth_chroma_minus1, 4);
        bw.WriteUe(pp.log2_min_pcm_luma_coding_block_size_minus3);
        bw.WriteUe(pp.log2_diff_max_min_pcm_luma_coding_block_size);
        bw.WriteBit(pp.pcm_loop_filter_disabled_flag ? 1u : 0u);
    }

    // Emit 0 short-term RPS entries in SPS; non-IDR slice headers are rewritten to inline st_ref_pic_set(0).
    bw.WriteUe(0u);

    bw.WriteBit(pp.long_term_ref_pics_present_flag ? 1u : 0u);
    if (pp.long_term_ref_pics_present_flag) {
        const uint32_t numLt = std::min<uint32_t>(pp.num_long_term_ref_pics_sps, 32u);
        bw.WriteUe(numLt);
        for (uint32_t i = 0u; i < numLt; ++i) {
            bw.WriteBits(0u, (int)pocBits); // lt_ref_pic_poc_lsb_sps
            bw.WriteBit(0u);                // used_by_curr_pic_lt_sps_flag
        }
    }

    bw.WriteBit(pp.sps_temporal_mvp_enabled_flag ? 1u : 0u);
    bw.WriteBit(pp.strong_intra_smoothing_enabled_flag ? 1u : 0u);
    bw.WriteBit(0u); // vui_parameters_present_flag
    bw.WriteBit(0u); // sps_extension_present_flag
    bw.WriteRbspTrailingBits();
    outRbsp.swap(bw.buf);
}

static inline void EpiHevcBuildPpsRbsp(const EpiDxvaPicParamsHEVC& pp, uint32_t ppsId, std::vector<uint8_t>& outRbsp)
{
    const bool deblockCtrl = pp.deblocking_filter_override_enabled_flag != 0u ||
                             pp.pps_deblocking_filter_disabled_flag != 0u ||
                             pp.pps_beta_offset_div2 != 0 ||
                             pp.pps_tc_offset_div2 != 0;

    EpiH264BitWriter bw;
    bw.WriteUe(ppsId);
    bw.WriteUe(0u); // pps_seq_parameter_set_id
    bw.WriteBit(pp.dependent_slice_segments_enabled_flag ? 1u : 0u);
    bw.WriteBit(pp.output_flag_present_flag ? 1u : 0u);
    bw.WriteBits(pp.num_extra_slice_header_bits, 3);
    bw.WriteBit(pp.sign_data_hiding_enabled_flag ? 1u : 0u);
    bw.WriteBit(pp.cabac_init_present_flag ? 1u : 0u);
    bw.WriteUe(std::min<uint32_t>(pp.num_ref_idx_l0_default_active_minus1, 14u));
    bw.WriteUe(std::min<uint32_t>(pp.num_ref_idx_l1_default_active_minus1, 14u));
    bw.WriteSe(pp.init_qp_minus26);
    bw.WriteBit(pp.constrained_intra_pred_flag ? 1u : 0u);
    bw.WriteBit(pp.transform_skip_enabled_flag ? 1u : 0u);
    bw.WriteBit(pp.cu_qp_delta_enabled_flag ? 1u : 0u);
    if (pp.cu_qp_delta_enabled_flag) bw.WriteUe(pp.diff_cu_qp_delta_depth);
    bw.WriteSe(pp.pps_cb_qp_offset);
    bw.WriteSe(pp.pps_cr_qp_offset);
    bw.WriteBit(pp.pps_slice_chroma_qp_offsets_present_flag ? 1u : 0u);
    bw.WriteBit(pp.weighted_pred_flag ? 1u : 0u);
    bw.WriteBit(pp.weighted_bipred_flag ? 1u : 0u);
    bw.WriteBit(pp.transquant_bypass_enabled_flag ? 1u : 0u);
    bw.WriteBit(pp.tiles_enabled_flag ? 1u : 0u);
    bw.WriteBit(pp.entropy_coding_sync_enabled_flag ? 1u : 0u);
    if (pp.tiles_enabled_flag) {
        const uint32_t colsM1 = std::min<uint32_t>(pp.num_tile_columns_minus1, 19u);
        const uint32_t rowsM1 = std::min<uint32_t>(pp.num_tile_rows_minus1, 21u);
        bw.WriteUe(colsM1);
        bw.WriteUe(rowsM1);
        bw.WriteBit(pp.uniform_spacing_flag ? 1u : 0u);
        if (!pp.uniform_spacing_flag) {
            for (uint32_t i = 0u; i < colsM1; ++i) bw.WriteUe(pp.column_width_minus1[i]);
            for (uint32_t i = 0u; i < rowsM1; ++i) bw.WriteUe(pp.row_height_minus1[i]);
        }
        bw.WriteBit(pp.loop_filter_across_tiles_enabled_flag ? 1u : 0u);
    }
    bw.WriteBit(pp.pps_loop_filter_across_slices_enabled_flag ? 1u : 0u);
    bw.WriteBit(deblockCtrl ? 1u : 0u);
    if (deblockCtrl) {
        bw.WriteBit(pp.deblocking_filter_override_enabled_flag ? 1u : 0u);
        bw.WriteBit(pp.pps_deblocking_filter_disabled_flag ? 1u : 0u);
        if (!pp.pps_deblocking_filter_disabled_flag) {
            bw.WriteSe(pp.pps_beta_offset_div2);
            bw.WriteSe(pp.pps_tc_offset_div2);
        }
    }
    bw.WriteBit(0u); // pps_scaling_list_data_present_flag (custom lists go in SPS)
    bw.WriteBit(pp.lists_modification_present_flag ? 1u : 0u);
    bw.WriteUe(pp.log2_parallel_merge_level_minus2);
    bw.WriteBit(pp.slice_segment_header_extension_present_flag ? 1u : 0u);
    bw.WriteBit(0u); // pps_extension_present_flag
    bw.WriteRbspTrailingBits();
    outRbsp.swap(bw.buf);
}

// Builds sorted negative (descending: -1, -2, ...) and positive (ascending: +1, +2, ...) short-term RPS arrays
// from DXVA_PicParams_HEVC. Short-term DPB entries not listed in StCurrBefore/StCurrAfter are emitted with
// used_by_curr_pic=0 so hardware decoders preserve StFoll reference pictures in the DPB across B-frame pyramids.
static inline uint32_t EpiHevcCollectStRps(const EpiDxvaPicParamsHEVC& pp,
                                           std::vector<EpiHevcStRpsEntry>& outNeg,
                                           std::vector<EpiHevcStRpsEntry>& outPos,
                                           uint32_t* outLtCurrCount = nullptr)
{
    outNeg.clear();
    outPos.clear();
    bool isStUsed[15] = {};
    bool isLtCurr[15] = {};
    for (int k = 0; k < 8; ++k) {
        const uint8_t ib = pp.RefPicSetStCurrBefore[k];
        if (ib < 15u) isStUsed[ib] = true;
        const uint8_t ia = pp.RefPicSetStCurrAfter[k];
        if (ia < 15u) isStUsed[ia] = true;
        const uint8_t il = pp.RefPicSetLtCurr[k];
        if (il < 15u) isLtCurr[il] = true;
    }

    uint32_t ltCurrCount = 0u;
    for (int i = 0; i < 15; ++i) {
        if (pp.RefPicList[i].bPicEntry == 0xFFu) continue;
        if (isLtCurr[i]) {
            ++ltCurrCount;
            continue;
        }
        if (pp.RefPicList[i].AssociatedFlag != 0u) continue; // long-term ref (LtFoll)
        const int64_t delta = (int64_t)pp.PicOrderCntValList[i] - (int64_t)pp.CurrPicOrderCntVal;
        if (delta == 0) continue;
        const bool used = isStUsed[i];
        auto& list = (delta < 0) ? outNeg : outPos;
        bool merged = false;
        for (auto& e : list) {
            if (e.deltaPoc == delta) {
                e.used = e.used || used;
                merged = true;
                break;
            }
        }
        if (!merged) list.push_back({ delta, used });
    }

    // S0: descending (closest negative to 0 first, e.g. -1, -2, -4).
    std::sort(outNeg.begin(), outNeg.end(),
              [](const EpiHevcStRpsEntry& a, const EpiHevcStRpsEntry& b) { return a.deltaPoc > b.deltaPoc; });
    // S1: ascending (closest positive to 0 first, e.g. +1, +2, +4).
    std::sort(outPos.begin(), outPos.end(),
              [](const EpiHevcStRpsEntry& a, const EpiHevcStRpsEntry& b) { return a.deltaPoc < b.deltaPoc; });

    // Enforce NumDeltaPocs <= max(sps_max_dec_pic_buffering_minus1, usedCount), dropping farthest unused StFoll first.
    const size_t cap = std::min<size_t>(15u, std::max<size_t>(pp.sps_max_dec_pic_buffering_minus1, 1u));
    while (outNeg.size() + outPos.size() > cap) {
        int dropSide = -1;
        int64_t maxAbs = -1;
        if (!outNeg.empty() && !outNeg.back().used && -outNeg.back().deltaPoc > maxAbs) {
            maxAbs = -outNeg.back().deltaPoc;
            dropSide = 0;
        }
        if (!outPos.empty() && !outPos.back().used && outPos.back().deltaPoc > maxAbs) {
            dropSide = 1;
        }
        if (dropSide == 0) outNeg.pop_back();
        else if (dropSide == 1) outPos.pop_back();
        else break;
    }

    uint32_t stCurrCount = 0u;
    for (const auto& e : outNeg) if (e.used) ++stCurrCount;
    for (const auto& e : outPos) if (e.used) ++stCurrCount;
    if (outLtCurrCount) *outLtCurrCount = ltCurrCount;
    return stCurrCount + ltCurrCount;
}

static inline void EpiHevcWriteInlineStRps(EpiH264BitWriter& bw,
                                           const std::vector<EpiHevcStRpsEntry>& neg,
                                           const std::vector<EpiHevcStRpsEntry>& pos)
{
    bw.WriteUe((uint32_t)neg.size());
    bw.WriteUe((uint32_t)pos.size());
    int64_t prev = 0;
    for (const auto& e : neg) {
        const int64_t diff = (prev - e.deltaPoc) - 1;
        bw.WriteUe(diff > 0 ? (uint32_t)diff : 0u);
        bw.WriteBit(e.used ? 1u : 0u);
        prev = e.deltaPoc;
    }
    prev = 0;
    for (const auto& e : pos) {
        const int64_t diff = (e.deltaPoc - prev) - 1;
        bw.WriteUe(diff > 0 ? (uint32_t)diff : 0u);
        bw.WriteBit(e.used ? 1u : 0u);
        prev = e.deltaPoc;
    }
}

static inline void EpiHevcEmitRbspWithEp(std::vector<uint8_t>& out, const uint8_t* rbsp, size_t len, int& zeroCount)
{
    for (size_t i = 0; i < len; ++i) {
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

// Rewrites a single Annex-B HEVC slice NALU (no start code, begins at 2-byte NAL header) when it uses
// short_term_ref_pic_set_sps_flag == 1 (or inter_ref_pic_set_prediction_flag == 1 / num_short_term_ref_pic_sets > 0).
// Returns true and populates outNalu (starting at 2-byte NAL header) if rewritten; returns false to emit verbatim.
static inline bool EpiHevcInlineSliceRps(const EpiDxvaPicParamsHEVC& pp,
                                         const uint8_t* nalu, size_t naluLen,
                                         std::vector<uint8_t>& outNalu,
                                         bool* outWasRewritten = nullptr)
{
    if (outWasRewritten) *outWasRewritten = false;
    if (!nalu || naluLen <= 2u) return false;

    const uint8_t nalHdr0 = nalu[0];
    const uint8_t nalHdr1 = nalu[1];
    const uint8_t nalUnitType = (uint8_t)((nalHdr0 >> 1) & 0x3Fu);
    // IDR slices carry no POC LSB or short-term RPS.
    if (nalUnitType > 31u || nalUnitType == 19u || nalUnitType == 20u) return false;
    // When original SPS already had 0 short-term RPS sets, slice headers already inline st_ref_pic_set(0).
    if (pp.num_short_term_ref_pic_sets == 0u) return false;

    const uint8_t* payload = nalu + 2u;
    const size_t payloadLen = naluLen - 2u;
    EpiHevcRawBitReader br(payload, payloadLen);
    EpiH264BitWriter bw;

    const uint32_t firstSlice = br.CopyBit(bw);
    if (nalUnitType >= 16u && nalUnitType <= 23u) {
        (void)br.CopyBit(bw); // no_output_of_prior_pics_flag
    }
    (void)br.CopyUe(bw); // slice_pic_parameter_set_id

    const uint32_t log2MinCb = (uint32_t)pp.log2_min_luma_coding_block_size_minus3 + 3u;
    const uint32_t log2Ctb = log2MinCb + (uint32_t)pp.log2_diff_max_min_luma_coding_block_size;
    const uint32_t ctbSize = 1u << std::min<uint32_t>(log2Ctb, 6u);
    const uint32_t picW = EpiHevcCodedWidth(pp);
    const uint32_t picH = EpiHevcCodedHeight(pp);
    const uint32_t picSizeInCtbs = ((picW + ctbSize - 1u) / ctbSize) * ((picH + ctbSize - 1u) / ctbSize);

    uint32_t dependentSlice = 0u;
    if (!firstSlice) {
        if (pp.dependent_slice_segments_enabled_flag) dependentSlice = br.CopyBit(bw);
        const int addrBits = EpiHevcCeilLog2(picSizeInCtbs);
        if (addrBits > 0) (void)br.CopyBits(bw, addrBits);
    }
    if (dependentSlice || br.eof) return false;

    for (uint32_t i = 0u; i < pp.num_extra_slice_header_bits; ++i) (void)br.CopyBit(bw);
    const uint32_t sliceType = br.CopyUe(bw); // H.265: 0=B, 1=P, 2=I
    if (sliceType > 2u || br.eof) return false;
    if (pp.output_flag_present_flag) (void)br.CopyBit(bw);
    const uint32_t chromaArrayType = pp.separate_colour_plane_flag ? 0u : (uint32_t)pp.chroma_format_idc;
    if (pp.separate_colour_plane_flag) (void)br.CopyBits(bw, 2);

    const uint32_t pocBits = std::min<uint32_t>((uint32_t)pp.log2_max_pic_order_cnt_lsb_minus4 + 4u, 16u);
    (void)br.CopyBits(bw, (int)pocBits); // slice_pic_order_cnt_lsb

    std::vector<EpiHevcStRpsEntry> neg, pos;
    uint32_t ltCurrFromPp = 0u;
    uint32_t numPicTotalCurr = EpiHevcCollectStRps(pp, neg, pos, &ltCurrFromPp);

    const uint32_t stRpsSpsFlag = br.ReadBit();
    bw.WriteBit(0u); // synthesized SPS has num_short_term_ref_pic_sets = 0
    if (stRpsSpsFlag) {
        const int idxBits = EpiHevcCeilLog2(pp.num_short_term_ref_pic_sets);
        if (idxBits > 0) (void)br.ReadBits(idxBits);
        EpiHevcWriteInlineStRps(bw, neg, pos);
    } else {
        // Original SPS had > 0 sets, so original inline st_ref_pic_set begins with inter_ref_pic_set_prediction_flag.
        const uint32_t interPred = br.ReadBit();
        if (!interPred) {
            // Drop inter_ref_pic_set_prediction_flag (absent when SPS num_short_term_ref_pic_sets == 0) and copy body.
            const uint32_t numNeg = br.CopyUe(bw);
            const uint32_t numPos = br.CopyUe(bw);
            if (numNeg > 16u || numPos > 16u || br.eof) return false;
            uint32_t stUsed = 0u;
            for (uint32_t i = 0u; i < numNeg; ++i) {
                (void)br.CopyUe(bw);
                stUsed += br.CopyBit(bw);
            }
            for (uint32_t i = 0u; i < numPos; ++i) {
                (void)br.CopyUe(bw);
                stUsed += br.CopyBit(bw);
            }
            numPicTotalCurr = stUsed + ltCurrFromPp;
        } else {
            // Skip inter-predicted RPS and emit explicit st_ref_pic_set(0).
            if (pp.wNumBitsForShortTermRPSInSlice > 1u) {
                for (uint32_t i = 1u; i < pp.wNumBitsForShortTermRPSInSlice; ++i) (void)br.ReadBit();
            } else {
                (void)br.ReadUe(); // delta_idx_minus1 (always present when stRpsIdx == num_sps)
                (void)br.ReadBit(); // delta_rps_sign
                (void)br.ReadUe(); // abs_delta_rps_minus1
                for (uint32_t j = 0u; j <= (uint32_t)pp.ucNumDeltaPocsOfRefRpsIdx; ++j) {
                    if (!br.ReadBit()) (void)br.ReadBit();
                }
            }
            EpiHevcWriteInlineStRps(bw, neg, pos);
        }
    }

    if (pp.long_term_ref_pics_present_flag) {
        uint32_t numLtSps = 0u;
        if (pp.num_long_term_ref_pics_sps > 0u) numLtSps = br.CopyUe(bw);
        const uint32_t numLtPics = br.CopyUe(bw);
        if (numLtSps > 32u || numLtPics > 32u || br.eof) return false;
        const int ltIdxBits = EpiHevcCeilLog2(pp.num_long_term_ref_pics_sps);
        for (uint32_t i = 0u; i < numLtSps + numLtPics; ++i) {
            if (i < numLtSps) {
                if (ltIdxBits > 0) (void)br.CopyBits(bw, ltIdxBits);
            } else {
                (void)br.CopyBits(bw, (int)pocBits); // poc_lsb_lt
                (void)br.CopyBit(bw);                // used_by_curr_pic_lt_flag
            }
            if (br.CopyBit(bw)) (void)br.CopyUe(bw); // delta_poc_msb_present_flag / cycle
        }
    }

    uint32_t sliceTemporalMvp = 0u;
    if (pp.sps_temporal_mvp_enabled_flag) sliceTemporalMvp = br.CopyBit(bw);

    uint32_t sliceSaoLuma = 0u, sliceSaoChroma = 0u;
    if (pp.sample_adaptive_offset_enabled_flag) {
        sliceSaoLuma = br.CopyBit(bw);
        if (chromaArrayType != 0u) sliceSaoChroma = br.CopyBit(bw);
    }

    if (sliceType == 0u || sliceType == 1u) { // B or P
        uint32_t numRefL0M1 = std::min<uint32_t>(pp.num_ref_idx_l0_default_active_minus1, 14u);
        uint32_t numRefL1M1 = std::min<uint32_t>(pp.num_ref_idx_l1_default_active_minus1, 14u);
        if (br.CopyBit(bw)) { // num_ref_idx_active_override_flag
            numRefL0M1 = br.CopyUe(bw);
            if (sliceType == 0u) numRefL1M1 = br.CopyUe(bw);
            if (numRefL0M1 > 14u || numRefL1M1 > 14u || br.eof) return false;
        }
        if (pp.lists_modification_present_flag && numPicTotalCurr > 1u) {
            const int entryBits = EpiHevcCeilLog2(numPicTotalCurr);
            if (br.CopyBit(bw)) { // ref_pic_list_modification_flag_l0
                for (uint32_t i = 0u; i <= numRefL0M1; ++i) (void)br.CopyBits(bw, entryBits);
            }
            if (sliceType == 0u && br.CopyBit(bw)) { // ref_pic_list_modification_flag_l1
                for (uint32_t i = 0u; i <= numRefL1M1; ++i) (void)br.CopyBits(bw, entryBits);
            }
        }
        if (sliceType == 0u) (void)br.CopyBit(bw); // mvd_l1_zero_flag
        if (pp.cabac_init_present_flag) (void)br.CopyBit(bw);
        if (sliceTemporalMvp) {
            uint32_t collFromL0 = 1u;
            if (sliceType == 0u) collFromL0 = br.CopyBit(bw);
            if ((collFromL0 && numRefL0M1 > 0u) || (!collFromL0 && numRefL1M1 > 0u)) {
                (void)br.CopyUe(bw); // collocated_ref_idx
            }
        }
        if ((pp.weighted_pred_flag && sliceType == 1u) || (pp.weighted_bipred_flag && sliceType == 0u)) {
            (void)br.CopyUe(bw); // luma_log2_weight_denom
            if (chromaArrayType != 0u) (void)br.CopySe(bw); // delta_chroma_log2_weight_denom
            auto copyPredWeights = [&](uint32_t numRefM1) {
                uint8_t lw[15] = {}, cw[15] = {};
                for (uint32_t i = 0u; i <= numRefM1; ++i) lw[i] = (uint8_t)br.CopyBit(bw);
                if (chromaArrayType != 0u) {
                    for (uint32_t i = 0u; i <= numRefM1; ++i) cw[i] = (uint8_t)br.CopyBit(bw);
                }
                for (uint32_t i = 0u; i <= numRefM1; ++i) {
                    if (lw[i]) { (void)br.CopySe(bw); (void)br.CopySe(bw); }
                    if (cw[i]) {
                        (void)br.CopySe(bw); (void)br.CopySe(bw);
                        (void)br.CopySe(bw); (void)br.CopySe(bw);
                    }
                }
            };
            copyPredWeights(numRefL0M1);
            if (sliceType == 0u) copyPredWeights(numRefL1M1);
        }
        (void)br.CopyUe(bw); // five_minus_max_num_merge_cand
    }

    (void)br.CopySe(bw); // slice_qp_delta
    if (pp.pps_slice_chroma_qp_offsets_present_flag) {
        (void)br.CopySe(bw); // slice_cb_qp_offset
        (void)br.CopySe(bw); // slice_cr_qp_offset
    }
    uint32_t deblockOverride = 0u;
    if (pp.deblocking_filter_override_enabled_flag) deblockOverride = br.CopyBit(bw);
    uint32_t sliceDeblockDisabled = pp.pps_deblocking_filter_disabled_flag;
    if (deblockOverride) {
        sliceDeblockDisabled = br.CopyBit(bw);
        if (!sliceDeblockDisabled) {
            (void)br.CopySe(bw); // slice_beta_offset_div2
            (void)br.CopySe(bw); // slice_tc_offset_div2
        }
    }
    if (pp.pps_loop_filter_across_slices_enabled_flag &&
        (sliceSaoLuma || sliceSaoChroma || !sliceDeblockDisabled)) {
        (void)br.CopyBit(bw); // slice_loop_filter_across_slices_enabled_flag
    }

    if (pp.tiles_enabled_flag || pp.entropy_coding_sync_enabled_flag) {
        const uint32_t numEp = br.CopyUe(bw);
        if (numEp > 4096u || br.eof) return false;
        if (numEp > 0u) {
            const uint32_t offLenM1 = br.CopyUe(bw);
            if (offLenM1 > 31u || br.eof) return false;
            for (uint32_t i = 0u; i < numEp; ++i) (void)br.CopyBits(bw, (int)(offLenM1 + 1u));
        }
    }

    if (pp.slice_segment_header_extension_present_flag) {
        const uint32_t extLen = br.CopyUe(bw);
        if (extLen > 1024u || br.eof) return false;
        for (uint32_t i = 0u; i < extLen; ++i) (void)br.CopyBits(bw, 8);
    }

    // Verify original byte_alignment() (`1` followed by `0`s to byte boundary).
    if (br.eof || br.ReadBit() != 1u) return false;
    while (br.hasByte) {
        if (br.ReadBit() != 0u) return false;
    }
    if (br.eof) return false;
    const size_t rawDataPos = br.curByteRawEnd;
    int origZeroCount = br.curByteZeroCountAfter;

    // Emit new byte_alignment() right before the untouched CABAC slice_segment_data.
    bw.WriteRbspTrailingBits();

    outNalu.clear();
    outNalu.reserve(naluLen + 64u);
    outNalu.push_back(nalHdr0);
    outNalu.push_back(nalHdr1);
    int newZeroCount = 0;
    EpiHevcEmitRbspWithEp(outNalu, bw.buf.data(), bw.buf.size(), newZeroCount);

    // Re-sync emulation prevention across the header/payload seam; once zero-run states match,
    // the entire remaining CABAC payload is copied verbatim with zero per-byte overhead.
    size_t rawPos = rawDataPos;
    while (rawPos < payloadLen && origZeroCount != newZeroCount) {
        const uint8_t b = payload[rawPos++];
        if (origZeroCount == 2 && b == 0x03u) {
            origZeroCount = 0;
            continue;
        }
        origZeroCount = (b == 0x00u) ? (origZeroCount + 1) : 0;
        if (newZeroCount == 2 && b <= 0x03u) {
            outNalu.push_back(0x03u);
            newZeroCount = 0;
        }
        outNalu.push_back(b);
        newZeroCount = (b == 0x00u) ? (newZeroCount + 1) : 0;
    }
    if (rawPos < payloadLen) {
        outNalu.insert(outNalu.end(), payload + rawPos, payload + payloadLen);
    }
    if (outWasRewritten) *outWasRewritten = true;
    return true;
}

class EpiHevcDxvaAssembler {
public:
    std::vector<uint8_t> lastVps;
    std::vector<uint8_t> lastSps;
    std::vector<uint8_t> lastPps;
    std::vector<uint8_t> scratchSlice;
    bool hasEmitted = false;

    void Reset()
    {
        lastVps.clear();
        lastSps.clear();
        lastPps.clear();
        hasEmitted = false;
    }

    bool Assemble(const EpiDxvaPicParamsHEVC& pp,
                  const EpiDxvaQmatrixHEVC* qm,
                  const EpiDxvaSliceShort* slices,
                  size_t sliceCount,
                  const uint8_t* bsData,
                  size_t bsSize,
                  uint32_t displayW,
                  uint32_t displayH,
                  std::vector<uint8_t>& outAnnexB,
                  bool* outEmittedHeaders = nullptr,
                  bool* outIsIrap = nullptr)
    {
        outAnnexB.clear();
        if (outEmittedHeaders) *outEmittedHeaders = false;
        if (outIsIrap) *outIsIrap = false;
        if (!slices || sliceCount == 0u || !bsData || bsSize == 0u) return false;

        EpiHevcSliceHeaderInfo firstSh = {};
        bool isIrap = (pp.IrapPicFlag != 0u || pp.IdrPicFlag != 0u || pp.IntraPicFlag != 0u);
        for (size_t i = 0; i < sliceCount; ++i) {
            const uint32_t loc = slices[i].BSNALunitDataLocation;
            const uint32_t len = slices[i].SliceBytesInBuffer;
            if (loc >= bsSize || len == 0u) continue;
            const size_t avail = std::min<size_t>(len, bsSize - loc);
            const EpiHevcSliceHeaderInfo sh = EpiHevcParseSliceHeaderPrefix(bsData + loc, avail);
            if (sh.valid) {
                if (!firstSh.valid) firstSh = sh;
                if (sh.nalUnitType >= 16u && sh.nalUnitType <= 23u) isIrap = true;
            }
        }
        const uint32_t ppsId = firstSh.valid ? firstSh.ppsId : 0u;
        const EpiDxvaQmatrixHEVC* activeQm = (pp.scaling_list_enabled_flag && qm) ? qm : nullptr;

        std::vector<uint8_t> vpsRbsp, spsRbsp, ppsRbsp;
        EpiHevcBuildVpsRbsp(pp, vpsRbsp);
        EpiHevcBuildSpsRbsp(pp, activeQm, displayW, displayH, spsRbsp);
        EpiHevcBuildPpsRbsp(pp, ppsId, ppsRbsp);

        const bool needHeaders = !hasEmitted || isIrap ||
                                 vpsRbsp != lastVps || spsRbsp != lastSps || ppsRbsp != lastPps;
        if (needHeaders) {
            EpiHevcEmitAnnexBNalu(outAnnexB, 0x40u, 0x01u, vpsRbsp.data(), vpsRbsp.size()); // VPS (32)
            EpiHevcEmitAnnexBNalu(outAnnexB, 0x42u, 0x01u, spsRbsp.data(), spsRbsp.size()); // SPS (33)
            EpiHevcEmitAnnexBNalu(outAnnexB, 0x44u, 0x01u, ppsRbsp.data(), ppsRbsp.size()); // PPS (34)
            lastVps = std::move(vpsRbsp);
            lastSps = std::move(spsRbsp);
            lastPps = std::move(ppsRbsp);
            hasEmitted = true;
        }
        if (outEmittedHeaders) *outEmittedHeaders = needHeaders;
        if (outIsIrap) *outIsIrap = isIrap;

        size_t emittedSlices = 0u;
        for (size_t i = 0; i < sliceCount; ++i) {
            const uint32_t loc = slices[i].BSNALunitDataLocation;
            const uint32_t len = slices[i].SliceBytesInBuffer;
            if (loc >= bsSize || len == 0u) continue;
            const size_t avail = std::min<size_t>(len, bsSize - loc);
            size_t scOff = 0u;
            EpiH264SkipStartCode(bsData + loc, avail, scOff);
            if (scOff + 2u >= avail) continue;

            const uint8_t* nalu = bsData + loc + scOff;
            const size_t naluLen = avail - scOff;
            outAnnexB.push_back(0x00u);
            outAnnexB.push_back(0x00u);
            outAnnexB.push_back(0x00u);
            outAnnexB.push_back(0x01u);
            if (EpiHevcInlineSliceRps(pp, nalu, naluLen, scratchSlice)) {
                outAnnexB.insert(outAnnexB.end(), scratchSlice.begin(), scratchSlice.end());
            } else {
                outAnnexB.insert(outAnnexB.end(), nalu, nalu + naluLen);
            }
            ++emittedSlices;
        }
        return emittedSlices > 0u;
    }
};
