// SPDX-License-Identifier: MIT
// Arithmetic, bookkeeping and format tables of epiumd_vk.dll (umd_vk/epiumd_vk_util.h and epiumd_vk_fmt.h). Nothing
// here creates a D3D or Vulkan device.
#pragma warning(disable : 4201 4324 4471)
#include "../../src/epinephrine/umd_vk/epiumd_vk_fmt.h"
#include "../../src/epinephrine/umd_vk/epiumd_vk_alloc.h"
#include "../../src/epinephrine/umd_vk/epiumd_vk_video_backend.h"
#include "../../src/epinephrine/umd_vk/epiumd_vk_vpu_abi.h"
#include "../../src/epinephrine/umd_vk/epiumd_vk_h264_dxva.h"
#include "../../src/epinephrine/umd_vk/epiumd_vk_hevc_dxva.h"
#include <dxva.h>

static_assert(sizeof(EpiDxvaPicParamsH264) == sizeof(DXVA_PicParams_H264), "H264 PicParams size mismatch");
static_assert(offsetof(EpiDxvaPicParamsH264, RefFrameList) == offsetof(DXVA_PicParams_H264, RefFrameList), "RefFrameList offset");
static_assert(offsetof(EpiDxvaPicParamsH264, pic_init_qp_minus26) == offsetof(DXVA_PicParams_H264, pic_init_qp_minus26), "qp offset");
static_assert(offsetof(EpiDxvaPicParamsH264, SliceGroupMap) == offsetof(DXVA_PicParams_H264, SliceGroupMap), "SliceGroupMap offset");
static_assert(sizeof(EpiDxvaQmatrixH264) == sizeof(DXVA_Qmatrix_H264), "H264 Qmatrix size mismatch");
static_assert(sizeof(EpiDxvaSliceH264Short) == sizeof(DXVA_Slice_H264_Short), "H264 SliceShort size mismatch");
static_assert(sizeof(EpiDxvaPicParamsVP9) == sizeof(DXVA_PicParams_VP9), "VP9 PicParams size mismatch");
static_assert(offsetof(EpiDxvaPicParamsVP9, width) == offsetof(DXVA_PicParams_VP9, width), "VP9 width offset");
static_assert(offsetof(EpiDxvaPicParamsVP9, ref_frame_map) == offsetof(DXVA_PicParams_VP9, ref_frame_map), "VP9 ref_frame_map offset");
static_assert(offsetof(EpiDxvaPicParamsVP9, StatusReportFeedbackNumber) == offsetof(DXVA_PicParams_VP9, StatusReportFeedbackNumber), "VP9 status offset");

static_assert(sizeof(EpiDxvaPicEntryHEVC) == sizeof(DXVA_PicEntry_HEVC), "HEVC PicEntry size mismatch");
static_assert(sizeof(EpiDxvaPicParamsHEVC) == sizeof(DXVA_PicParams_HEVC), "HEVC PicParams size mismatch");
#define EPI_HEVC_OFF_CHECK(field) \
    static_assert(offsetof(EpiDxvaPicParamsHEVC, field) == offsetof(DXVA_PicParams_HEVC, field), "HEVC offset " #field)
EPI_HEVC_OFF_CHECK(PicWidthInMinCbsY);
EPI_HEVC_OFF_CHECK(PicHeightInMinCbsY);
EPI_HEVC_OFF_CHECK(wFormatAndSequenceInfoFlags);
EPI_HEVC_OFF_CHECK(CurrPic);
EPI_HEVC_OFF_CHECK(sps_max_dec_pic_buffering_minus1);
EPI_HEVC_OFF_CHECK(log2_min_luma_coding_block_size_minus3);
EPI_HEVC_OFF_CHECK(log2_diff_max_min_luma_coding_block_size);
EPI_HEVC_OFF_CHECK(log2_min_transform_block_size_minus2);
EPI_HEVC_OFF_CHECK(log2_diff_max_min_transform_block_size);
EPI_HEVC_OFF_CHECK(max_transform_hierarchy_depth_inter);
EPI_HEVC_OFF_CHECK(max_transform_hierarchy_depth_intra);
EPI_HEVC_OFF_CHECK(num_short_term_ref_pic_sets);
EPI_HEVC_OFF_CHECK(num_long_term_ref_pics_sps);
EPI_HEVC_OFF_CHECK(num_ref_idx_l0_default_active_minus1);
EPI_HEVC_OFF_CHECK(num_ref_idx_l1_default_active_minus1);
EPI_HEVC_OFF_CHECK(init_qp_minus26);
EPI_HEVC_OFF_CHECK(ucNumDeltaPocsOfRefRpsIdx);
EPI_HEVC_OFF_CHECK(wNumBitsForShortTermRPSInSlice);
EPI_HEVC_OFF_CHECK(ReservedBits2);
EPI_HEVC_OFF_CHECK(dwCodingParamToolFlags);
EPI_HEVC_OFF_CHECK(dwCodingSettingPicturePropertyFlags);
EPI_HEVC_OFF_CHECK(pps_cb_qp_offset);
EPI_HEVC_OFF_CHECK(pps_cr_qp_offset);
EPI_HEVC_OFF_CHECK(num_tile_columns_minus1);
EPI_HEVC_OFF_CHECK(num_tile_rows_minus1);
EPI_HEVC_OFF_CHECK(column_width_minus1);
EPI_HEVC_OFF_CHECK(row_height_minus1);
EPI_HEVC_OFF_CHECK(diff_cu_qp_delta_depth);
EPI_HEVC_OFF_CHECK(pps_beta_offset_div2);
EPI_HEVC_OFF_CHECK(pps_tc_offset_div2);
EPI_HEVC_OFF_CHECK(log2_parallel_merge_level_minus2);
EPI_HEVC_OFF_CHECK(CurrPicOrderCntVal);
EPI_HEVC_OFF_CHECK(RefPicList);
EPI_HEVC_OFF_CHECK(ReservedBits5);
EPI_HEVC_OFF_CHECK(PicOrderCntValList);
EPI_HEVC_OFF_CHECK(RefPicSetStCurrBefore);
EPI_HEVC_OFF_CHECK(RefPicSetStCurrAfter);
EPI_HEVC_OFF_CHECK(RefPicSetLtCurr);
EPI_HEVC_OFF_CHECK(ReservedBits6);
EPI_HEVC_OFF_CHECK(ReservedBits7);
EPI_HEVC_OFF_CHECK(StatusReportFeedbackNumber);
#undef EPI_HEVC_OFF_CHECK
static_assert(sizeof(EpiDxvaQmatrixHEVC) == sizeof(DXVA_Qmatrix_HEVC), "HEVC Qmatrix size mismatch");
static_assert(offsetof(EpiDxvaQmatrixHEVC, ucScalingLists1) == offsetof(DXVA_Qmatrix_HEVC, ucScalingLists1), "HEVC Qm1 offset");
static_assert(offsetof(EpiDxvaQmatrixHEVC, ucScalingLists2) == offsetof(DXVA_Qmatrix_HEVC, ucScalingLists2), "HEVC Qm2 offset");
static_assert(offsetof(EpiDxvaQmatrixHEVC, ucScalingLists3) == offsetof(DXVA_Qmatrix_HEVC, ucScalingLists3), "HEVC Qm3 offset");
static_assert(offsetof(EpiDxvaQmatrixHEVC, ucScalingListDCCoefSizeID2) == offsetof(DXVA_Qmatrix_HEVC, ucScalingListDCCoefSizeID2), "HEVC QmDC2 offset");
static_assert(offsetof(EpiDxvaQmatrixHEVC, ucScalingListDCCoefSizeID3) == offsetof(DXVA_Qmatrix_HEVC, ucScalingListDCCoefSizeID3), "HEVC QmDC3 offset");
static_assert(sizeof(EpiDxvaSliceShort) == sizeof(DXVA_Slice_HEVC_Short), "HEVC SliceShort size mismatch");
static_assert(offsetof(EpiDxvaSliceShort, SliceBytesInBuffer) == offsetof(DXVA_Slice_HEVC_Short, SliceBytesInBuffer), "HEVC SliceBytes offset");
static_assert(offsetof(EpiDxvaSliceShort, wBadSliceChopping) == offsetof(DXVA_Slice_HEVC_Short, wBadSliceChopping), "HEVC wBadSliceChopping offset");

#include <map>
#include <math.h>
#include <set>
#include <stdio.h>
#include <thread>
#include <vector>

static int g_Fails = 0, g_Checks = 0;
#define CHECK(cond) do { ++g_Checks; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); ++g_Fails; } } while (0)

// Bug 1: the Microsoft ABI makes bit-fields of enum type signed, so formats from 0x80 on filled the fields above them
// in the register that Turnip packs. Turnip now has no such bit-fields, and -Werror=signed-enum-bitfield keeps it so.
enum TestFormat { TEST_FMT_LOW = 0x30, TEST_FMT_32_32_32_32_FLOAT = 0x82 };
struct PackedFormat { enum TestFormat fmt : 8; enum TestFormat swap : 8; };
struct PlainFormat { enum TestFormat fmt; enum TestFormat swap; };
template <typename F> static uint32_t PackVertexDecode(TestFormat f)
{
    F n = {};
    n.fmt = f;
    return ((uint32_t)n.fmt << 20) | 5u;   // as A6XX_VFD_DECODE_INSTR
}
static void TestEnumBitfields()
{
    CHECK(PackVertexDecode<PlainFormat>(TEST_FMT_32_32_32_32_FLOAT) == ((0x82u << 20) | 5u));
    CHECK(PackVertexDecode<PlainFormat>(TEST_FMT_LOW) == ((0x30u << 20) | 5u));
    CHECK(PackVertexDecode<PackedFormat>(TEST_FMT_LOW) == ((0x30u << 20) | 5u));
    CHECK(PackVertexDecode<PackedFormat>(TEST_FMT_32_32_32_32_FLOAT) == (0xF8200000u | 5u));   // what went wrong
}

static void TestBindings()
{
    // All descriptors of a graphics pipeline, and all of a compute pipeline, need different numbers.
    const EpiVkStage gfx[] = { EpiVkStage::Vs, EpiVkStage::Ps, EpiVkStage::Gs, EpiVkStage::Hs, EpiVkStage::Ds };
    std::set<uint32_t> g, c;
    size_t ng = 0, nc = 0;
    const auto addStage = [](std::set<uint32_t>& s, size_t& n, EpiVkStage st) {
        for (uint32_t i = 0; i < EPI_VK_CB_SLOTS; ++i, ++n) s.insert(EpiVkBindingIndex(st, EpiVkBindingKind::Cbv, i));
        for (uint32_t i = 0; i < EPI_VK_SRV_SLOTS; ++i, ++n) s.insert(EpiVkBindingIndex(st, EpiVkBindingKind::SrvImage, i));
        for (uint32_t i = 0; i < EPI_VK_SMP_SLOTS; ++i, ++n) s.insert(EpiVkBindingIndex(st, EpiVkBindingKind::Sampler, i));
    };
    const auto addUavs = [](std::set<uint32_t>& s, size_t& n, EpiVkStage st) {
        for (uint32_t i = 0; i < EPI_VK_UAV_SLOTS; ++i, n += 2) {
            s.insert(EpiVkBindingIndex(st, EpiVkBindingKind::UavImage, i));
            s.insert(EpiVkBindingIndex(st, EpiVkBindingKind::UavCounter, i));
        }
    };
    for (EpiVkStage s : gfx) addStage(g, ng, s);
    addUavs(g, ng, EpiVkStage::Ps);
    addStage(c, nc, EpiVkStage::Cs);
    addUavs(c, nc, EpiVkStage::Cs);
    CHECK(g.size() == ng && *g.rbegin() < EPI_VK_BINDINGS);
    CHECK(c.size() == nc && *c.rbegin() < EPI_VK_BINDINGS);
    // The kind of a view does not change its number, and graphics stages share UAVs.
    CHECK(EpiVkBindingIndex(EpiVkStage::Ps, EpiVkBindingKind::SrvImage, 7) == EpiVkBindingIndex(EpiVkStage::Ps, EpiVkBindingKind::SrvStorageBuffer, 7));
    CHECK(EpiVkBindingIndex(EpiVkStage::Vs, EpiVkBindingKind::UavImage, 3) == EpiVkBindingIndex(EpiVkStage::Ps, EpiVkBindingKind::UavTexelBuffer, 3));
}

static void TestLayouts()
{
    // UploadSubresourceData used to ignore the depth pitch of 3D textures.
    CHECK(EpiVkSourceOffset(0, 3, 256, 4096, 16) == 768u);
    CHECK(EpiVkSourceOffset(2, 1, 256, 5000, 16) == 10256u);
    CHECK(EpiVkSourceOffset(2, 1, 256, 0, 16) == 2u * 256u * 16u + 256u);
    CHECK(EpiVkSourceOffset(3, 0, 1u << 20, 1u << 31, 2048) == 3ull << 31);   // no 32-bit overflow

    CHECK(EpiVkLinearPitch(100, 4) == 128u && EpiVkLinearPitch(128, 4) == 128u);
    CHECK(EpiVkLinearPitch(36, 12) == 36u);          // 64 is no multiple of 12
    CHECK(EpiVkLinearAlign(4) == 256u && EpiVkLinearAlign(12) % 12u == 0 && EpiVkLinearAlign(12) % 256u == 0);
    CHECK(EpiVkMipDim(5, 1) == 2u && EpiVkMipDim(5, 9) == 1u);

    // Subresources of a staging texture do not overlap and stay inside the buffer.
    const EpiVkLinearDesc descs[] = {
        { 37, 21, 1, 6, 3, 1, 1, 4 }, { 64, 64, 1, 7, 6, 4, 4, 8 }, { 33, 17, 9, 6, 1, 1, 1, 2 }, { 5, 3, 1, 1, 1, 1, 1, 12 },
        { 1, 1, 1, 1, 1, 4, 4, 16 }, { 100, 50, 1, 2, 2, 4, 4, 16 } };
    for (const EpiVkLinearDesc& d : descs) {
        uint64_t end = 0;
        for (uint32_t s = 0; s < d.mips * d.layers; ++s) {
            const EpiVkLinearSub l = EpiVkLinearSubresource(d, s);
            const uint32_t mip = s % d.mips;
            CHECK(l.offset >= end && l.offset % EpiVkLinearAlign(d.blockBytes) == 0 && l.offset % d.blockBytes == 0);
            CHECK(l.rowPitch >= (EpiVkMipDim(d.width, mip) + d.blockW - 1) / d.blockW * d.blockBytes && l.rowPitch % d.blockBytes == 0);
            CHECK(l.rows * d.blockH >= EpiVkMipDim(d.height, mip) && l.slices == EpiVkMipDim(d.depth, mip));
            CHECK(l.bytes == (uint64_t)l.slicePitch * l.slices);
            end = l.offset + l.bytes;
        }
        CHECK(EpiVkLinearTotal(d) >= end);
    }
}

static void TestBufferViews()
{
    // Structured buffers were addressed with the texel size of DXGI_FORMAT_UNKNOWN instead of their stride.
    CHECK(EpiVkViewElementBytes(false, true, 48, 4) == 48u);
    CHECK(EpiVkViewElementBytes(true, false, 48, 16) == 4u);
    CHECK(EpiVkViewElementBytes(false, false, 0, 16) == 16u);
    EpiVkByteRange r = EpiVkViewRange(2, 3, 48, 1000);
    CHECK(r.offset == 96u && r.bytes == 144u);
    r = EpiVkViewRange(2, 100, 48, 1000);
    CHECK(r.offset == 96u && r.bytes == 904u);
    r = EpiVkViewRange(30, 1, 48, 1000);
    CHECK(r.bytes == 0u);
    r = EpiVkViewRange(0xFFFFFFFFu, 0xFFFFFFFFu, 16, 1000);
    CHECK(r.bytes == 0u);
}

// The slices of a dynamic buffer: no slice may come back while the command buffer that uses it is still being recorded.
static void TestRenaming()
{
    EpiVkSlices s;
    s.count = 4;
    uint64_t serial = 7;
    CHECK(EpiVkNextSlice(s, serial) == 0u);        // unused so far
    std::set<uint32_t> used;
    for (int frame = 0; frame < 50; ++frame, ++serial) {
        used.clear();
        for (int i = 0; i < 1 + frame % 9; ++i) {
            uint32_t n = EpiVkNextSlice(s, serial);
            if (n == EPI_VK_NO_SLICE) {
                CHECK(used.size() == s.count);     // only when there really is none
                n = EpiVkAddSlices(s, EpiVkSliceGrowth(s.count, 4096));
            }
            CHECK(n < s.count && used.insert(n).second);
            EpiVkSelectSlice(s, n);
            s.lastUse = serial;                    // a draw uses it
        }
    }
    // Mapping twice without a draw in between keeps the slice.
    const uint32_t cur = s.cur;
    CHECK(EpiVkNextSlice(s, serial) == cur && EpiVkNextSlice(s, serial) == cur);

    // Multi-frame async slice tracking: slices used by in-flight serials (> completed) are never reused.
    uint64_t uses[4] = { 10, 11, 12, 0 };
    CHECK(EpiVkFindFreeSlice(uses, 4, 0, 9) == 3u);
    CHECK(EpiVkOldestBusySlice(uses, 4, 9) == 10u);
    uses[3] = 12;
    CHECK(EpiVkFindFreeSlice(uses, 4, 2, 9) == EPI_VK_NO_SLICE);
    CHECK(EpiVkFindFreeSlice(uses, 4, 2, 10) == 0u);   // serial 10 finished -> slice 0 free
    CHECK(EpiVkFindFreeSlice(uses, 4, 1, 11) == 1u);   // cur itself is free
    CHECK(EpiVkOldestBusySlice(uses, 4, 11) == 12u);
    CHECK(EpiVkOldestBusySlice(uses, 4, 12) == 0u);    // all idle

    CHECK(EpiVkSliceGrowth(1, 1024) == 3u && EpiVkSliceGrowth(4, 1024) == 12u);
    CHECK(EpiVkSliceGrowth(1, 3u << 20) == 1u && EpiVkSliceGrowth(6, 3u << 20) == 0u);
    CHECK(EpiVkSliceGrowth(1, 64u << 20) == 0u);
    for (uint64_t bytes = 256; bytes <= (32u << 20); bytes *= 2) {
        uint32_t count = 1;
        while (const uint32_t add = EpiVkSliceGrowth(count, bytes)) {
            CHECK(add * bytes <= (4u << 20) || add == 1u);
            count += add;
        }
        CHECK(count * bytes < (16u << 20) + (32u << 20));
    }
}

// Bug 4: DWM must never use a surface that the application is copying a frame into.
static void TestSequenceLock()
{
    volatile LONG writer = 0;
    LONG token = 0;
    CHECK(EpiVkReadBegin(&writer, &token) && EpiVkReadEnd(&writer, token));
    const LONG w = EpiVkWriteBegin(&writer);
    CHECK(!EpiVkReadBegin(&writer, &token));
    EpiVkWriteEnd(&writer, w);
    CHECK(EpiVkReadBegin(&writer, &token));
    EpiVkWriteEnd(&writer, EpiVkWriteBegin(&writer));
    CHECK(!EpiVkReadEnd(&writer, token));          // a whole write happened in between
    (void)EpiVkWriteBegin(&writer);                // this writer dies
    EpiVkWriteEnd(&writer, EpiVkWriteBegin(&writer));
    CHECK(EpiVkReadBegin(&writer, &token));        // and the next one repairs the counter
    // Overlapping writers get distinct odd tokens: earlier writer finishing must not mark the lock even.
    const LONG w1 = EpiVkWriteBegin(&writer);
    const LONG w2 = EpiVkWriteBegin(&writer);
    CHECK(w1 != w2 && (w1 & 1) == 1 && (w2 & 1) == 1);
    EpiVkWriteEnd(&writer, w1);
    CHECK(!EpiVkReadBegin(&writer, &token));       // w2 is still active
    EpiVkWriteEnd(&writer, w2);
    CHECK(EpiVkReadBegin(&writer, &token));
    // Reverse order: if w4 finishes before w3, any reader overlapping w3's tail is invalidated when w3 ends.
    const LONG w3 = EpiVkWriteBegin(&writer);
    const LONG w4 = EpiVkWriteBegin(&writer);
    CHECK(w3 != w4);
    EpiVkWriteEnd(&writer, w4);
    CHECK(EpiVkReadBegin(&writer, &token));
    EpiVkWriteEnd(&writer, w3);
    CHECK(!EpiVkReadEnd(&writer, token));          // reader overlapping w3's tail must retry
    CHECK(EpiVkReadBegin(&writer, &token) && EpiVkReadEnd(&writer, token));

    // Frames of one value each: a reader that got through never sees two values.
    static volatile LONG lock = 0;
    static volatile LONG pixels[4096];
    static volatile LONG stop = 0;
    std::thread t([] {
        for (LONG f = 1; f < 20000; ++f) {
            const LONG k = EpiVkWriteBegin(&lock);
            for (auto& p : pixels) p = f;
            EpiVkWriteEnd(&lock, k);
        }
        InterlockedExchange(&stop, 1);
    });
    int good = 0, torn = 0;
    static LONG copy[4096];
    while (!stop || good == 0) {
        LONG k = 0;
        if (!EpiVkReadBegin(&lock, &k)) continue;
        for (size_t i = 0; i < 4096; ++i) copy[i] = pixels[i];
        if (!EpiVkReadEnd(&lock, k)) continue;
        ++good;
        for (size_t i = 1; i < 4096; ++i) if (copy[i] != copy[0]) { ++torn; break; }
    }
    t.join();
    CHECK(good > 0 && torn == 0);
}

static void TestPlacement()
{
    EpiVkBltPlacement p = EpiVkPlaceClientArea(640, 640, 656, 679);   // epid3d11demo in its window
    CHECK(p.x == 8u && p.y == 31u && p.width == 640u && p.height == 640u);
    p = EpiVkPlaceClientArea(656, 679, 656, 679);
    CHECK(p.x == 0u && p.y == 0u && p.width == 656u && p.height == 679u);
    p = EpiVkPlaceClientArea(1000, 1000, 656, 679);                   // resized in between
    CHECK(p.x == 0u && p.y == 0u && p.width == 656u && p.height == 679u);
    p = EpiVkPlaceClientArea(640, 678, 656, 679);
    CHECK(p.x + p.width <= 656u && p.y + p.height <= 679u);
}

static void TestHazards()
{
    EpiVkUse u;
    uint64_t epoch = 1;
    CHECK(!EpiVkNeedsBarrier(u, epoch, false) && !EpiVkNeedsBarrier(u, epoch, true));
    EpiVkMarkUse(u, epoch, false);
    CHECK(!EpiVkNeedsBarrier(u, epoch, false) && EpiVkNeedsBarrier(u, epoch, true));   // write after read
    ++epoch;
    CHECK(!EpiVkNeedsBarrier(u, epoch, true));
    EpiVkMarkUse(u, epoch, true);
    CHECK(EpiVkNeedsBarrier(u, epoch, false) && EpiVkNeedsBarrier(u, epoch, true));    // read or write after write
    ++epoch;
    CHECK(!EpiVkNeedsBarrier(u, epoch, false));
    CHECK(EpiVkSampleMask(0xFFFFFFFFu, 4) == 0xFu && EpiVkSampleMask(0x5u, 1) == 1u && EpiVkSampleMask(0xFFFFFFFFu, 32) == 0xFFFFFFFFu);
}

// Bug 5: losing a device must not wipe out the answer of a probe that another thread has made since.
static void TestProbe()
{
    volatile LONG state = 0;
    const LONG first = EpiVkProbeNext(0, 1);
    CHECK(EpiVkProbeResult(first) == 1);
    state = first;
    EpiVkProbeForget(&state, first);
    CHECK(EpiVkProbeResult(state) == 0);
    const LONG second = EpiVkProbeNext(state, 2);     // probed again: the GPU is gone
    state = second;
    CHECK(second != first && EpiVkProbeResult(second) == 2);
    EpiVkProbeForget(&state, first);                  // a second device of the first probe is lost
    CHECK(state == second);
    EpiVkProbeForget(&state, second);                 // nothing to forget
    CHECK(state == second);

    state = first;
    EpiVkProbeReject(&state, first);
    CHECK(EpiVkProbeResult(state) == 2);
    state = first;
    EpiVkProbeForget(&state, first);                  // lost while it was being created
    EpiVkProbeReject(&state, first);
    CHECK(EpiVkProbeResult(state) == 2);
    const LONG third = EpiVkProbeNext(first, 1);
    state = third;
    EpiVkProbeReject(&state, first);
    CHECK(state == third);
    // The counter wraps without touching the result.
    CHECK(EpiVkProbeResult(EpiVkProbeNext((LONG)0xFFFFFFFD, 1)) == 1);
}

static void TestNumbers()
{
    CHECK(EpiVkSmallFloat(0x3C00, 10, true) == 1.0f && EpiVkSmallFloat(0xC000, 10, true) == -2.0f);
    CHECK(EpiVkSmallFloat(1, 10, true) == 1.0f / 16777216.0f && EpiVkSmallFloat(0x3C0, 6, false) == 1.0f);
    CHECK(EpiVkSmallFloat(0x1E0, 5, false) == 1.0f && isinf(EpiVkSmallFloat(0x7C00, 10, true)));
    for (uint32_t v = 0; v < 0x7C00u; ++v) {
        if (EpiVkToSmallFloat(EpiVkSmallFloat(v, 10, true), 10, true) != v) { CHECK(!"half round trip"); break; }
        if (EpiVkToSmallFloat(EpiVkSmallFloat(v | 0x8000u, 10, true), 10, true) != (v | 0x8000u)) { CHECK(!"negative half round trip"); break; }
    }
    for (uint32_t v = 0; v < 0x7C0u; ++v) if (EpiVkToSmallFloat(EpiVkSmallFloat(v, 6, false), 6, false) != v) { CHECK(!"11-bit round trip"); break; }
    CHECK(EpiVkToSmallFloat(-3.0f, 6, false) == 0u && EpiVkToSmallFloat(1e9f, 10, true) == 0x7BFFu);
    CHECK(EpiVkToSmallFloat(INFINITY, 10, true) == 0x7C00u && isnan(EpiVkSmallFloat(EpiVkToSmallFloat(NAN, 10, true), 10, true)));
    CHECK(EpiVkToUnorm(0.5f, 8) == 128u && EpiVkToUnorm(-1.0f, 8) == 0u && EpiVkToUnorm(2.0f, 10) == 1023u && EpiVkToUnorm(NAN, 8) == 0u);
    CHECK(EpiVkToSnorm(-1.0f, 8) == 0x81u && EpiVkToSnorm(1.0f, 8) == 0x7Fu && EpiVkToSnorm(-0.5f, 16) == 0xC000u);
    CHECK(EpiVkUnorm(0xFF, 8) == 1.0f && EpiVkSnorm(0x80, 8) == -1.0f && EpiVkSnorm(0x81, 8) == -1.0f && EpiVkSnorm(0x7F, 8) == 1.0f);
}

static uint32_t Dword(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

static void TestFormats()
{
    // Every format has a block size that fits its VkFormat, and depth formats keep their aspects.
    CHECK(EpiVkGetFormatInfo(DXGI_FORMAT_R32G32B32A32_FLOAT).blockBytes == 16u);
    CHECK(EpiVkGetFormatInfo(DXGI_FORMAT_BC1_UNORM).blockBytes == 8u && EpiVkGetFormatInfo(DXGI_FORMAT_BC7_UNORM).blockW == 4u);
    CHECK(EpiVkGetFormatInfo(DXGI_FORMAT_UNKNOWN).vkFmt == VK_FORMAT_UNDEFINED);
    CHECK(EpiVkGetFormatInfo(DXGI_FORMAT_B8G8R8X8_UNORM).swizzle.a == VK_COMPONENT_SWIZZLE_ONE);
    CHECK(EpiVkGetFormatInfo(DXGI_FORMAT_A8_UNORM).swizzle.a == VK_COMPONENT_SWIZZLE_R);
    CHECK(EpiVkImageFormat(DXGI_FORMAT_R24G8_TYPELESS, true) == DXGI_FORMAT_D24_UNORM_S8_UINT);
    CHECK(EpiVkImageFormat(DXGI_FORMAT_R32_TYPELESS, false) == DXGI_FORMAT_R32_TYPELESS);
    CHECK(EpiVkIsDepthReadFormat(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS) && EpiVkIsDepthReadFormat(DXGI_FORMAT_X24_TYPELESS_G8_UINT));
    CHECK(!EpiVkIsDepthReadFormat(DXGI_FORMAT_R24G8_TYPELESS) && !EpiVkIsDepthReadFormat(DXGI_FORMAT_D32_FLOAT));
    const EpiVkFormatInfo d32 = EpiVkGetFormatInfo(DXGI_FORMAT_D32_FLOAT), d24 = EpiVkGetFormatInfo(DXGI_FORMAT_D24_UNORM_S8_UINT);
    CHECK(EpiVkViewFormat(DXGI_FORMAT_R32_FLOAT, d32).vkFmt == VK_FORMAT_D32_SFLOAT);
    CHECK(EpiVkViewFormat(DXGI_FORMAT_R32_FLOAT, d32).aspect == VK_IMAGE_ASPECT_DEPTH_BIT);
    CHECK(EpiVkViewFormat(DXGI_FORMAT_X24_TYPELESS_G8_UINT, d24).aspect == VK_IMAGE_ASPECT_STENCIL_BIT);

    // Clear values: integers from floats, alpha of A8 and X8
    const FLOAT c[4] = { 300.7f, -4.5f, 5e9f, 0.25f };
    CHECK(EpiVkClearColor(EpiVkGetFormatInfo(DXGI_FORMAT_R32G32B32A32_UINT), c).uint32[0] == 300u);
    CHECK(EpiVkClearColor(EpiVkGetFormatInfo(DXGI_FORMAT_R32G32B32A32_UINT), c).uint32[1] == 0u);
    CHECK(EpiVkClearColor(EpiVkGetFormatInfo(DXGI_FORMAT_R32G32B32A32_UINT), c).uint32[2] == 0xFFFFFFFFu);
    CHECK(EpiVkClearColor(EpiVkGetFormatInfo(DXGI_FORMAT_R32G32B32A32_SINT), c).int32[1] == -4);
    CHECK(EpiVkClearColor(EpiVkGetFormatInfo(DXGI_FORMAT_A8_UNORM), c).float32[0] == 0.25f);
    CHECK(EpiVkClearColor(EpiVkGetFormatInfo(DXGI_FORMAT_B8G8R8X8_UNORM), c).float32[3] == 1.0f);

    // Texels for clears of buffer views
    uint8_t t[16];
    const UINT u[4] = { 0x12345678u, 0x9ABCDEF0u, 3u, 1u };
    CHECK(EpiVkTexelFromUint(VK_FORMAT_R8G8B8A8_UINT, u, t) == 4u && Dword(t) == 0x0103F078u);
    CHECK(EpiVkTexelFromUint(VK_FORMAT_R16_UINT, u, t) == 2u && (Dword(t) & 0xFFFFu) == 0x5678u);
    CHECK(EpiVkTexelFromUint(VK_FORMAT_R32G32B32A32_UINT, u, t) == 16u && Dword(t + 4) == u[1] && Dword(t + 12) == 1u);
    CHECK(EpiVkTexelFromUint(VK_FORMAT_A2B10G10R10_UNORM_PACK32, u, t) == 4u && Dword(t) == (0x278u | (0x2F0u << 10) | (3u << 20) | (1u << 30)));
    CHECK(EpiVkTexelFromUint(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, u, t) == 0u);
    const FLOAT f[4] = { 1.0f, 0.0f, 0.5f, -1.0f };
    CHECK(EpiVkTexelFromFloat(VK_FORMAT_R8G8B8A8_UNORM, f, t) == 4u && Dword(t) == 0x008000FFu);
    CHECK(EpiVkTexelFromFloat(VK_FORMAT_R8G8B8A8_SNORM, f, t) == 4u && Dword(t) == 0x8140007Fu);
    CHECK(EpiVkTexelFromFloat(VK_FORMAT_R16G16B16A16_SFLOAT, f, t) == 8u && Dword(t) == 0x00003C00u && Dword(t + 4) == 0xBC003800u);
    CHECK(EpiVkTexelFromFloat(VK_FORMAT_R32_SFLOAT, f, t) == 4u && Dword(t) == 0x3F800000u);
    CHECK(EpiVkTexelFromFloat(VK_FORMAT_B10G11R11_UFLOAT_PACK32, f, t) == 4u && Dword(t) == (0x3C0u | (0x1C0u << 22)));

    // Presents convert between channel orders; sRGB alone is no reason to.
    CHECK(EpiVkWithoutSrgb(VK_FORMAT_B8G8R8A8_SRGB) == VK_FORMAT_B8G8R8A8_UNORM && EpiVkWithoutSrgb(VK_FORMAT_R16_UNORM) == VK_FORMAT_R16_UNORM);
    CHECK(EpiVkWithSrgb(VK_FORMAT_B8G8R8A8_UNORM) == VK_FORMAT_B8G8R8A8_SRGB);

    CHECK(EpiVkPatchPoints(D3D11_DDI_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST) == 3u && EpiVkPatchPoints(D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST) == 0u);
    CHECK(EpiVkTopologyRestarts(EpiVkTopology(D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP)));
    CHECK(!EpiVkTopologyRestarts(EpiVkTopology(D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST)));
    CHECK(EpiVkBlendFactorA8(D3D10_DDI_BLEND_INV_SRC_ALPHA) == VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR);
    CHECK(EpiVkBlendFactorX8(D3D10_DDI_BLEND_DEST_ALPHA) == VK_BLEND_FACTOR_ONE);
    CHECK(sizeof(EPI_VK_ALLOC_DESC) == 40u && EPI_VK_ALLOC_TRAILER == 0x80u);
}

static void TestMutableFormatList()
{
    VkFormat list[6] = {};
    // Typed formats are not typeless and need no mutable format list (unlocks TILE6_3 + UBWC).
    const DXGI_FORMAT typed[] = {
        DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8X8_UNORM,
        DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
        DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC7_UNORM,
    };
    for (DXGI_FORMAT f : typed) {
        CHECK(!EpiVkIsTypelessFormat(f));
        CHECK(EpiVkMutableFormatList(f, list) == 0u);
    }

    // BGRA/BGRX typeless swapchains get exact {B8G8R8A8_UNORM, B8G8R8A8_SRGB} list -> UBWC + TILE6_3 on A642L.
    for (DXGI_FORMAT f : { DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8X8_TYPELESS }) {
        CHECK(EpiVkIsTypelessFormat(f));
        CHECK(EpiVkMutableFormatList(f, list) == 2u);
        CHECK(list[0] == VK_FORMAT_B8G8R8A8_UNORM && list[1] == VK_FORMAT_B8G8R8A8_SRGB);
    }

    // All other color typeless formats provide a non-empty format list containing their base VkFormat.
    const DXGI_FORMAT colorTypeless[] = {
        DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R32G32B32A32_TYPELESS,
        DXGI_FORMAT_R32G32B32_TYPELESS, DXGI_FORMAT_R32G32_TYPELESS, DXGI_FORMAT_R32_TYPELESS,
        DXGI_FORMAT_R16G16_TYPELESS, DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R8G8_TYPELESS,
        DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_BC1_TYPELESS,
        DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC4_TYPELESS,
        DXGI_FORMAT_BC5_TYPELESS, DXGI_FORMAT_BC6H_TYPELESS, DXGI_FORMAT_BC7_TYPELESS,
    };
    for (DXGI_FORMAT f : colorTypeless) {
        CHECK(EpiVkIsTypelessFormat(f));
        const uint32_t n = EpiVkMutableFormatList(f, list);
        CHECK(n >= 2u && n <= 6u);
        const VkFormat base = EpiVkGetFormatInfo(f).vkFmt;
        bool hasBase = false;
        for (uint32_t i = 0; i < n; ++i) if (list[i] == base) hasBase = true;
        CHECK(hasBase);
    }
    // Depth-stencil typeless formats do not emit a color mutable format list.
    CHECK(EpiVkIsTypelessFormat(DXGI_FORMAT_R24G8_TYPELESS) && EpiVkMutableFormatList(DXGI_FORMAT_R24G8_TYPELESS, list) == 0u);
    CHECK(EpiVkIsTypelessFormat(DXGI_FORMAT_R32G8X24_TYPELESS) && EpiVkMutableFormatList(DXGI_FORMAT_R32G8X24_TYPELESS, list) == 0u);
}

static void TestFlushPlan()
{
    // Empty list -> AsyncOnly
    EpiVkFlushPlan p = EpiVkPlanFlush(nullptr, 0, 10);
    CHECK(p.action == EpiVkFlushAction::AsyncOnly && p.waitSerial == 0);

    // Idle / unstamped shared surface (never used or already completed) -> AsyncOnly (no permanent stall!)
    const EpiVkFlushSurface idleShared[] = {
        { /*shared=*/true, /*imgDirty=*/false, /*hasKmdBuf=*/false, /*lastUse=*/0, /*stampSerial=*/0 },
        { /*shared=*/true, /*imgDirty=*/false, /*hasKmdBuf=*/true,  /*lastUse=*/10, /*stampSerial=*/9 },
    };
    p = EpiVkPlanFlush(idleShared, 2, 10);
    CHECK(p.action == EpiVkFlushAction::AsyncOnly && p.waitSerial == 0);

    // Non-shared dirty surface WITH kmdBuf (unpresented backbuffer) -> AsyncOnly
    const EpiVkFlushSurface dirtyBackbuf[] = {
        { /*shared=*/false, /*imgDirty=*/true, /*hasKmdBuf=*/true, /*lastUse=*/12, /*stampSerial=*/0 },
    };
    p = EpiVkPlanFlush(dirtyBackbuf, 1, 10);
    CHECK(p.action == EpiVkFlushAction::AsyncOnly && p.waitSerial == 0);

    // Non-shared dirty surface WITHOUT kmdBuf (CPU-fallback surface) -> PublishAndWait
    const EpiVkFlushSurface dirtyCpu[] = {
        { /*shared=*/false, /*imgDirty=*/true, /*hasKmdBuf=*/false, /*lastUse=*/12, /*stampSerial=*/0 },
    };
    p = EpiVkPlanFlush(dirtyCpu, 1, 10);
    CHECK(p.action == EpiVkFlushAction::PublishAndWait);

    // Shared surface in flight (not dirty) -> WaitSharedSerial up to max(lastUse, stampSerial)
    const EpiVkFlushSurface inFlightShared[] = {
        { /*shared=*/true, /*imgDirty=*/false, /*hasKmdBuf=*/true, /*lastUse=*/12, /*stampSerial=*/0 },
        { /*shared=*/true, /*imgDirty=*/false, /*hasKmdBuf=*/true, /*lastUse=*/11, /*stampSerial=*/14 },
        { /*shared=*/false, /*imgDirty=*/false, /*hasKmdBuf=*/true, /*lastUse=*/20, /*stampSerial=*/0 },
    };
    p = EpiVkPlanFlush(inFlightShared, 3, 10);
    CHECK(p.action == EpiVkFlushAction::WaitSharedSerial && p.waitSerial == 14u);

    // Dirty shared surface overrides WaitSharedSerial -> PublishAndWait
    const EpiVkFlushSurface mixed[] = {
        { /*shared=*/true, /*imgDirty=*/false, /*hasKmdBuf=*/true, /*lastUse=*/12, /*stampSerial=*/0 },
        { /*shared=*/true, /*imgDirty=*/true,  /*hasKmdBuf=*/true, /*lastUse=*/11, /*stampSerial=*/0 },
    };
    p = EpiVkPlanFlush(mixed, 2, 10);
    CHECK(p.action == EpiVkFlushAction::PublishAndWait);
}

struct MockMemBackend {
    struct Entry { uint32_t memType; uint64_t bytes; bool mapped; uint8_t* fakeBase; };
    uint64_t nextHandle = 1;
    uint64_t maxSingleAlloc = UINT64_MAX;
    bool failAll = false;
    uint64_t allocCalls = 0;
    uint64_t freeCalls = 0;
    std::map<uint64_t, Entry> live;

    bool AllocMemory(uint32_t memTypeIndex, uint64_t bytes, bool hostMap, uint64_t* memOut, uint8_t** mapOut)
    {
        ++allocCalls;
        if (failAll || bytes > maxSingleAlloc) return false;
        const uint64_t h = nextHandle++;
        uint8_t* base = hostMap ? reinterpret_cast<uint8_t*>(0x100000000ULL + h * (64ULL << 20)) : nullptr;
        live[h] = { memTypeIndex, bytes, hostMap, base };
        *memOut = h;
        *mapOut = base;
        return true;
    }
    void FreeMemory(uint64_t mem, bool mapped)
    {
        ++freeCalls;
        auto it = live.find(mem);
        CHECK(it != live.end());
        if (it != live.end()) {
            CHECK(it->second.mapped == mapped);
            live.erase(it);
        }
    }
};

static void TestSubAllocator()
{
    MockMemBackend bk;
    EpiVkSubAllocator alloc;

    // 1. Basic buffer sub-allocation, minimum 256 B alignment, host pointer arithmetic, single chunk backend call.
    EpiVkSubAlloc a1 = alloc.Alloc(bk, 64, 16, 0, EpiVkMemClass::LinearBuffer, true);
    EpiVkSubAlloc a2 = alloc.Alloc(bk, 1000, 64, 0, EpiVkMemClass::LinearBuffer, true);
    EpiVkSubAlloc a3 = alloc.Alloc(bk, 4096, 4096, 0, EpiVkMemClass::LinearBuffer, true);
    EpiVkSubAlloc a4 = alloc.Alloc(bk, 768, 768, 0, EpiVkMemClass::LinearBuffer, true);
    CHECK(a1.Valid() && !a1.IsDedicated() && a1.offset == 0);
    CHECK(a2.Valid() && a2.memHandle == a1.memHandle && a2.offset == 256u);
    CHECK(a3.Valid() && a3.memHandle == a1.memHandle && (a3.offset % 4096u) == 0 && a3.offset >= a2.offset + a2.size);
    // Best-fit packs a4 (768 B, align 768) into the alignment gap [1256, 4096) before a3 at offset 1536!
    CHECK(a4.Valid() && a4.memHandle == a1.memHandle && (a4.offset % 768u) == 0);
    CHECK(a4.offset >= a2.offset + a2.size && a4.offset + a4.size <= a3.offset);
    CHECK(bk.allocCalls == 1u);
    CHECK(a2.map == bk.live[a1.memHandle].fakeBase + a2.offset);
    CHECK(a3.map == bk.live[a1.memHandle].fakeBase + a3.offset);
    CHECK(a4.map == bk.live[a1.memHandle].fakeBase + a4.offset);

    // 2. Separate pools for LinearBuffer vs OptimalImage (no bufferImageGranularity conflicts) and per memTypeIndex.
    EpiVkSubAlloc img1 = alloc.Alloc(bk, 65536, 4096, 0, EpiVkMemClass::OptimalImage, false);
    EpiVkSubAlloc img2 = alloc.Alloc(bk, 65536, 65536, 0, EpiVkMemClass::OptimalImage, false);
    EpiVkSubAlloc bufType1 = alloc.Alloc(bk, 1024, 256, 1, EpiVkMemClass::LinearBuffer, true);
    CHECK(img1.Valid() && !img1.IsDedicated() && img1.map == nullptr && img1.memHandle != a1.memHandle);
    CHECK(img2.Valid() && img2.memHandle == img1.memHandle && (img2.offset % 65536u) == 0);
    CHECK(bufType1.Valid() && bufType1.memHandle != a1.memHandle && bufType1.memHandle != img1.memHandle);
    CHECK(bk.allocCalls == 3u);

    // 3. Coalescing in all 4 orders (isolated, merge-left, merge-right, merge-both) restores full 16 MiB free range.
    alloc.Free(bk, a2); // middle isolated hole
    alloc.Free(bk, a1); // merges right with a2
    alloc.Free(bk, a4); // merges right with tail
    alloc.Free(bk, a3); // merges both left and right -> entire chunk coalesced!
    CHECK(alloc.UsedBytes(0, EpiVkMemClass::LinearBuffer) == 0u);
    CHECK(alloc.EmptyChunkCount(0, EpiVkMemClass::LinearBuffer) == 1u);
    const EpiVkSubPool& bufPool = alloc.pools[EpiVkSubAllocator::PoolIndex(0, EpiVkMemClass::LinearBuffer)];
    CHECK(bufPool.chunks.size() == 1u && bufPool.chunks[0].freeList.size() == 1u);
    CHECK(bufPool.chunks[0].freeList[0].offset == 0 && bufPool.chunks[0].freeList[0].size == EPI_VK_SUBALLOC_CHUNK_BYTES);

    alloc.Free(bk, img1);
    alloc.Free(bk, img2);
    alloc.Free(bk, bufType1);

    // 4. Multi-chunk growth + warm-chunk retention (max 2 empty chunks) + excess-chunk eviction.
    std::vector<EpiVkSubAlloc> burst;
    // 16 allocations of 4 MiB each = 64 MiB -> needs 4 chunks of 16 MiB.
    for (int i = 0; i < 16; ++i) {
        EpiVkSubAlloc x = alloc.Alloc(bk, 4ULL << 20, 4096, 2, EpiVkMemClass::OptimalImage, false);
        CHECK(x.Valid() && !x.IsDedicated());
        burst.push_back(x);
    }
    CHECK(alloc.LiveChunkCount(2, EpiVkMemClass::OptimalImage) == 4u);
    const uint64_t freesBefore = bk.freeCalls;
    for (const EpiVkSubAlloc& x : burst) alloc.Free(bk, x);
    // 2 empty chunks stay warm, 2 excess empty chunks were evicted back to backend!
    CHECK(alloc.LiveChunkCount(2, EpiVkMemClass::OptimalImage) == EPI_VK_SUBALLOC_MAX_WARM);
    CHECK(alloc.EmptyChunkCount(2, EpiVkMemClass::OptimalImage) == EPI_VK_SUBALLOC_MAX_WARM);
    CHECK(bk.freeCalls == freesBefore + 2u);
    // Next burst of up to 32 MiB reuses the 2 warm chunks with ZERO backend alloc calls!
    const uint64_t allocsBefore = bk.allocCalls;
    burst.clear();
    for (int i = 0; i < 8; ++i) burst.push_back(alloc.Alloc(bk, 4ULL << 20, 4096, 2, EpiVkMemClass::OptimalImage, false));
    CHECK(bk.allocCalls == allocsBefore);
    for (const EpiVkSubAlloc& x : burst) alloc.Free(bk, x);
    CHECK(alloc.LiveChunkCount(2, EpiVkMemClass::OptimalImage) == EPI_VK_SUBALLOC_MAX_WARM);

    // 5. > 4 MiB dedicated bypass and forceDedicated bypass.
    EpiVkSubAlloc big = alloc.Alloc(bk, (4ULL << 20) + 4096u, 4096, 0, EpiVkMemClass::OptimalImage, false);
    CHECK(big.Valid() && big.IsDedicated() && big.offset == 0);
    EpiVkSubAlloc probe = alloc.Alloc(bk, 4096, 256, 0, EpiVkMemClass::LinearBuffer, true, /*forceDedicated=*/true);
    CHECK(probe.Valid() && probe.IsDedicated() && probe.map != nullptr);
    const uint64_t freesDed = bk.freeCalls;
    alloc.Free(bk, big);
    alloc.Free(bk, probe);
    CHECK(bk.freeCalls == freesDed + 2u);

    // 6. OOM fallback: 16 MiB fails -> 8 MiB chunk succeeds; then 8 MiB fails -> dedicated succeeds; then failAll -> invalid.
    bk.maxSingleAlloc = EPI_VK_SUBALLOC_FALLBACK_BYTES;
    EpiVkSubAlloc fb8 = alloc.Alloc(bk, 1ULL << 20, 4096, 3, EpiVkMemClass::OptimalImage, false);
    CHECK(fb8.Valid() && !fb8.IsDedicated());
    CHECK(bk.live[fb8.memHandle].bytes == EPI_VK_SUBALLOC_FALLBACK_BYTES);
    alloc.Free(bk, fb8);

    bk.maxSingleAlloc = 1ULL << 20;
    EpiVkSubAlloc fbDed = alloc.Alloc(bk, 512ULL << 10, 4096, 4, EpiVkMemClass::OptimalImage, false);
    CHECK(fbDed.Valid() && fbDed.IsDedicated());
    CHECK(bk.live[fbDed.memHandle].bytes == (512ULL << 10));
    alloc.Free(bk, fbDed);

    bk.failAll = true;
    EpiVkSubAlloc fail = alloc.Alloc(bk, 4096, 256, 5, EpiVkMemClass::LinearBuffer, true);
    CHECK(!fail.Valid());
    bk.failAll = false;
    bk.maxSingleAlloc = UINT64_MAX;

    // 7. Stress test: 2000 randomized alloc/free ops checking zero overlap, exact alignment, and clean teardown.
    struct LiveRec { EpiVkSubAlloc a; };
    std::vector<LiveRec> active;
    uint32_t rng = 0x13579BDFu;
    const auto nextRand = [&rng]() -> uint32_t {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return rng;
    };
    const uint64_t aligns[] = { 16, 256, 512, 768, 4096, 16384, 65536 };
    for (int step = 0; step < 2000; ++step) {
        const bool doAlloc = active.empty() || (active.size() < 96u && (nextRand() % 100u) < 58u);
        if (doAlloc) {
            const bool isImg = (nextRand() & 1u) != 0u;
            const uint32_t mt = nextRand() % 2u;
            const uint64_t al = aligns[nextRand() % (sizeof(aligns) / sizeof(aligns[0]))];
            const uint64_t sz = ((nextRand() % 10u) == 0u)
                ? ((4ULL << 20) + 65536ULL)               // occasional dedicated > 4 MiB
                : (256ULL + (nextRand() % (512ULL << 10))); // 256 B .. 512 KiB
            EpiVkSubAlloc sub = alloc.Alloc(bk, sz, al, mt, isImg ? EpiVkMemClass::OptimalImage : EpiVkMemClass::LinearBuffer, !isImg);
            CHECK(sub.Valid());
            const uint64_t effAlign = al > EPI_VK_SUBALLOC_MIN_ALIGN ? al : EPI_VK_SUBALLOC_MIN_ALIGN;
            if (!sub.IsDedicated()) CHECK((sub.offset % effAlign) == 0u);
            if (!isImg) CHECK(sub.map == bk.live[sub.memHandle].fakeBase + sub.offset);
            else CHECK(sub.map == nullptr);
            // Verify no overlap with any other active allocation sharing the same memHandle.
            for (const LiveRec& o : active) {
                if (o.a.memHandle == sub.memHandle) {
                    const bool disjoint = (sub.offset + sub.size <= o.a.offset) || (o.a.offset + o.a.size <= sub.offset);
                    CHECK(disjoint);
                }
            }
            active.push_back({ sub });
        } else {
            const size_t idx = nextRand() % active.size();
            alloc.Free(bk, active[idx].a);
            active.erase(active.begin() + (ptrdiff_t)idx);
        }
    }
    for (const LiveRec& o : active) alloc.Free(bk, o.a);
    active.clear();
    alloc.Destroy(bk);
    CHECK(bk.live.empty());
    CHECK(alloc.TotalChunkBytes() == 0u);
    CHECK(alloc.statChunksCreated == alloc.statChunksFreed);
    CHECK(alloc.statSubAllocs == alloc.statSubFrees);
    CHECK(alloc.statDedicatedAllocs == alloc.statDedicatedFrees);
}

static EpiVkAdapterCaps MakeAdreno642LProbeCaps()
{
    EpiVkAdapterCaps vk = {};
    vk.gpuUsable = true;
    vk.hasLogicOp = true;
    vk.hasVertexPipelineStoresAndAtomics = true;
    vk.hasStorageImageReadWithoutFormat = true;
    vk.hasStorageImageWriteWithoutFormat = true;
    vk.hasSparseBinding = true;
    vk.hasSparseResidencyBuffer = true;
    vk.hasSparseResidencyImage2DFeature = false; // Turnip a6xx gates raw flag on ubwc_all_formats_compatible
    vk.hasSparseResidencyImage2DProbed = true;   // Live 256x256 TILE6_3 sparse image probe succeeds on A642L
    vk.hasSparseResidencyImage2D = true;
    vk.hasSparseResidencyAliased = true;
    vk.hasSparseQueue = true;
    vk.hasShaderResourceResidency = true;
    vk.hasShaderResourceMinLod = true;
    vk.hasSparseResidency = true;
    vk.hasSamplerFilterMinmax = true;
    return vk;
}

static void TestFeatureLevel12Caps()
{
    const uint32_t fl12Bit = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0);
    const uint32_t fl11_1Bit = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_11_1);

    // 1. Live-probed Adreno 642L Turnip profile -> genuine FL 12_0 + Tiled Tier 2 + TypedUAVLoadAdditionalFormats.
    {
        const EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(c.supportsFl12_0);
        CHECK((c.pipelineSupportCaps & fl12Bit) != 0u);
        CHECK((c.pipelineSupportCaps & fl11_1Bit) != 0u);
        CHECK(c.pipelineSupportCaps == (EPI_VK_PIPELINE_CAPS_11_1 | fl12Bit));
        CHECK(c.tiledResourcesSupportFlags == D3DWDDM1_3DDI_TILED_RESOURCES_TIER_2_SUPPORTED);
        CHECK(c.typedUavLoadAdditionalFormats);
        CHECK((c.shaderCaps & D3D11DDICAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS) != 0u);
        CHECK((c.shaderCaps & D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X) != 0u);
        CHECK((c.shaderCaps & D3D11DDICAPS_SHADER_DEBUGGABLE) != 0u);
        CHECK((c.shaderCaps & (D3D11DDICAPS_SHADER_DOUBLES | D3D11DDICAPS_SHADER_ROVS | D3D11DDICAPS_SHADER_SPECIFIED_STENCIL_REF)) == 0u);
        // OPTIONS2 / MEMORY_ARCHITECTURE / OPTIONS3 consistency
        CHECK(c.conservativeRasterizationTier == D3DWDDM2_0DDI_CONSERVATIVE_RASTERIZATION_NOT_SUPPORTED);
        CHECK(!c.rovsSupported);
        CHECK(!c.psSpecifiedStencilRefSupported);
        CHECK(!c.mapOnDefaultTextures);
        CHECK(!c.standardSwizzle64K);
        CHECK(c.unifiedMemoryArchitecture);
        CHECK(!c.cacheCoherentUma);
        CHECK(!c.vpAndRtArrayIndexFromAnyShader);
        CHECK(c.outputMergerLogicOp);
    }

    // 2. Native Vulkan sparseResidencyImage2D feature (without live probe) -> also achieves FL 12_0 + Tier 2.
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasSparseResidencyImage2DFeature = true;
        vk.hasSparseResidencyImage2DProbed = false;
        vk.hasSparseResidencyImage2D = false; // HasSparseImage2D() still sees Feature=true
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(c.supportsFl12_0);
        CHECK(c.tiledResourcesSupportFlags == D3DWDDM1_3DDI_TILED_RESOURCES_TIER_2_SUPPORTED);
    }

    // 3. Graceful fallback to FL 11_1 when GPU probe unusable or any sparse / PRR prerequisite is missing.
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.gpuUsable = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0);
        CHECK(c.pipelineSupportCaps == EPI_VK_PIPELINE_CAPS_11_1);
        CHECK(c.tiledResourcesSupportFlags == 0u);
        CHECK(!c.typedUavLoadAdditionalFormats);
    }
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasSparseBinding = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0 && (c.pipelineSupportCaps & fl12Bit) == 0u);
        CHECK(c.tiledResourcesSupportFlags == 0u);
    }
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasSparseResidencyBuffer = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0 && c.tiledResourcesSupportFlags == 0u);
    }
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasSparseResidencyImage2DFeature = false;
        vk.hasSparseResidencyImage2DProbed = false;
        vk.hasSparseResidencyImage2D = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0 && c.tiledResourcesSupportFlags == 0u);
    }
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasSparseQueue = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0 && c.tiledResourcesSupportFlags == 0u);
    }
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasSamplerFilterMinmax = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0 && c.tiledResourcesSupportFlags == 0u);
    }

    // 4. Missing Tier-2-only features (aliasing, residency, or minLod) degrades cleanly to Tier 1 + FL 11_1.
    for (int which = 0; which < 3; ++which) {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        if (which == 0) vk.hasSparseResidencyAliased = false;
        if (which == 1) vk.hasShaderResourceResidency = false;
        if (which == 2) vk.hasShaderResourceMinLod = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0);
        CHECK(c.pipelineSupportCaps == EPI_VK_PIPELINE_CAPS_11_1);
        CHECK(c.tiledResourcesSupportFlags == D3DWDDM1_3DDI_TILED_RESOURCES_TIER_1_SUPPORTED);
    }

    // 5. Missing TypedUAVLoadAdditionalFormats, LogicOp, or VertexPipelineStores degrades FL to 11_1 while preserving Tiled Tier 2.
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasStorageImageReadWithoutFormat = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0);
        CHECK(!c.typedUavLoadAdditionalFormats);
        CHECK((c.shaderCaps & D3D11DDICAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS) == 0u);
        CHECK(c.tiledResourcesSupportFlags == D3DWDDM1_3DDI_TILED_RESOURCES_TIER_2_SUPPORTED);
    }
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasLogicOp = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0 && !c.outputMergerLogicOp);
        CHECK(c.tiledResourcesSupportFlags == D3DWDDM1_3DDI_TILED_RESOURCES_TIER_2_SUPPORTED);
    }
    {
        EpiVkAdapterCaps vk = MakeAdreno642LProbeCaps();
        vk.hasVertexPipelineStoresAndAtomics = false;
        const EpiVkD3d11Caps c = EpiVkComputeD3d11Caps(vk);
        CHECK(!c.supportsFl12_0);
    }
}

static void TestTiledHelpersAndFormats()
{
    // 1. Tiled format eligibility: power-of-2 single-plane formats OK; 96-bit, 2-plane D32S8, typeless, depth-read rejected.
    const DXGI_FORMAT tiledOk[] = {
        DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM,
        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32_FLOAT,
        DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM,
        DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT,
        DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC7_UNORM,
    };
    for (DXGI_FORMAT f : tiledOk) CHECK(EpiVkFormatSupportsTiled(f));

    const DXGI_FORMAT tiledNo[] = {
        DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32_UINT, DXGI_FORMAT_R32G32B32_SINT,
        DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_TYPELESS,
        DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT,
        DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT,
    };
    for (DXGI_FORMAT f : tiledNo) CHECK(!EpiVkFormatSupportsTiled(f));

    // 2. Sparse mutable format lists exclude swapped BGRA/BGRX and 96-bit formats (Turnip a6xx TILE6_3 safety).
    VkFormat list[6] = {};
    CHECK(EpiVkSparseMutableFormatList(DXGI_FORMAT_B8G8R8A8_TYPELESS, list) == 0u);
    CHECK(EpiVkSparseMutableFormatList(DXGI_FORMAT_B8G8R8X8_TYPELESS, list) == 0u);
    CHECK(EpiVkSparseMutableFormatList(DXGI_FORMAT_R32G32B32_TYPELESS, list) == 0u);
    CHECK(EpiVkSparseMutableFormatList(DXGI_FORMAT_R8G8B8A8_TYPELESS, list) == 5u);
    CHECK(EpiVkSparseMutableFormatList(DXGI_FORMAT_R32_TYPELESS, list) == 3u);
    CHECK(EpiVkSparseMutableFormatList(DXGI_FORMAT_BC7_TYPELESS, list) == 2u);
    CHECK(EpiVkSparseMutableFormatList(DXGI_FORMAT_R8G8B8A8_UNORM, list) == 0u);

    // 3. Typed UAV Load format support (mandatory FL 12_0 additional set + baseline R32_*).
    const DXGI_FORMAT uavLoadAllOrNothing[] = {
        DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_SINT,
        DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_UINT, DXGI_FORMAT_R32G32B32A32_SINT,
        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R16G16B16A16_SINT,
        DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_SINT,
        DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SINT,
        DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT,
    };
    for (DXGI_FORMAT f : uavLoadAllOrNothing) {
        CHECK(EpiVkFormatSupportsTypedUavLoad(f, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, true));
        CHECK(EpiVkFormatSupportsTypedUavLoad(f, 0u, VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT, true));
        CHECK(!EpiVkFormatSupportsTypedUavLoad(f, 0u, 0u, true));
    }
    // Without shaderStorageImageReadWithoutFormat, only R32_FLOAT/UINT/SINT qualify.
    CHECK(EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_R32_FLOAT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, false));
    CHECK(EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_R32_UINT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, false));
    CHECK(EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_R32_SINT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, false));
    CHECK(!EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, false));
    // A8, sRGB, depth, and typeless never qualify for typed UAV load.
    CHECK(!EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_A8_UNORM, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, true));
    CHECK(!EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, true));
    CHECK(!EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_D32_FLOAT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, true));
    CHECK(!EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_R8G8B8A8_TYPELESS, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 0u, true));

    // 4. Standard 64 KiB 2D tile extents (uncompressed, BC, and MSAA) all equal 65536 bytes/tile.
    const auto checkTileBytes = [](DXGI_FORMAT fmt, uint32_t samples, uint32_t expW, uint32_t expH) {
        const EpiVkFormatInfo fi = EpiVkGetFormatInfo(fmt);
        const VkExtent3D ex = EpiVkDefaultTileExtent2D(fi, samples);
        CHECK(ex.width == expW && ex.height == expH && ex.depth == 1u);
        const uint64_t bytes = (uint64_t)(ex.width / fi.blockW) * (uint64_t)(ex.height / fi.blockH) * fi.blockBytes * samples;
        CHECK(bytes == EPI_VK_TILE_BYTES);
    };
    checkTileBytes(DXGI_FORMAT_R8_UNORM, 1u, 256u, 256u);
    checkTileBytes(DXGI_FORMAT_R16_FLOAT, 1u, 256u, 128u);
    checkTileBytes(DXGI_FORMAT_R8G8B8A8_UNORM, 1u, 128u, 128u);
    checkTileBytes(DXGI_FORMAT_R8G8B8A8_UNORM, 2u, 64u, 128u);
    checkTileBytes(DXGI_FORMAT_R8G8B8A8_UNORM, 4u, 64u, 64u);
    checkTileBytes(DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, 128u, 64u);
    checkTileBytes(DXGI_FORMAT_R32G32B32A32_FLOAT, 1u, 64u, 64u);
    checkTileBytes(DXGI_FORMAT_BC1_UNORM, 1u, 512u, 256u);
    checkTileBytes(DXGI_FORMAT_BC7_UNORM, 1u, 256u, 256u);

    // 5. Mip tile dimension calculation.
    EpiVkTileDims3D td = EpiVkCalcMipTileDims(512u, 384u, 1u, 0u, 128u, 128u, 1u);
    CHECK(td.x == 4u && td.y == 3u && td.z == 1u);
    td = EpiVkCalcMipTileDims(512u, 384u, 1u, 1u, 128u, 128u, 1u); // 256x192 -> 2x2 tiles
    CHECK(td.x == 2u && td.y == 2u && td.z == 1u);
    td = EpiVkCalcMipTileDims(512u, 384u, 1u, 6u, 128u, 128u, 1u); // 8x6 -> 1x1 tile
    CHECK(td.x == 1u && td.y == 1u && td.z == 1u);

    // 6. Sparse buffer bind coalescing (mapped contiguous, NULL contiguous, non-contiguous/mismatched).
    const EpiVkSparseBufSpan mappedSpan = { 0u, EPI_VK_TILE_BYTES, 0x100u, 0u };
    CHECK(EpiVkCanCoalesceBufSpan(mappedSpan, EPI_VK_TILE_BYTES, 0x100u, EPI_VK_TILE_BYTES));
    CHECK(!EpiVkCanCoalesceBufSpan(mappedSpan, EPI_VK_TILE_BYTES, 0x100u, 0u));                  // reuse-single-tile cannot coalesce
    CHECK(!EpiVkCanCoalesceBufSpan(mappedSpan, EPI_VK_TILE_BYTES, 0x200u, EPI_VK_TILE_BYTES));  // different VkDeviceMemory
    CHECK(!EpiVkCanCoalesceBufSpan(mappedSpan, 2u * EPI_VK_TILE_BYTES, 0x100u, EPI_VK_TILE_BYTES)); // gap in resourceOffset
    CHECK(!EpiVkCanCoalesceBufSpan(mappedSpan, EPI_VK_TILE_BYTES, 0u, 0u));                     // mapped -> NULL

    const EpiVkSparseBufSpan nullSpan = { EPI_VK_TILE_BYTES, EPI_VK_TILE_BYTES, 0u, 0u };
    CHECK(EpiVkCanCoalesceBufSpan(nullSpan, 2u * EPI_VK_TILE_BYTES, 0u, 0u));                   // contiguous NULL unmaps coalesce
    CHECK(!EpiVkCanCoalesceBufSpan(nullSpan, 3u * EPI_VK_TILE_BYTES, 0u, 0u));                  // non-contiguous NULL
    CHECK(!EpiVkCanCoalesceBufSpan(nullSpan, 2u * EPI_VK_TILE_BYTES, 0x100u, 0u));              // NULL -> mapped
}

static void TestNv12AndVideoHelpers()
{
    // 1. Format info & safety guards
    CHECK(EpiVkIsNv12(DXGI_FORMAT_NV12));
    CHECK(!EpiVkIsNv12(DXGI_FORMAT_R8_UNORM));
    const EpiVkFormatInfo nv12 = EpiVkGetFormatInfo(DXGI_FORMAT_NV12);
    CHECK(nv12.vkFmt == VK_FORMAT_R8_UNORM && nv12.blockW == 1u && nv12.blockH == 1u && nv12.blockBytes == 1u);
    CHECK(!EpiVkFormatSupportsTiled(DXGI_FORMAT_NV12));
    CHECK(!EpiVkFormatSupportsTypedUavLoad(DXGI_FORMAT_NV12, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT,
                                           VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT, true));
    CHECK(EpiVkDdiFormat(DXGI_FORMAT_NV12) == static_cast<D3DDDIFORMAT>(0x3231564Eu));

    // 2. NV12 linear layout (64-byte row pitch, 256-byte slice alignment, UV right after Y*H)
    CHECK(EpiVkNv12UvDim(1080u) == 540u);
    CHECK(EpiVkNv12UvDim(1081u) == 541u);
    CHECK(EpiVkNv12RowPitch(1920u) == 1920u);
    CHECK(EpiVkNv12RowPitch(100u) == 128u);
    const EpiVkLinearSub hd = EpiVkNv12LinearMip(1920u, 1080u, 0u);
    CHECK(hd.rowPitch == 1920u && hd.rows == 1620u && hd.bytes == 3110400ULL);
    CHECK(EpiVkNv12UvOffset(hd.rowPitch, 1080u) == 1920ULL * 1080ULL);
    const EpiVkLinearSub s0 = EpiVkNv12LinearSubresource(100u, 10u, 1u, 0u);
    const EpiVkLinearSub s1 = EpiVkNv12LinearSubresource(100u, 10u, 1u, 1u);
    CHECK(s0.offset == 0u && s0.rowPitch == 128u && s0.rows == 15u && s0.bytes == 1920ULL);
    CHECK(s1.offset == 2048ULL && (s1.offset % 256u) == 0u);
    CHECK(EpiVkNv12LinearTotal(100u, 10u, 1u, 4u) == 4ULL * 2048ULL);

    // 3. YCbCr -> RGB matrix accuracy (within 1.5/255)
    auto isNear = [](float a, float b) { return fabsf(a - b) <= (1.5f / 255.0f); };
    float rgb[3] = {};
    const EpiVkVideoMatrix m709s = EpiVkBuildYuvToRgbMatrix(EpiVkYcbcrMatrix::Bt709, false, true);
    EpiVkEvalYuvToRgb(m709s, 16.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 0.0f) && isNear(rgb[1], 0.0f) && isNear(rgb[2], 0.0f));
    EpiVkEvalYuvToRgb(m709s, 235.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 1.0f) && isNear(rgb[1], 1.0f) && isNear(rgb[2], 1.0f));
    // BT.709 studio pure red: Y=63, U=102, V=240
    EpiVkEvalYuvToRgb(m709s, 63.0f / 255.0f, 102.0f / 255.0f, 240.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 1.0f) && isNear(rgb[1], 0.0f) && isNear(rgb[2], 0.0f));
    // BT.709 studio pure green: Y=173, U=42, V=26
    EpiVkEvalYuvToRgb(m709s, 173.0f / 255.0f, 42.0f / 255.0f, 26.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 0.0f) && isNear(rgb[1], 1.0f) && isNear(rgb[2], 0.0f));
    // BT.709 studio pure blue: Y=32, U=240, V=118
    EpiVkEvalYuvToRgb(m709s, 32.0f / 255.0f, 240.0f / 255.0f, 118.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 0.0f) && isNear(rgb[1], 0.0f) && isNear(rgb[2], 1.0f));

    // BT.601 studio pure red: Y=81, U=90, V=240
    const EpiVkVideoMatrix m601s = EpiVkBuildYuvToRgbMatrix(EpiVkYcbcrMatrix::Bt601, false, true);
    EpiVkEvalYuvToRgb(m601s, 81.0f / 255.0f, 90.0f / 255.0f, 240.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 1.0f) && isNear(rgb[1], 0.0f) && isNear(rgb[2], 0.0f));

    // BT.709 full range black/white
    const EpiVkVideoMatrix m709f = EpiVkBuildYuvToRgbMatrix(EpiVkYcbcrMatrix::Bt709, true, true);
    EpiVkEvalYuvToRgb(m709f, 0.0f, 128.0f / 255.0f, 128.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 0.0f) && isNear(rgb[1], 0.0f) && isNear(rgb[2], 0.0f));
    EpiVkEvalYuvToRgb(m709f, 1.0f, 128.0f / 255.0f, 128.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 1.0f) && isNear(rgb[1], 1.0f) && isNear(rgb[2], 1.0f));

    // 4. Studio RGB output scaling
    const EpiVkVideoMatrix mStudioOut = EpiVkBuildYuvToRgbMatrix(EpiVkYcbcrMatrix::Bt709, false, false);
    EpiVkEvalYuvToRgb(mStudioOut, 16.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 16.0f / 255.0f) && isNear(rgb[1], 16.0f / 255.0f) && isNear(rgb[2], 16.0f / 255.0f));
    EpiVkEvalYuvToRgb(mStudioOut, 235.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, rgb);
    CHECK(isNear(rgb[0], 235.0f / 255.0f) && isNear(rgb[1], 235.0f / 255.0f) && isNear(rgb[2], 235.0f / 255.0f));

    // 5. SoC-agnostic EpiVideoBackend capability counting
    EpiVideoBackendCaps bc = {};
    CHECK(EpiVideoCountProfiles(bc) == 0u);
    bc.codecMask = EPI_VDEC_CODEC_VP9 | EPI_VDEC_CODEC_H264;
    bc.outputFormatMask = EPI_VDEC_FMT_NV12;
    bc.supportsRawBitstream = false;
    CHECK(EpiVideoCountProfiles(bc) == 0u);
    bc.supportsRawBitstream = true;
    CHECK(EpiVideoCountProfiles(bc) == 2u);
    bc.codecMask |= EPI_VDEC_CODEC_HEVC;
    CHECK(EpiVideoCountProfiles(bc) == 3u);
    bc.outputFormatMask = 0u;
    CHECK(EpiVideoCountProfiles(bc) == 0u);
}

static void TestH264DxvaAssembler()
{
    // 1. Exp-Golomb ue(v)/se(v) roundtrip
    {
        EpiH264BitWriter bw;
        const uint32_t ues[] = { 0u, 1u, 2u, 3u, 7u, 15u, 63u, 127u, 255u, 1024u };
        const int32_t  ses[] = { 0, 1, -1, 2, -2, -26, 25, 127, -128 };
        for (uint32_t v : ues) bw.WriteUe(v);
        for (int32_t  v : ses) bw.WriteSe(v);
        bw.WriteRbspTrailingBits();
        EpiH264BitReader br(bw.buf.data(), bw.buf.size());
        for (uint32_t v : ues) CHECK(br.ReadUe() == v);
        for (int32_t  v : ses) CHECK(br.ReadSe() == v);
    }

    // 2. Emulation prevention insertion & removal
    {
        const uint8_t rbsp[] = { 0x00, 0x00, 0x00, 0x00, 0x01, 0xAA, 0x00, 0x00, 0x02, 0x00, 0x00, 0x03, 0x04 };
        std::vector<uint8_t> annexb;
        EpiH264EmitAnnexBNalu(annexb, 0x67u, rbsp, sizeof(rbsp));
        CHECK(annexb.size() > 5u + sizeof(rbsp));
        // Scan payload: never contains 00 00 00, 00 00 01, or 00 00 02
        int zeros = 0;
        for (size_t i = 5u; i < annexb.size(); ++i) {
            if (zeros == 2) CHECK(annexb[i] >= 0x03u);
            zeros = (annexb[i] == 0x00u) ? (zeros + 1) : 0;
        }
        // Roundtrip read back through EpiH264BitReader
        EpiH264BitReader br(annexb.data() + 5u, annexb.size() - 5u);
        for (size_t i = 0; i < sizeof(rbsp); ++i) CHECK(br.ReadBits(8) == rbsp[i]);
    }

    // 3. High profile 1080p (1920x1088 coded -> 1920x1080 cropped) SPS/PPS bit-level roundtrip
    {
        EpiDxvaPicParamsH264 pp = {};
        pp.wFrameWidthInMbsMinus1 = 119u; // 1920
        pp.wFrameHeightInMbsMinus1 = 67u; // 1088
        pp.num_ref_frames = 4u;
        pp.chroma_format_idc = 1u;
        pp.frame_mbs_only_flag = 1u;
        pp.transform_8x8_mode_flag = 1u;
        pp.entropy_coding_mode_flag = 1u;
        pp.direct_8x8_inference_flag = 1u;
        pp.log2_max_frame_num_minus4 = 0u;
        pp.pic_order_cnt_type = 0u;
        pp.log2_max_pic_order_cnt_lsb_minus4 = 2u;
        pp.num_ref_idx_l0_active_minus1 = 3u;
        pp.num_ref_idx_l1_active_minus1 = 1u;
        pp.weighted_pred_flag = 1u;
        pp.weighted_bipred_idc = 2u;
        pp.pic_init_qp_minus26 = -4;
        pp.chroma_qp_index_offset = -2;
        pp.second_chroma_qp_index_offset = 1;
        pp.deblocking_filter_control_present_flag = 1u;

        std::vector<uint8_t> sps, pps;
        EpiH264BuildSpsRbsp(pp, 1920u, 1080u, true, sps);
        EpiH264BuildPpsRbsp(pp, nullptr, 3u, true, false, pps);

        EpiH264BitReader sr(sps.data(), sps.size());
        CHECK(sr.ReadBits(8) == 100u); // High profile
        CHECK(sr.ReadBits(8) == 0u);   // constraints
        CHECK(sr.ReadBits(8) == 40u);  // Level 4.0 (120*68=8160<=8192, *4=32640<=32768)
        CHECK(sr.ReadUe() == 0u);      // sps_id
        CHECK(sr.ReadUe() == 1u);      // chroma_format_idc=4:2:0
        CHECK(sr.ReadUe() == 0u && sr.ReadUe() == 0u); // 8-bit
        CHECK(sr.ReadBit() == 0u && sr.ReadBit() == 0u); // bypass & scaling
        CHECK(sr.ReadUe() == 0u);      // log2_max_frame_num_minus4
        CHECK(sr.ReadUe() == 0u);      // poc_type
        CHECK(sr.ReadUe() == 2u);      // log2_max_pic_order_cnt_lsb_minus4
        CHECK(sr.ReadUe() == 4u);      // max_num_ref_frames
        CHECK(sr.ReadBit() == 0u);     // gaps allowed
        CHECK(sr.ReadUe() == 119u && sr.ReadUe() == 67u);
        CHECK(sr.ReadBit() == 1u && sr.ReadBit() == 1u); // frame_mbs_only, direct_8x8
        CHECK(sr.ReadBit() == 1u);     // cropping enabled
        CHECK(sr.ReadUe() == 0u && sr.ReadUe() == 0u && sr.ReadUe() == 0u && sr.ReadUe() == 4u); // cropBottom=4 (8 px)

        EpiH264BitReader pr(pps.data(), pps.size());
        CHECK(pr.ReadUe() == 3u);      // pps_id=3
        CHECK(pr.ReadUe() == 0u);      // sps_id=0
        CHECK(pr.ReadBit() == 1u);     // CABAC
        CHECK(pr.ReadBit() == 0u);     // bottom_field_poc
        CHECK(pr.ReadUe() == 0u);      // slice groups
        CHECK(pr.ReadUe() == 3u && pr.ReadUe() == 1u);
        CHECK(pr.ReadBit() == 1u && pr.ReadBits(2) == 2u);
        CHECK(pr.ReadSe() == -4 && pr.ReadSe() == 0 && pr.ReadSe() == -2);
        CHECK(pr.ReadBit() == 1u && pr.ReadBit() == 0u && pr.ReadBit() == 0u);
        CHECK(pr.ReadBit() == 1u && pr.ReadBit() == 0u && pr.ReadSe() == 1); // 8x8, no scaling, second_chroma_qp
    }

    // 4. Assembler: IDR emits SPS+PPS, identical P-frame omits them, PPS change re-emits them, 3B/4B start codes handled
    {
        EpiDxvaPicParamsH264 pp = {};
        pp.wFrameWidthInMbsMinus1 = 19u; // 320
        pp.wFrameHeightInMbsMinus1 = 14u; // 240
        pp.num_ref_frames = 2u;
        pp.frame_mbs_only_flag = 1u;

        // Build synthetic IDR slice (nal_type=5, first_mb=0, slice_type=7 (I), pps_id=3)
        EpiH264BitWriter idrBw;
        idrBw.WriteUe(0u); idrBw.WriteUe(7u); idrBw.WriteUe(3u); idrBw.WriteBits(0xABu, 8);
        std::vector<uint8_t> idrBs;
        idrBs.push_back(0x00u); idrBs.push_back(0x00u); idrBs.push_back(0x01u); // 3-byte start code
        idrBs.push_back(0x65u);
        idrBs.insert(idrBs.end(), idrBw.buf.begin(), idrBw.buf.end());

        EpiDxvaSliceH264Short sl = { 0u, (uint32_t)idrBs.size(), 0u };
        EpiH264DxvaAssembler asmblr;
        std::vector<uint8_t> out;
        bool emittedHdr = false, isIdr = false;
        CHECK(asmblr.Assemble(pp, nullptr, &sl, 1u, idrBs.data(), idrBs.size(), 320u, 240u, out, &emittedHdr, &isIdr));
        CHECK(emittedHdr && isIdr);
        CHECK(out.size() > 10u && out[0] == 0u && out[1] == 0u && out[2] == 0u && out[3] == 1u && out[4] == 0x67u);

        // Build non-IDR P slice with same pps_id=3
        EpiH264BitWriter pBw;
        pBw.WriteUe(0u); pBw.WriteUe(0u); pBw.WriteUe(3u); pBw.WriteBits(0xCDu, 8);
        std::vector<uint8_t> pBs = { 0x00u, 0x00u, 0x00u, 0x01u, 0x41u };
        pBs.insert(pBs.end(), pBw.buf.begin(), pBw.buf.end());
        EpiDxvaSliceH264Short pSl = { 0u, (uint32_t)pBs.size(), 0u };
        CHECK(asmblr.Assemble(pp, nullptr, &pSl, 1u, pBs.data(), pBs.size(), 320u, 240u, out, &emittedHdr, &isIdr));
        CHECK(!emittedHdr && !isIdr);
        CHECK(out[4] == 0x41u);

        // Change qp -> re-emits SPS+PPS
        pp.pic_init_qp_minus26 = 2;
        CHECK(asmblr.Assemble(pp, nullptr, &pSl, 1u, pBs.data(), pBs.size(), 320u, 240u, out, &emittedHdr, &isIdr));
        CHECK(emittedHdr && !isIdr);
        CHECK(out[4] == 0x67u);
    }

    // 5. ABI v5 sanity
    CHECK(EPI_VPU_ABI_VERSION == 5u);
    CHECK(EPI_VPU_IOCTL_DEC_DEQUEUE != 0u);
    CHECK((EPI_VPU_IOCTL_DEC_DEQUEUE & 3u) == METHOD_OUT_DIRECT);
}

static void TestHevcDxvaAssembler()
{
    auto readPtl = [](EpiH264BitReader& r, uint8_t& outProfile, uint8_t& outLevel) {
        CHECK(r.ReadBits(2) == 0u);          // general_profile_space
        CHECK(r.ReadBit() == 0u);            // general_tier_flag
        outProfile = (uint8_t)r.ReadBits(5); // general_profile_idc
        CHECK(r.ReadBits(32) == 0x60000000u);
        CHECK(r.ReadBit() == 1u && r.ReadBit() == 0u && r.ReadBit() == 1u && r.ReadBit() == 1u);
        CHECK(r.ReadBits(12) == 0u && r.ReadBits(32) == 0u);
        outLevel = (uint8_t)r.ReadBits(8);
    };

    // 1. Emulation prevention insertion & removal with 2-byte HEVC NAL header
    {
        const uint8_t rbsp[] = { 0x00, 0x00, 0x00, 0x00, 0x01, 0x55, 0x00, 0x00, 0x02, 0x00, 0x00, 0x03, 0x07 };
        std::vector<uint8_t> annexb;
        EpiHevcEmitAnnexBNalu(annexb, 0x42u, 0x01u, rbsp, sizeof(rbsp));
        CHECK(annexb.size() > 6u + sizeof(rbsp));
        CHECK(annexb[4] == 0x42u && annexb[5] == 0x01u);
        int zeros = 0;
        for (size_t i = 6u; i < annexb.size(); ++i) {
            if (zeros == 2) CHECK(annexb[i] >= 0x03u);
            zeros = (annexb[i] == 0x00u) ? (zeros + 1) : 0;
        }
        EpiHevcRawBitReader br(annexb.data() + 6u, annexb.size() - 6u);
        for (size_t i = 0; i < sizeof(rbsp); ++i) CHECK(br.ReadBits(8) == rbsp[i]);
    }

    // 2. VPS, SPS (1920x1088 coded -> 1920x1080 crop + custom Qmatrix + num_st_rps=0), and PPS roundtrip
    {
        EpiDxvaPicParamsHEVC pp = {};
        pp.PicWidthInMinCbsY = 240u;  // 1920 with 8x8 MinCb
        pp.PicHeightInMinCbsY = 136u; // 1088 with 8x8 MinCb
        pp.chroma_format_idc = 1u;
        pp.log2_max_pic_order_cnt_lsb_minus4 = 4u; // 8-bit POC LSB
        pp.sps_max_dec_pic_buffering_minus1 = 4u;
        pp.log2_min_luma_coding_block_size_minus3 = 0u;
        pp.log2_diff_max_min_luma_coding_block_size = 3u; // CTB 64
        pp.log2_min_transform_block_size_minus2 = 0u;
        pp.log2_diff_max_min_transform_block_size = 3u;   // TB 32
        pp.max_transform_hierarchy_depth_inter = 2u;
        pp.max_transform_hierarchy_depth_intra = 2u;
        pp.num_short_term_ref_pic_sets = 5u; // SPS must still emit 0
        pp.num_ref_idx_l0_default_active_minus1 = 1u;
        pp.num_ref_idx_l1_default_active_minus1 = 0u;
        pp.init_qp_minus26 = -3;
        pp.scaling_list_enabled_flag = 1u;
        pp.amp_enabled_flag = 1u;
        pp.sample_adaptive_offset_enabled_flag = 1u;
        pp.sps_temporal_mvp_enabled_flag = 1u;
        pp.strong_intra_smoothing_enabled_flag = 1u;
        pp.sign_data_hiding_enabled_flag = 1u;
        pp.cabac_init_present_flag = 1u;
        pp.cu_qp_delta_enabled_flag = 1u;
        pp.diff_cu_qp_delta_depth = 1u;
        pp.pps_cb_qp_offset = -1;
        pp.pps_cr_qp_offset = 2;
        pp.pps_slice_chroma_qp_offsets_present_flag = 1u;
        pp.weighted_pred_flag = 1u;
        pp.tiles_enabled_flag = 1u;
        pp.uniform_spacing_flag = 0u;
        pp.num_tile_columns_minus1 = 1u;
        pp.num_tile_rows_minus1 = 1u;
        pp.column_width_minus1[0] = 14u;
        pp.row_height_minus1[0] = 8u;
        pp.loop_filter_across_tiles_enabled_flag = 1u;
        pp.pps_loop_filter_across_slices_enabled_flag = 1u;
        pp.deblocking_filter_override_enabled_flag = 1u;
        pp.pps_deblocking_filter_disabled_flag = 0u;
        pp.pps_beta_offset_div2 = -1;
        pp.pps_tc_offset_div2 = 1;
        pp.lists_modification_present_flag = 1u;
        pp.log2_parallel_merge_level_minus2 = 1u;

        EpiDxvaQmatrixHEVC qm = {};
        for (int m = 0; m < 6; ++m) {
            for (int i = 0; i < 16; ++i) qm.ucScalingLists0[m][i] = (uint8_t)(16 + m + i);
            for (int i = 0; i < 64; ++i) qm.ucScalingLists1[m][i] = (uint8_t)(16 + (i & 7));
            for (int i = 0; i < 64; ++i) qm.ucScalingLists2[m][i] = (uint8_t)(20 + (i & 3));
            qm.ucScalingListDCCoefSizeID2[m] = (uint8_t)(16 + m);
        }
        for (int m = 0; m < 2; ++m) {
            for (int i = 0; i < 64; ++i) qm.ucScalingLists3[m][i] = (uint8_t)(18 + m);
            qm.ucScalingListDCCoefSizeID3[m] = (uint8_t)(17 + m);
        }

        std::vector<uint8_t> vps, sps, pps;
        EpiHevcBuildVpsRbsp(pp, vps);
        EpiHevcBuildSpsRbsp(pp, &qm, 1920u, 1080u, sps);
        EpiHevcBuildPpsRbsp(pp, 2u, pps);

        uint8_t prof = 0, lvl = 0;
        EpiH264BitReader vr(vps.data(), vps.size());
        CHECK(vr.ReadBits(4) == 0u && vr.ReadBit() == 1u && vr.ReadBit() == 1u);
        CHECK(vr.ReadBits(6) == 0u && vr.ReadBits(3) == 0u && vr.ReadBit() == 1u && vr.ReadBits(16) == 0xFFFFu);
        readPtl(vr, prof, lvl);
        CHECK(prof == 1u && lvl == 120u); // Main profile, Level 4.0 (1920x1088)
        CHECK(vr.ReadBit() == 0u && vr.ReadUe() == 4u && vr.ReadUe() == 4u && vr.ReadUe() == 0u);

        EpiH264BitReader sr(sps.data(), sps.size());
        CHECK(sr.ReadBits(4) == 0u && sr.ReadBits(3) == 0u && sr.ReadBit() == 1u);
        readPtl(sr, prof, lvl);
        CHECK(prof == 1u && lvl == 120u);
        CHECK(sr.ReadUe() == 0u && sr.ReadUe() == 1u);       // sps_id=0, 4:2:0
        CHECK(sr.ReadUe() == 1920u && sr.ReadUe() == 1088u); // coded dimensions
        CHECK(sr.ReadBit() == 1u);                           // conformance_window_flag
        CHECK(sr.ReadUe() == 0u && sr.ReadUe() == 0u && sr.ReadUe() == 0u && sr.ReadUe() == 4u);
        CHECK(sr.ReadUe() == 0u && sr.ReadUe() == 0u && sr.ReadUe() == 4u);
        CHECK(sr.ReadBit() == 0u && sr.ReadUe() == 4u && sr.ReadUe() == 4u && sr.ReadUe() == 0u);
        CHECK(sr.ReadUe() == 0u && sr.ReadUe() == 3u && sr.ReadUe() == 0u && sr.ReadUe() == 3u);
        CHECK(sr.ReadUe() == 2u && sr.ReadUe() == 2u);
        CHECK(sr.ReadBit() == 1u && sr.ReadBit() == 1u);     // scaling_list_enabled + present
        for (int sizeId = 0; sizeId < 4; ++sizeId) {
            const int step = (sizeId == 3) ? 3 : 1;
            const int coefNum = (sizeId == 0) ? 16 : 64;
            for (int matrixId = 0; matrixId < 6; matrixId += step) {
                CHECK(sr.ReadBit() == 1u);
                int nextCoef = 8;
                if (sizeId >= 2) {
                    const int dc = sr.ReadSe() + 8;
                    const int expDc = (sizeId == 2) ? qm.ucScalingListDCCoefSizeID2[matrixId]
                                                    : qm.ucScalingListDCCoefSizeID3[matrixId / 3];
                    CHECK(dc == expDc);
                    nextCoef = dc;
                }
                for (int i = 0; i < coefNum; ++i) {
                    nextCoef = (nextCoef + sr.ReadSe() + 256) & 0xFF;
                    const int exp = (sizeId == 0) ? qm.ucScalingLists0[matrixId][i]
                                  : (sizeId == 1) ? qm.ucScalingLists1[matrixId][i]
                                  : (sizeId == 2) ? qm.ucScalingLists2[matrixId][i]
                                                  : qm.ucScalingLists3[matrixId / 3][i];
                    CHECK(nextCoef == exp);
                }
            }
        }
        CHECK(sr.ReadBit() == 1u && sr.ReadBit() == 1u && sr.ReadBit() == 0u); // amp, sao, !pcm
        CHECK(sr.ReadUe() == 0u); // num_short_term_ref_pic_sets == 0!
        CHECK(sr.ReadBit() == 0u && sr.ReadBit() == 1u && sr.ReadBit() == 1u); // !lt, tmvp, strong_intra

        EpiH264BitReader pr(pps.data(), pps.size());
        CHECK(pr.ReadUe() == 2u && pr.ReadUe() == 0u); // pps_id=2, sps_id=0
        CHECK(pr.ReadBit() == 0u && pr.ReadBit() == 0u && pr.ReadBits(3) == 0u);
        CHECK(pr.ReadBit() == 1u && pr.ReadBit() == 1u); // sign_data_hiding, cabac_init
        CHECK(pr.ReadUe() == 1u && pr.ReadUe() == 0u && pr.ReadSe() == -3);
        CHECK(pr.ReadBit() == 0u && pr.ReadBit() == 0u && pr.ReadBit() == 1u && pr.ReadUe() == 1u);
        CHECK(pr.ReadSe() == -1 && pr.ReadSe() == 2 && pr.ReadBit() == 1u);
        CHECK(pr.ReadBit() == 1u && pr.ReadBit() == 0u && pr.ReadBit() == 0u);
        CHECK(pr.ReadBit() == 1u && pr.ReadBit() == 0u); // tiles=1, wpp=0
        CHECK(pr.ReadUe() == 1u && pr.ReadUe() == 1u && pr.ReadBit() == 0u);
        CHECK(pr.ReadUe() == 14u && pr.ReadUe() == 8u && pr.ReadBit() == 1u);
        CHECK(pr.ReadBit() == 1u && pr.ReadBit() == 1u && pr.ReadBit() == 1u && pr.ReadBit() == 0u);
        CHECK(pr.ReadSe() == -1 && pr.ReadSe() == 1);
        CHECK(pr.ReadBit() == 0u && pr.ReadBit() == 1u && pr.ReadUe() == 1u && pr.ReadBit() == 0u);
    }

    // 3. Slice header short_term_ref_pic_set_sps_flag 1 -> 0 inlining with neg + pos + StFoll + untouched CABAC payload
    {
        EpiDxvaPicParamsHEVC pp = {};
        pp.PicWidthInMinCbsY = 160u; // 1280x720
        pp.PicHeightInMinCbsY = 90u;
        pp.chroma_format_idc = 1u;
        pp.log2_max_pic_order_cnt_lsb_minus4 = 4u; // 8-bit POC
        pp.sps_max_dec_pic_buffering_minus1 = 6u;
        pp.log2_min_luma_coding_block_size_minus3 = 0u;
        pp.log2_diff_max_min_luma_coding_block_size = 3u;
        pp.num_short_term_ref_pic_sets = 4u; // idx width = 2 bits
        pp.num_ref_idx_l0_default_active_minus1 = 1u;
        pp.num_ref_idx_l1_default_active_minus1 = 0u;
        pp.sample_adaptive_offset_enabled_flag = 1u;
        pp.sps_temporal_mvp_enabled_flag = 1u;
        pp.cabac_init_present_flag = 1u;
        pp.pps_loop_filter_across_slices_enabled_flag = 1u;
        pp.CurrPicOrderCntVal = 10;
        memset(pp.RefPicList, 0xFF, sizeof(pp.RefPicList));
        memset(pp.RefPicSetStCurrBefore, 0xFF, sizeof(pp.RefPicSetStCurrBefore));
        memset(pp.RefPicSetStCurrAfter, 0xFF, sizeof(pp.RefPicSetStCurrAfter));
        memset(pp.RefPicSetLtCurr, 0xFF, sizeof(pp.RefPicSetLtCurr));
        // Unsorted DPB entries: POC 6 (-4, StFoll), 9 (-1, used), 13 (+3, used), 8 (-2, used), 11 (+1, StFoll)
        const int32_t pocs[5] = { 6, 9, 13, 8, 11 };
        for (int i = 0; i < 5; ++i) {
            pp.RefPicList[i].Index7Bits = (uint8_t)i;
            pp.RefPicList[i].AssociatedFlag = 0u;
            pp.PicOrderCntValList[i] = pocs[i];
        }
        pp.RefPicSetStCurrBefore[0] = 1u; // POC 9 (-1)
        pp.RefPicSetStCurrBefore[1] = 3u; // POC 8 (-2)
        pp.RefPicSetStCurrAfter[0] = 2u;  // POC 13 (+3)

        // Build synthetic non-IDR TRAIL_R (type=1, hdr=0x02,0x01) B-slice with sps_flag=1, idx=2
        EpiH264BitWriter sh;
        sh.WriteBit(1u);       // first_slice_segment_in_pic_flag
        sh.WriteUe(0u);        // pps_id = 0
        sh.WriteUe(0u);        // slice_type = B (0)
        sh.WriteBits(10u, 8);  // slice_pic_order_cnt_lsb
        sh.WriteBit(1u);       // short_term_ref_pic_set_sps_flag = 1
        sh.WriteBits(2u, 2);   // short_term_ref_pic_set_idx = 2
        sh.WriteBit(1u);       // slice_temporal_mvp_enabled_flag
        sh.WriteBit(1u);       // slice_sao_luma_flag
        sh.WriteBit(0u);       // slice_sao_chroma_flag
        sh.WriteBit(0u);       // num_ref_idx_active_override_flag
        sh.WriteBit(0u);       // mvd_l1_zero_flag
        sh.WriteBit(1u);       // cabac_init_flag
        sh.WriteBit(1u);       // collocated_from_l0_flag
        sh.WriteUe(0u);        // collocated_ref_idx (l0 active minus1 = 1)
        sh.WriteUe(0u);        // five_minus_max_num_merge_cand
        sh.WriteSe(-2);        // slice_qp_delta
        sh.WriteBit(1u);       // slice_loop_filter_across_slices_enabled_flag
        sh.WriteRbspTrailingBits();

        // CABAC payload starting with 0x00, 0x00, 0x01 pattern to also verify EP seam safety.
        const uint8_t cabacRbsp[] = { 0x00, 0x00, 0x01, 0x5A, 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x00, 0x00, 0x80 };
        std::vector<uint8_t> inSlice;
        inSlice.push_back(0x02u);
        inSlice.push_back(0x01u);
        int zc = 0;
        EpiHevcEmitRbspWithEp(inSlice, sh.buf.data(), sh.buf.size(), zc);
        EpiHevcEmitRbspWithEp(inSlice, cabacRbsp, sizeof(cabacRbsp), zc);

        std::vector<uint8_t> outSlice;
        bool rewritten = false;
        CHECK(EpiHevcInlineSliceRps(pp, inSlice.data(), inSlice.size(), outSlice, &rewritten));
        CHECK(rewritten);
        CHECK(outSlice[0] == 0x02u && outSlice[1] == 0x01u);
        // Verify no forbidden 00 00 00/01/02 sequence anywhere in rewritten NALU
        int zeros = 0;
        for (size_t i = 2u; i < outSlice.size(); ++i) {
            if (zeros == 2) CHECK(outSlice[i] >= 0x03u);
            zeros = (outSlice[i] == 0x00u) ? (zeros + 1) : 0;
        }
        // Parse rewritten slice header back and verify inline RPS & exact CABAC payload
        EpiHevcRawBitReader rr(outSlice.data() + 2u, outSlice.size() - 2u);
        CHECK(rr.ReadBit() == 1u && rr.ReadUe() == 0u && rr.ReadUe() == 0u && rr.ReadBits(8) == 10u);
        CHECK(rr.ReadBit() == 0u); // short_term_ref_pic_set_sps_flag == 0!
        CHECK(rr.ReadUe() == 3u && rr.ReadUe() == 2u); // 3 negative (-1,-2,-4), 2 positive (+1,+3)
        // S0: -1 (used=1), -2 (used=1), -4 (used=0)
        CHECK(rr.ReadUe() == 0u && rr.ReadBit() == 1u); // delta=-1
        CHECK(rr.ReadUe() == 0u && rr.ReadBit() == 1u); // delta=-2
        CHECK(rr.ReadUe() == 1u && rr.ReadBit() == 0u); // delta=-4 (StFoll!)
        // S1: +1 (used=0), +3 (used=1)
        CHECK(rr.ReadUe() == 0u && rr.ReadBit() == 0u); // delta=+1 (StFoll!)
        CHECK(rr.ReadUe() == 1u && rr.ReadBit() == 1u); // delta=+3
        // Rest of slice header intact
        CHECK(rr.ReadBit() == 1u && rr.ReadBit() == 1u && rr.ReadBit() == 0u);
        CHECK(rr.ReadBit() == 0u && rr.ReadBit() == 0u && rr.ReadBit() == 1u);
        CHECK(rr.ReadBit() == 1u && rr.ReadUe() == 0u && rr.ReadUe() == 0u);
        CHECK(rr.ReadSe() == -2 && rr.ReadBit() == 1u);
        CHECK(rr.ReadBit() == 1u); // alignment_bit_equal_to_one
        while (rr.hasByte) CHECK(rr.ReadBit() == 0u);
        for (size_t i = 0; i < sizeof(cabacRbsp); ++i) CHECK(rr.ReadBits(8) == cabacRbsp[i]);
        CHECK(!rr.eof);
    }

    // 4. sps_flag=0 with num_short_term_ref_pic_sets=0 passes verbatim; with >0 strips inter_pred=0 bit cleanly
    {
        EpiDxvaPicParamsHEVC pp = {};
        pp.PicWidthInMinCbsY = 160u;
        pp.PicHeightInMinCbsY = 90u;
        pp.chroma_format_idc = 1u;
        pp.log2_max_pic_order_cnt_lsb_minus4 = 4u;
        pp.num_short_term_ref_pic_sets = 0u;
        EpiH264BitWriter sh;
        sh.WriteBit(1u); sh.WriteUe(0u); sh.WriteUe(1u); sh.WriteBits(2u, 8);
        sh.WriteBit(0u); sh.WriteUe(0u); sh.WriteUe(0u); sh.WriteBit(0u); sh.WriteUe(0u); sh.WriteSe(0);
        sh.WriteRbspTrailingBits();
        std::vector<uint8_t> inSlice = { 0x02u, 0x01u };
        inSlice.insert(inSlice.end(), sh.buf.begin(), sh.buf.end());
        inSlice.push_back(0xCAu);
        std::vector<uint8_t> outSlice;
        bool rewritten = false;
        CHECK(!EpiHevcInlineSliceRps(pp, inSlice.data(), inSlice.size(), outSlice, &rewritten));
        CHECK(!rewritten);

        // Now num_short_term_ref_pic_sets = 2, sps_flag = 0, inter_ref_pic_set_prediction_flag = 0
        pp.num_short_term_ref_pic_sets = 2u;
        EpiH264BitWriter sh2;
        sh2.WriteBit(1u); sh2.WriteUe(0u); sh2.WriteUe(1u); sh2.WriteBits(2u, 8);
        sh2.WriteBit(0u); // sps_flag = 0
        sh2.WriteBit(0u); // inter_ref_pic_set_prediction_flag = 0 (must be dropped)
        sh2.WriteUe(1u); sh2.WriteUe(0u); sh2.WriteUe(0u); sh2.WriteBit(1u); // -1 used
        sh2.WriteBit(0u); sh2.WriteUe(0u); sh2.WriteSe(1);
        sh2.WriteRbspTrailingBits();
        std::vector<uint8_t> in2 = { 0x02u, 0x01u };
        in2.insert(in2.end(), sh2.buf.begin(), sh2.buf.end());
        in2.push_back(0x77u);
        CHECK(EpiHevcInlineSliceRps(pp, in2.data(), in2.size(), outSlice, &rewritten) && rewritten);
        EpiHevcRawBitReader r2(outSlice.data() + 2u, outSlice.size() - 2u);
        CHECK(r2.ReadBit() == 1u && r2.ReadUe() == 0u && r2.ReadUe() == 1u && r2.ReadBits(8) == 2u);
        CHECK(r2.ReadBit() == 0u && r2.ReadUe() == 1u && r2.ReadUe() == 0u && r2.ReadUe() == 0u && r2.ReadBit() == 1u);
        CHECK(r2.ReadBit() == 0u && r2.ReadUe() == 0u && r2.ReadSe() == 1 && r2.ReadBit() == 1u);
        while (r2.hasByte) CHECK(r2.ReadBit() == 0u);
        CHECK(r2.ReadBits(8) == 0x77u);
    }

    // 5. Assembler: IDR emits VPS+SPS+PPS, identical P-frame omits headers, PPS change re-emits VPS+SPS+PPS
    {
        EpiDxvaPicParamsHEVC pp = {};
        pp.PicWidthInMinCbsY = 40u;  // 320
        pp.PicHeightInMinCbsY = 30u; // 240
        pp.chroma_format_idc = 1u;
        pp.log2_max_pic_order_cnt_lsb_minus4 = 4u;
        pp.sps_max_dec_pic_buffering_minus1 = 3u;
        pp.num_short_term_ref_pic_sets = 2u;
        pp.IrapPicFlag = 1u;
        pp.IdrPicFlag = 1u;
        memset(pp.RefPicList, 0xFF, sizeof(pp.RefPicList));
        memset(pp.RefPicSetStCurrBefore, 0xFF, sizeof(pp.RefPicSetStCurrBefore));
        memset(pp.RefPicSetStCurrAfter, 0xFF, sizeof(pp.RefPicSetStCurrAfter));
        memset(pp.RefPicSetLtCurr, 0xFF, sizeof(pp.RefPicSetLtCurr));

        EpiH264BitWriter idrBw;
        idrBw.WriteBit(1u); idrBw.WriteBit(0u); idrBw.WriteUe(3u); idrBw.WriteUe(2u); idrBw.WriteSe(0);
        idrBw.WriteRbspTrailingBits();
        std::vector<uint8_t> idrBs = { 0x00u, 0x00u, 0x01u, 0x26u, 0x01u }; // IDR_W_RADL (19), 3-byte SC
        idrBs.insert(idrBs.end(), idrBw.buf.begin(), idrBw.buf.end());
        EpiDxvaSliceShort idrSl = { 0u, (uint32_t)idrBs.size(), 0u };

        EpiHevcDxvaAssembler asmblr;
        std::vector<uint8_t> out;
        bool emitted = false, irap = false;
        CHECK(asmblr.Assemble(pp, nullptr, &idrSl, 1u, idrBs.data(), idrBs.size(), 320u, 240u, out, &emitted, &irap));
        CHECK(emitted && irap);
        CHECK(out.size() > 20u && out[0] == 0u && out[1] == 0u && out[2] == 0u && out[3] == 1u && out[4] == 0x40u);

        // Non-IRAP P-frame referencing POC 0 with sps_flag=1
        pp.IrapPicFlag = 0u; pp.IdrPicFlag = 0u; pp.IntraPicFlag = 0u;
        pp.CurrPicOrderCntVal = 1;
        pp.RefPicList[0].bPicEntry = 0u; pp.PicOrderCntValList[0] = 0; pp.RefPicSetStCurrBefore[0] = 0u;
        EpiH264BitWriter pBw;
        pBw.WriteBit(1u); pBw.WriteUe(3u); pBw.WriteUe(1u); pBw.WriteBits(1u, 8);
        pBw.WriteBit(1u); pBw.WriteBit(0u); pBw.WriteBit(0u); pBw.WriteUe(0u); pBw.WriteSe(0);
        pBw.WriteRbspTrailingBits();
        std::vector<uint8_t> pBs = { 0x00u, 0x00u, 0x00u, 0x01u, 0x02u, 0x01u };
        pBs.insert(pBs.end(), pBw.buf.begin(), pBw.buf.end());
        pBs.push_back(0xEBu);
        EpiDxvaSliceShort pSl = { 0u, (uint32_t)pBs.size(), 0u };
        CHECK(asmblr.Assemble(pp, nullptr, &pSl, 1u, pBs.data(), pBs.size(), 320u, 240u, out, &emitted, &irap));
        CHECK(!emitted && !irap);
        CHECK(out[4] == 0x02u && out[5] == 0x01u);

        // QP change triggers VPS+SPS+PPS re-emission
        pp.init_qp_minus26 = 3;
        CHECK(asmblr.Assemble(pp, nullptr, &pSl, 1u, pBs.data(), pBs.size(), 320u, 240u, out, &emitted, &irap));
        CHECK(emitted && !irap);
        CHECK(out[4] == 0x40u);
    }

    // 6. sps_flag=0 with num_short_term_ref_pic_sets>0 and inter_ref_pic_set_prediction_flag=1 -> inline RPS
    {
        EpiDxvaPicParamsHEVC pp = {};
        pp.PicWidthInMinCbsY = 80u;
        pp.PicHeightInMinCbsY = 45u;
        pp.chroma_format_idc = 1u;
        pp.log2_max_pic_order_cnt_lsb_minus4 = 4u;
        pp.sps_max_dec_pic_buffering_minus1 = 4u;
        pp.num_short_term_ref_pic_sets = 2u;
        pp.ucNumDeltaPocsOfRefRpsIdx = 1u; // 2 iterations (j = 0..1)
        pp.CurrPicOrderCntVal = 4;
        memset(pp.RefPicList, 0xFF, sizeof(pp.RefPicList));
        memset(pp.RefPicSetStCurrBefore, 0xFF, sizeof(pp.RefPicSetStCurrBefore));
        memset(pp.RefPicSetStCurrAfter, 0xFF, sizeof(pp.RefPicSetStCurrAfter));
        memset(pp.RefPicSetLtCurr, 0xFF, sizeof(pp.RefPicSetLtCurr));
        pp.RefPicList[0].bPicEntry = 0u; pp.PicOrderCntValList[0] = 3; pp.RefPicSetStCurrBefore[0] = 0u;

        EpiH264BitWriter sh;
        sh.WriteBit(1u); sh.WriteUe(0u); sh.WriteUe(1u); sh.WriteBits(4u, 8);
        sh.WriteBit(0u); // sps_flag = 0
        sh.WriteBit(1u); // inter_ref_pic_set_prediction_flag = 1
        sh.WriteUe(0u);  // delta_idx_minus1
        sh.WriteBit(0u); // delta_rps_sign
        sh.WriteUe(0u);  // abs_delta_rps_minus1
        sh.WriteBit(1u); // used[0] = 1
        sh.WriteBit(0u); sh.WriteBit(0u); // used[1] = 0, use_delta[1] = 0
        sh.WriteBit(0u); sh.WriteUe(0u); sh.WriteSe(-1);
        sh.WriteRbspTrailingBits();

        std::vector<uint8_t> in = { 0x02u, 0x01u };
        in.insert(in.end(), sh.buf.begin(), sh.buf.end());
        in.push_back(0x99u);
        std::vector<uint8_t> out;
        bool rewritten = false;
        CHECK(EpiHevcInlineSliceRps(pp, in.data(), in.size(), out, &rewritten) && rewritten);
        EpiHevcRawBitReader rr(out.data() + 2u, out.size() - 2u);
        CHECK(rr.ReadBit() == 1u && rr.ReadUe() == 0u && rr.ReadUe() == 1u && rr.ReadBits(8) == 4u);
        CHECK(rr.ReadBit() == 0u && rr.ReadUe() == 1u && rr.ReadUe() == 0u && rr.ReadUe() == 0u && rr.ReadBit() == 1u);
        CHECK(rr.ReadBit() == 0u && rr.ReadUe() == 0u && rr.ReadSe() == -1 && rr.ReadBit() == 1u);
        while (rr.hasByte) CHECK(rr.ReadBit() == 0u);
        CHECK(rr.ReadBits(8) == 0x99u);
    }
}

static void TestKmdResidencyResume()
{
    CHECK(EpiVkShouldResumeKmdResidency(true, 1000u, 1000u));
    CHECK(EpiVkShouldResumeKmdResidency(false, 0u, 1000u));
    CHECK(EpiVkShouldResumeKmdResidency(false, 1000u, 999u));
    CHECK(!EpiVkShouldResumeKmdResidency(false, 1000u, 1000u));
    CHECK(!EpiVkShouldResumeKmdResidency(false, 1000u, 1000u + EPI_VK_KMD_RESUME_GAP_MS - 1u));
    CHECK(EpiVkShouldResumeKmdResidency(false, 1000u, 1000u + EPI_VK_KMD_RESUME_GAP_MS));
    CHECK(EpiVkShouldResumeKmdResidency(true, 1000u, 1016u));
}

int main()
{
    const auto colorFlags = EpiVkImageBaseFlags(false, 1);
    CHECK(colorFlags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    CHECK(colorFlags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT);
    CHECK(EpiVkImageBaseFlags(true, 1) == VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    CHECK(EpiVkImageBaseFlags(false, 4) == VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    const auto bgra = EpiVkGetFormatInfo(DXGI_FORMAT_B8G8R8A8_UNORM);
    CHECK(EpiVkViewFormat(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, bgra).vkFmt != bgra.vkFmt);
    CHECK(EpiVkDynamicStrideFits(0, 16, 4));
    CHECK(EpiVkDynamicStrideFits(20, 16, 4));
    CHECK(!EpiVkDynamicStrideFits(16, 16, 4));
    CHECK(!EpiVkDynamicStrideFits(16, UINT32_MAX, 4));
    TestEnumBitfields();
    TestBindings();
    TestLayouts();
    TestBufferViews();
    TestRenaming();
    TestSequenceLock();
    TestPlacement();
    TestHazards();
    TestProbe();
    TestNumbers();
    TestFormats();
    TestMutableFormatList();
    TestFlushPlan();
    TestKmdResidencyResume();
    TestSubAllocator();
    TestFeatureLevel12Caps();
    TestTiledHelpersAndFormats();
    TestNv12AndVideoHelpers();
    TestH264DxvaAssembler();
    TestHevcDxvaAssembler();
    printf("umd_vk_test: %d checks, %d failures\n", g_Checks, g_Fails);
    return g_Fails ? 1 : 0;
}
