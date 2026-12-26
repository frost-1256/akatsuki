// SPDX-License-Identifier: MIT
// Arithmetic, bookkeeping and format tables of epiumd_vk.dll (umd_vk/epiumd_vk_util.h and epiumd_vk_fmt.h). Nothing
// here creates a D3D or Vulkan device.
#pragma warning(disable : 4201 4324 4471)
#include "../../src/epinephrine/umd_vk/epiumd_vk_fmt.h"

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

int main()
{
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
    printf("umd_vk_test: %d checks, %d failures\n", g_Checks, g_Fails);
    return g_Fails ? 1 : 0;
}
