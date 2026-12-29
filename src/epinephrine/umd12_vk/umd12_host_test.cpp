// SPDX-License-Identifier: MIT
// Host unit tests for Epinephrine D3D12 UMD (epiumd12_vk.dll).
// Verifies: format mapping, descriptor CPU/GPU handle encoding, heap/resource layout math,
// D3d12Apps opt-in matching, Sync2 state transitions, RTS0 v1.0/v1.1 root signature parser & planner,
// and real DXIL (SM 6.0) -> SPIR-V compilation (full DXBC container + stripped DxilProgramHeader).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "epiumd12_vk_util.h"
#include "epiumd12_vk_rs.h"
#include "epiumd12_vk_dxil.h"
#include "epiumd12_vk_cache.h"

#include "tri_vs.h"
#include "tri_ps.h"
#include "tri_anim_vs.h"
#include "comp_cs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_Fail = 0;

#define EXPECT_TRUE(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++g_Fail; \
    } \
} while (0)

#define EXPECT_EQ(a, b) do { \
    const auto _va = (a); \
    const auto _vb = (b); \
    if (!(_va == _vb)) { \
        fprintf(stderr, "FAIL %s:%d: %s (%llu) != %s (%llu)\n", __FILE__, __LINE__, #a, (unsigned long long)_va, #b, (unsigned long long)_vb); \
        ++g_Fail; \
    } \
} while (0)

static void TestFormatMapping()
{
    {
        const auto f = EpiVk12GetFormatInfo(87); // DXGI_FORMAT_B8G8R8A8_UNORM
        EXPECT_EQ(f.vkFmt, 44u);
        EXPECT_EQ(f.blockW, 1u);
        EXPECT_EQ(f.blockH, 1u);
        EXPECT_EQ(f.blockBytes, 4u);
        EXPECT_EQ(f.aspect, (uint32_t)EPI_VK12_ASPECT_COLOR);
        EXPECT_TRUE(!f.isSrgb && !f.isDepth && !f.isStencil && !f.isTypeless);
    }
    {
        const auto f = EpiVk12GetFormatInfo(91); // DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
        EXPECT_EQ(f.vkFmt, 50u);
        EXPECT_TRUE(f.isSrgb);
    }
    {
        const auto f = EpiVk12GetFormatInfo(28); // R8G8B8A8_UNORM
        EXPECT_EQ(f.vkFmt, 37u);
        EXPECT_EQ(f.blockBytes, 4u);
    }
    {
        const auto f = EpiVk12GetFormatInfo(10); // R16G16B16A16_FLOAT
        EXPECT_EQ(f.vkFmt, 97u);
        EXPECT_EQ(f.blockBytes, 8u);
    }
    {
        const auto f = EpiVk12GetFormatInfo(2); // R32G32B32A32_FLOAT
        EXPECT_EQ(f.vkFmt, 109u);
        EXPECT_EQ(f.blockBytes, 16u);
    }
    {
        const auto d32 = EpiVk12GetFormatInfo(40); // D32_FLOAT
        EXPECT_EQ(d32.vkFmt, 126u);
        EXPECT_TRUE(d32.isDepth && !d32.isStencil);
        EXPECT_EQ(d32.aspect, (uint32_t)EPI_VK12_ASPECT_DEPTH);

        const auto d24s8 = EpiVk12GetFormatInfo(45); // D24_UNORM_S8_UINT
        EXPECT_EQ(d24s8.vkFmt, 129u);
        EXPECT_TRUE(d24s8.isDepth && d24s8.isStencil);
        EXPECT_EQ(d24s8.aspect, (uint32_t)(EPI_VK12_ASPECT_DEPTH | EPI_VK12_ASPECT_STENCIL));
    }
    {
        const auto bc1 = EpiVk12GetFormatInfo(71); // BC1_UNORM
        EXPECT_EQ(bc1.vkFmt, 133u);
        EXPECT_EQ(bc1.blockW, 4u);
        EXPECT_EQ(bc1.blockH, 4u);
        EXPECT_EQ(bc1.blockBytes, 8u);

        const auto bc7s = EpiVk12GetFormatInfo(99); // BC7_UNORM_SRGB
        EXPECT_EQ(bc7s.vkFmt, 146u);
        EXPECT_EQ(bc7s.blockW, 4u);
        EXPECT_EQ(bc7s.blockBytes, 16u);
        EXPECT_TRUE(bc7s.isSrgb);
    }
    {
        const auto unk = EpiVk12GetFormatInfo(0);
        EXPECT_EQ(unk.vkFmt, 0u);
    }
}

static void TestDescriptorHandles()
{
    const uintptr_t base = 0x0000123400000000ULL;
    const uint32_t count = 128u;
    for (uint32_t i = 0; i < count; ++i) {
        const uintptr_t cpu = EpiVk12EncodeCpuHandle(base, i);
        EXPECT_EQ(cpu, base + (uintptr_t)i * EPI_VK12_DESCRIPTOR_STRIDE);
        uint32_t decoded = 0xFFFFFFFFu;
        EXPECT_TRUE(EpiVk12DecodeCpuHandle(cpu, base, count, &decoded));
        EXPECT_EQ(decoded, i);
    }
    EXPECT_TRUE(!EpiVk12DecodeCpuHandle(base - 64u, base, count, nullptr));
    EXPECT_TRUE(!EpiVk12DecodeCpuHandle(base + 16u, base, count, nullptr));
    EXPECT_TRUE(!EpiVk12DecodeCpuHandle(base + (uintptr_t)count * EPI_VK12_DESCRIPTOR_STRIDE, base, count, nullptr));

    const uint32_t heapId = 7u;
    const uint64_t gpuStart = EpiVk12EncodeGpuHandle(heapId, 0u);
    for (uint32_t i = 0; i < 32u; ++i) {
        const uint64_t gpu = gpuStart + (uint64_t)i * EPI_VK12_DESCRIPTOR_STRIDE;
        EXPECT_EQ(gpu, EpiVk12EncodeGpuHandle(heapId, i));
        uint32_t outHeap = 0, outIdx = 0;
        EXPECT_TRUE(EpiVk12DecodeGpuHandle(gpu, &outHeap, &outIdx));
        EXPECT_EQ(outHeap, heapId);
        EXPECT_EQ(outIdx, i);
    }
    EXPECT_TRUE(!EpiVk12DecodeGpuHandle(0ULL, nullptr, nullptr));
    EXPECT_TRUE(!EpiVk12DecodeGpuHandle(gpuStart + 8u, nullptr, nullptr));
}

static void TestHeapAndResourceLayout()
{
    EXPECT_EQ(EpiVk12CalcResourceTotalBytes(true, 1u, 1u, 1u, 1u, 0u, false, 0u), EPI_VK12_RESOURCE_ALIGN);
    EXPECT_EQ(EpiVk12CalcResourceTotalBytes(true, 65536u, 1u, 1u, 1u, 0u, false, 0u), 65536u);
    EXPECT_EQ(EpiVk12CalcResourceTotalBytes(true, 65537u, 1u, 1u, 1u, 0u, false, 0u), 131072u);

    const auto sub0 = EpiVk12CalcSubresourceLayout(100u, 50u, 1u, 2u, 2u, 28u, false, 0u);
    EXPECT_EQ(sub0.offset, 0u);
    EXPECT_EQ(sub0.rowStride, 512u);
    EXPECT_EQ(sub0.depthStride, 25600u);
    EXPECT_EQ(sub0.mipWidth, 100u);
    EXPECT_EQ(sub0.mipHeight, 50u);

    const auto sub1 = EpiVk12CalcSubresourceLayout(100u, 50u, 1u, 2u, 2u, 28u, false, 1u);
    EXPECT_EQ(sub1.offset, 25600u);
    EXPECT_EQ(sub1.rowStride, 256u);
    EXPECT_EQ(sub1.depthStride, 256u * 25u);

    const auto sub2 = EpiVk12CalcSubresourceLayout(100u, 50u, 1u, 2u, 2u, 28u, false, 2u);
    EXPECT_EQ(sub2.offset, 32256u);

    const auto bcSub = EpiVk12CalcSubresourceLayout(64u, 64u, 1u, 1u, 1u, 71u, false, 0u);
    EXPECT_EQ(bcSub.rowStride, 256u);
    EXPECT_EQ(bcSub.numRows, 16u);
    EXPECT_EQ(bcSub.sizeBytes, 4096u);
    EXPECT_EQ(EpiVk12CalcResourceTotalBytes(false, 64u, 64u, 1u, 1u, 71u, false, 0u), EPI_VK12_RESOURCE_ALIGN);
}

static void TestD3d12AppsOptIn()
{
    EXPECT_TRUE(!EpiVk12D3d12AppsAllows(EPI_D3D12_APPS_DEFAULT, L"C:\\Windows\\System32\\dwm.exe"));
    EXPECT_TRUE(!EpiVk12D3d12AppsAllows(L"", L"epid3d12test.exe"));
    EXPECT_TRUE(!EpiVk12D3d12AppsAllows(nullptr, L"epid3d12test.exe"));

    EXPECT_TRUE(EpiVk12D3d12AppsAllows(L"epid3d12test.exe;dx12cube.exe", L"C:\\tools\\EpiD3D12Test.EXE"));
    EXPECT_TRUE(EpiVk12D3d12AppsAllows(L"epid3d12test.exe, dx12cube.exe", L"dx12cube.exe"));
    EXPECT_TRUE(!EpiVk12D3d12AppsAllows(L"epid3d12test.exe;dx12cube.exe", L"C:\\Windows\\explorer.exe"));

    EXPECT_TRUE(EpiVk12D3d12AppsAllows(L"*;!dwm.exe", L"game.exe"));
    EXPECT_TRUE(!EpiVk12D3d12AppsAllows(L"*;!dwm.exe", L"C:\\Windows\\System32\\dwm.exe"));
    EXPECT_TRUE(!EpiVk12D3d12AppsAllows(L"none", L"epid3d12test.exe"));
}

static void TestSync2StateMapping()
{
    const auto common = EpiVk12StateToSync2(0x0u);
    EXPECT_EQ(common.imageLayout, 1u);
    EXPECT_TRUE(common.stageMask != 0u && common.accessMask != 0u);

    const auto rtv = EpiVk12StateToSync2(0x0004u);
    EXPECT_EQ(rtv.stageMask, 0x00000400ULL);
    EXPECT_EQ(rtv.accessMask, 0x00000180ULL);

    const auto copyDst = EpiVk12StateToSync2(0x0400u);
    EXPECT_EQ(copyDst.stageMask, 0x00001000ULL);
    EXPECT_EQ(copyDst.accessMask, 0x00001000ULL);
}

// ---- Helper to build RTS0 v1.0 / v1.1 binary blobs & DXBC containers for testing ----

static void PushU32(std::vector<uint8_t>& v, uint32_t val)
{
    const size_t at = v.size();
    v.resize(at + 4u);
    memcpy(v.data() + at, &val, 4u);
}

static void PushF32(std::vector<uint8_t>& v, float val)
{
    uint32_t bits = 0;
    memcpy(&bits, &val, 4u);
    PushU32(v, bits);
}

static void PatchU32(std::vector<uint8_t>& v, size_t off, uint32_t val)
{
    memcpy(v.data() + off, &val, 4u);
}

static std::vector<uint8_t> WrapInDxbcChunk(uint32_t fourcc, const std::vector<uint8_t>& payload)
{
    std::vector<uint8_t> out;
    PushU32(out, epi_rs_detail::MakeFourCC('D', 'X', 'B', 'C'));
    for (int i = 0; i < 4; ++i) PushU32(out, 0u); // 16-byte digest
    PushU32(out, 1u); // version 1.0
    const uint32_t totalSize = 36u + 8u + (uint32_t)payload.size();
    PushU32(out, totalSize);
    PushU32(out, 1u);  // part count
    PushU32(out, 36u); // part 0 offset
    PushU32(out, fourcc);
    PushU32(out, (uint32_t)payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

static void TestRootSignatureParser()
{
    // 1. RTS0 v1.0: root constants + root CBV/SRV/UAV + descriptor table (2 ranges w/ OFFSET_APPEND) + static sampler
    {
        std::vector<uint8_t> b;
        PushU32(b, 1u); // version 1.0
        PushU32(b, 5u); // numParams
        PushU32(b, 24u); // paramsOff
        PushU32(b, 1u); // numStaticSamplers
        const size_t sampOffPatch = b.size();
        PushU32(b, 0u); // samplersOff (patched below)
        PushU32(b, 0x1u); // flags = ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT

        // 5 parameter headers (offset 24..83)
        const size_t p0OffPatch = b.size() + 8u;
        PushU32(b, 1u); PushU32(b, 1u); PushU32(b, 0u); // Constants, VISIBILITY_VERTEX
        const size_t p1OffPatch = b.size() + 8u;
        PushU32(b, 2u); PushU32(b, 0u); PushU32(b, 0u); // Root CBV, ALL
        const size_t p2OffPatch = b.size() + 8u;
        PushU32(b, 3u); PushU32(b, 0u); PushU32(b, 0u); // Root SRV, ALL
        const size_t p3OffPatch = b.size() + 8u;
        PushU32(b, 4u); PushU32(b, 0u); PushU32(b, 0u); // Root UAV, ALL
        const size_t p4OffPatch = b.size() + 8u;
        PushU32(b, 0u); PushU32(b, 5u); PushU32(b, 0u); // Table, VISIBILITY_PIXEL

        // Param 0 payload: constants b0, space 0, 4 dwords
        PatchU32(b, p0OffPatch, (uint32_t)b.size());
        PushU32(b, 0u); PushU32(b, 0u); PushU32(b, 4u);

        // Param 1 payload: root CBV b1, space 0 (v1.0 = 2 dwords)
        PatchU32(b, p1OffPatch, (uint32_t)b.size());
        PushU32(b, 1u); PushU32(b, 0u);

        // Param 2 payload: root SRV t0, space 0
        PatchU32(b, p2OffPatch, (uint32_t)b.size());
        PushU32(b, 0u); PushU32(b, 0u);

        // Param 3 payload: root UAV u0, space 1
        PatchU32(b, p3OffPatch, (uint32_t)b.size());
        PushU32(b, 0u); PushU32(b, 1u);

        // Param 4 payload: descriptor table with 2 ranges (v1.0 = 5 dwords/range)
        PatchU32(b, p4OffPatch, (uint32_t)b.size());
        PushU32(b, 2u);
        PushU32(b, (uint32_t)(b.size() + 4u));
        // Range 0: SRV t1..t4 (4 descriptors, offset 0)
        PushU32(b, 0u); PushU32(b, 4u); PushU32(b, 1u); PushU32(b, 0u); PushU32(b, 0u);
        // Range 1: UAV u1..u2 (2 descriptors, OFFSET_APPEND -> resolves to 4)
        PushU32(b, 1u); PushU32(b, 2u); PushU32(b, 1u); PushU32(b, 0u); PushU32(b, EPI_VK12_RS_OFFSET_APPEND);

        // Static sampler 0: s0, space 0, VISIBILITY_PIXEL (13 dwords)
        PatchU32(b, sampOffPatch, (uint32_t)b.size());
        PushU32(b, 0x15u); // MIN_MAG_MIP_LINEAR
        PushU32(b, 3u); PushU32(b, 3u); PushU32(b, 3u); // CLAMP
        PushF32(b, 0.25f);
        PushU32(b, 8u);
        PushU32(b, 1u); // NEVER
        PushU32(b, 1u); // OPAQUE_BLACK
        PushF32(b, 0.0f);
        PushF32(b, 16.0f);
        PushU32(b, 0u); // s0
        PushU32(b, 0u); // space 0
        PushU32(b, 5u); // PIXEL

        EpiVk12RsDesc rs;
        std::string err;
        EXPECT_TRUE(EpiVk12ParseRootSigBlob(b.data(), b.size(), rs, &err));
        EXPECT_EQ(rs.version, 1u);
        EXPECT_EQ(rs.flags, 0x1u);
        EXPECT_EQ(rs.params.size(), 5u);
        EXPECT_EQ(rs.params[0].type, EpiVk12RsParamType::Constants);
        EXPECT_EQ(rs.params[0].num32BitValues, 4u);
        EXPECT_EQ(rs.params[1].type, EpiVk12RsParamType::Cbv);
        EXPECT_EQ(rs.params[1].shaderRegister, 1u);
        EXPECT_EQ(rs.params[3].type, EpiVk12RsParamType::Uav);
        EXPECT_EQ(rs.params[3].registerSpace, 1u);
        EXPECT_EQ(rs.params[4].ranges.size(), 2u);
        EXPECT_EQ(rs.params[4].ranges[0].resolvedOffsetInTable, 0u);
        EXPECT_EQ(rs.params[4].ranges[1].resolvedOffsetInTable, 4u);
        EXPECT_EQ(rs.staticSamplers.size(), 1u);
        EXPECT_EQ(rs.staticSamplers[0].maxAnisotropy, 8u);
        EXPECT_EQ(rs.staticSamplers[0].visibility, EpiVk12RsVisibility::Pixel);

        // Verify deterministic Vulkan binding plan
        EpiVk12RsPlan plan;
        EpiVk12BuildRootSigPlan(rs, plan);
        EXPECT_EQ(plan.totalPushWords, 4u);

        bool isPush = false;
        uint32_t pushOff = 99, set = 99, bind = 99;
        EXPECT_TRUE(plan.FindCbv(EpiVk12ShaderStage::Vertex, 0, 0, 1, isPush, pushOff, set, bind));
        EXPECT_TRUE(isPush);
        EXPECT_EQ(pushOff, 0u);
        // Pixel stage must NOT see VISIBILITY_VERTEX constants
        EXPECT_TRUE(!plan.FindCbv(EpiVk12ShaderStage::Pixel, 0, 0, 1, isPush, pushOff, set, bind));

        // Root CBV b1 visible in all stages
        EXPECT_TRUE(plan.FindCbv(EpiVk12ShaderStage::Pixel, 0, 1, 1, isPush, pushOff, set, bind));
        EXPECT_TRUE(!isPush);
        EXPECT_EQ(set, 0u);
        EXPECT_EQ(bind, 0u);

        // Table SRV t3 in pixel stage (delta = 2 -> subSlot 0 image vs subSlot 1 ssbo)
        uint32_t imgBind = 99, ssboBind = 99;
        EXPECT_TRUE(plan.FindSrvOrUav(false, EpiVk12ShaderStage::Pixel, 0, 3, 1, 0, set, imgBind));
        EXPECT_TRUE(plan.FindSrvOrUav(false, EpiVk12ShaderStage::Pixel, 0, 3, 1, 1, set, ssboBind));
        EXPECT_EQ(ssboBind, imgBind + 1u);

        // Static sampler s0 in pixel stage
        EXPECT_TRUE(plan.FindSampler(EpiVk12ShaderStage::Pixel, 0, 0, 1, set, bind));
        EXPECT_EQ(set, 0u);
        EXPECT_EQ(bind, plan.staticSamplers[0].binding);
    }

    // 2. RTS0 v1.1 wrapped in DXBC container with unbounded descriptor range + root descriptor flags
    {
        std::vector<uint8_t> rts;
        PushU32(rts, 2u); // version 1.1
        PushU32(rts, 2u); // numParams
        PushU32(rts, 24u);
        PushU32(rts, 0u); // numStaticSamplers
        PushU32(rts, 0u);
        PushU32(rts, 0u);

        const size_t p0Off = rts.size() + 8u;
        PushU32(rts, 4u); PushU32(rts, 0u); PushU32(rts, 0u); // Root UAV
        const size_t p1Off = rts.size() + 8u;
        PushU32(rts, 0u); PushU32(rts, 0u); PushU32(rts, 0u); // Descriptor Table

        // Param 0: v1.1 root descriptor (3 dwords: reg, space, flags=DATA_VOLATILE(2))
        PatchU32(rts, p0Off, (uint32_t)rts.size());
        PushU32(rts, 2u); PushU32(rts, 0u); PushU32(rts, 2u);

        // Param 1: table with 1 unbounded SRV range (v1.1 = 6 dwords/range)
        PatchU32(rts, p1Off, (uint32_t)rts.size());
        PushU32(rts, 1u);
        PushU32(rts, (uint32_t)(rts.size() + 4u));
        PushU32(rts, 0u); // SRV
        PushU32(rts, EPI_VK12_RS_UNBOUNDED_COUNT);
        PushU32(rts, 0u); // t0
        PushU32(rts, 0u); // space 0
        PushU32(rts, 0x1u); // DESCRIPTORS_VOLATILE
        PushU32(rts, 0u); // offset 0

        const auto dxbc = WrapInDxbcChunk(epi_rs_detail::MakeFourCC('R', 'T', 'S', '0'), rts);
        EpiVk12RsDesc rs;
        std::string err;
        EXPECT_TRUE(EpiVk12ParseRootSigBlob(dxbc.data(), dxbc.size(), rs, &err));
        EXPECT_EQ(rs.version, 2u);
        EXPECT_EQ(rs.params.size(), 2u);
        EXPECT_EQ(rs.params[0].descriptorFlags, 2u);
        EXPECT_EQ(rs.params[1].ranges[0].numDescriptors, EPI_VK12_RS_UNBOUNDED_COUNT);
        EXPECT_EQ(rs.params[1].ranges[0].flags, 1u);
    }

    // 3. Malformed / truncated inputs must fail cleanly without crashing
    {
        EpiVk12RsDesc rs;
        std::string err;
        EXPECT_TRUE(!EpiVk12ParseRootSigBlob(nullptr, 0, rs, &err));
        uint8_t tiny[16] = {};
        EXPECT_TRUE(!EpiVk12ParseRootSigBlob(tiny, sizeof(tiny), rs, &err));

        // Unsupported version 99
        std::vector<uint8_t> badVer;
        PushU32(badVer, 99u); PushU32(badVer, 0u); PushU32(badVer, 24u);
        PushU32(badVer, 0u); PushU32(badVer, 24u); PushU32(badVer, 0u);
        EXPECT_TRUE(!EpiVk12ParseRootSigBlob(badVer.data(), badVer.size(), rs, &err));

        // DXBC container missing RTS0 chunk
        const auto noRts0 = WrapInDxbcChunk(epi_rs_detail::MakeFourCC('S', 'H', 'D', 'R'), badVer);
        EXPECT_TRUE(!EpiVk12ParseRootSigBlob(noRts0.data(), noRts0.size(), rs, &err));

        // Out-of-bounds parameter offset
        std::vector<uint8_t> oob;
        PushU32(oob, 1u); PushU32(oob, 1u); PushU32(oob, 9999u);
        PushU32(oob, 0u); PushU32(oob, 0u); PushU32(oob, 0u);
        EXPECT_TRUE(!EpiVk12ParseRootSigBlob(oob.data(), oob.size(), rs, &err));

        // Excessive count (overflow guard)
        std::vector<uint8_t> hugeCnt;
        PushU32(hugeCnt, 1u); PushU32(hugeCnt, 0x40000000u); PushU32(hugeCnt, 24u);
        PushU32(hugeCnt, 0u); PushU32(hugeCnt, 0u); PushU32(hugeCnt, 0u);
        EXPECT_TRUE(!EpiVk12ParseRootSigBlob(hugeCnt.data(), hugeCnt.size(), rs, &err));

        // OFFSET_APPEND after unbounded range must be rejected
        EpiVk12RsDesc badAppend;
        EpiVk12RsParam tp;
        tp.type = EpiVk12RsParamType::Table;
        tp.ranges.push_back({ EpiVk12RsRangeType::Srv, EPI_VK12_RS_UNBOUNDED_COUNT, 0, 0, 0, 0, 0 });
        tp.ranges.push_back({ EpiVk12RsRangeType::Srv, 1, 1, 1, 0, EPI_VK12_RS_OFFSET_APPEND, 0 });
        badAppend.params.push_back(tp);
        EXPECT_TRUE(!EpiVk12ResolveTableOffsets(badAppend, &err));
    }
}

// Helper to extract the raw DXIL part payload (DxilProgramHeader) from a DXBC container,
// mirroring the exact pShaderCode pointer passed by Windows d3d12core.dll to DDI 0022 Create*Shader.
static bool ExtractRawDxilProgramPart(const uint8_t* dxbc, size_t dxbcSize, const uint8_t*& outPtr, size_t& outSize)
{
    if (!dxbc || dxbcSize < 32u) return false;
    uint32_t partCount = 0;
    memcpy(&partCount, dxbc + 28u, 4u);
    const uint32_t tagDxil = epi_rs_detail::MakeFourCC('D', 'X', 'I', 'L');
    for (uint32_t i = 0; i < partCount; ++i) {
        uint32_t off = 0, fourcc = 0, sz = 0;
        memcpy(&off, dxbc + 32u + (size_t)i * 4u, 4u);
        memcpy(&fourcc, dxbc + off, 4u);
        memcpy(&sz, dxbc + off + 4u, 4u);
        if (fourcc == tagDxil) {
            outPtr = dxbc + off + 8u;
            outSize = sz;
            return true;
        }
    }
    return false;
}

static void TestDxilToSpirvRealShaders()
{
    EpiVk12DxilOptions opts = {};
    opts.scalarBlockLayout = true;
    opts.demoteToHelper = true;
    opts.ssboAlignment = 1u;

    // 1. vs_6_0 (g_TriVs) with empty root signature
    {
        EpiVk12RsDesc rsDesc;
        EpiVk12RsPlan plan;
        EpiVk12BuildRootSigPlan(rsDesc, plan);

        EpiVk12CompiledSpv spv;
        EXPECT_TRUE(EpiVk12CompileShaderToSpirv(g_TriVs, sizeof(g_TriVs), &plan, opts, spv));
        EXPECT_TRUE(spv.words.size() > 20u);
        EXPECT_EQ(spv.words[0], 0x07230203u);
        EXPECT_EQ(spv.stage, EpiVk12ShaderStage::Vertex);
        const auto insp = EpiVk12InspectSpirv(spv.words);
        EXPECT_TRUE(insp.validMagic);
        EXPECT_EQ(insp.executionModel, 0u); // Vertex
        EXPECT_TRUE(!insp.hasPushConstant);
        EXPECT_EQ(insp.bindings.size(), 0u);
        printf("  dxil-spirv g_TriVs: %zu words entry=%s OK\n", spv.words.size(), spv.entryPoint.c_str());
    }

    // 2. ps_6_0 (g_TriPs) with empty root signature
    {
        EpiVk12RsDesc rsDesc;
        EpiVk12RsPlan plan;
        EpiVk12BuildRootSigPlan(rsDesc, plan);

        EpiVk12CompiledSpv spv;
        EXPECT_TRUE(EpiVk12CompileShaderToSpirv(g_TriPs, sizeof(g_TriPs), &plan, opts, spv));
        EXPECT_TRUE(spv.words.size() > 20u);
        EXPECT_EQ(spv.words[0], 0x07230203u);
        EXPECT_EQ(spv.stage, EpiVk12ShaderStage::Pixel);
        const auto insp = EpiVk12InspectSpirv(spv.words);
        EXPECT_TRUE(insp.validMagic);
        EXPECT_EQ(insp.executionModel, 4u); // Fragment
        printf("  dxil-spirv g_TriPs: %zu words entry=%s OK\n", spv.words.size(), spv.entryPoint.c_str());
    }

    // 3. vs_6_0 (g_TriAnimVs) with 4-dword root constants (b0, space 0) -> PushConstant block
    {
        EpiVk12RsDesc rsDesc;
        EpiVk12RsParam p;
        p.type = EpiVk12RsParamType::Constants;
        p.visibility = EpiVk12RsVisibility::Vertex;
        p.shaderRegister = 0;
        p.registerSpace = 0;
        p.num32BitValues = 4;
        rsDesc.params.push_back(p);
        EpiVk12RsPlan plan;
        EpiVk12BuildRootSigPlan(rsDesc, plan);
        EXPECT_EQ(plan.totalPushWords, 4u);

        EpiVk12CompiledSpv spv;
        EXPECT_TRUE(EpiVk12CompileShaderToSpirv(g_TriAnimVs, sizeof(g_TriAnimVs), &plan, opts, spv));
        EXPECT_EQ(spv.words[0], 0x07230203u);
        const auto insp = EpiVk12InspectSpirv(spv.words);
        EXPECT_TRUE(insp.validMagic);
        EXPECT_EQ(insp.executionModel, 0u); // Vertex
        EXPECT_TRUE(insp.hasPushConstant);
        EXPECT_EQ(insp.bindings.size(), 0u);
        printf("  dxil-spirv g_TriAnimVs (push constants): %zu words entry=%s OK\n",
               spv.words.size(), spv.entryPoint.c_str());

        // Also test stripped DxilProgramHeader (exact DDI 0022 pShaderCode payload!)
        const uint8_t* rawDxil = nullptr;
        size_t rawSize = 0;
        EXPECT_TRUE(ExtractRawDxilProgramPart(g_TriAnimVs, sizeof(g_TriAnimVs), rawDxil, rawSize));
        const size_t measured = EpiVk12MeasureDdiShaderCodeBytes(reinterpret_cast<const uint32_t*>(rawDxil));
        EXPECT_EQ(measured, rawSize);
        EpiVk12CompiledSpv spvRaw;
        EXPECT_TRUE(EpiVk12CompileShaderToSpirv(rawDxil, measured, &plan, opts, spvRaw));
        EXPECT_EQ(spvRaw.words.size(), spv.words.size());
    }

    // 4. cs_6_0 (g_CompCs) with UAV Descriptor Table (u0, count=1) -> Set 0, Binding 1 (SSBO subSlot)
    {
        EpiVk12RsDesc rsDesc;
        EpiVk12RsParam p;
        p.type = EpiVk12RsParamType::Table;
        p.visibility = EpiVk12RsVisibility::All;
        p.ranges.push_back({ EpiVk12RsRangeType::Uav, 1u, 0u, 0u, 0u, 0u, 0u });
        rsDesc.params.push_back(p);
        EpiVk12RsPlan plan;
        EpiVk12BuildRootSigPlan(rsDesc, plan);

        EpiVk12CompiledSpv spv;
        EXPECT_TRUE(EpiVk12CompileShaderToSpirv(g_CompCs, sizeof(g_CompCs), &plan, opts, spv));
        EXPECT_EQ(spv.words[0], 0x07230203u);
        EXPECT_EQ(spv.stage, EpiVk12ShaderStage::Compute);
        EXPECT_EQ(spv.workgroupSize[0], 64u);
        EXPECT_EQ(spv.workgroupSize[1], 1u);
        EXPECT_EQ(spv.workgroupSize[2], 1u);
        const auto insp = EpiVk12InspectSpirv(spv.words);
        EXPECT_TRUE(insp.validMagic);
        EXPECT_EQ(insp.executionModel, 5u); // GLCompute
        EXPECT_EQ(insp.bindings.size(), 1u);
        if (!insp.bindings.empty()) {
            EXPECT_EQ(insp.bindings[0].descSet, 0u);
            EXPECT_EQ(insp.bindings[0].binding, 1u); // UAV range scalar slot 0: +0=image, +1=ssbo, +2=texel
        }
        printf("  dxil-spirv g_CompCs (UAV table): %zu words wg=(%u,%u,%u) set=%u binding=%u OK\n",
               spv.words.size(), spv.workgroupSize[0], spv.workgroupSize[1], spv.workgroupSize[2],
               insp.bindings.empty() ? 99u : insp.bindings[0].descSet,
               insp.bindings.empty() ? 99u : insp.bindings[0].binding);

        // Also test stripped DxilProgramHeader for g_CompCs
        const uint8_t* rawDxil = nullptr;
        size_t rawSize = 0;
        EXPECT_TRUE(ExtractRawDxilProgramPart(g_CompCs, sizeof(g_CompCs), rawDxil, rawSize));
        const size_t measured = EpiVk12MeasureDdiShaderCodeBytes(reinterpret_cast<const uint32_t*>(rawDxil));
        EXPECT_EQ(measured, rawSize);
        EpiVk12CompiledSpv spvRaw;
        EXPECT_TRUE(EpiVk12CompileShaderToSpirv(rawDxil, measured, &plan, opts, spvRaw));
        EXPECT_EQ(spvRaw.words.size(), spv.words.size());
    }

    // 5. cs_6_0 (g_CompCs) with Root UAV (u0) -> Set 0, Binding 0
    {
        EpiVk12RsDesc rsDesc;
        EpiVk12RsParam p;
        p.type = EpiVk12RsParamType::Uav;
        p.visibility = EpiVk12RsVisibility::All;
        p.shaderRegister = 0;
        p.registerSpace = 0;
        rsDesc.params.push_back(p);
        EpiVk12RsPlan plan;
        EpiVk12BuildRootSigPlan(rsDesc, plan);

        EpiVk12CompiledSpv spv;
        EXPECT_TRUE(EpiVk12CompileShaderToSpirv(g_CompCs, sizeof(g_CompCs), &plan, opts, spv));
        const auto insp = EpiVk12InspectSpirv(spv.words);
        EXPECT_TRUE(insp.validMagic);
        EXPECT_EQ(insp.bindings.size(), 1u);
        if (!insp.bindings.empty()) {
            EXPECT_EQ(insp.bindings[0].descSet, 0u);
            EXPECT_EQ(insp.bindings[0].binding, 0u);
        }
        printf("  dxil-spirv g_CompCs (Root UAV): %zu words set=%u binding=%u OK\n",
               spv.words.size(),
               insp.bindings.empty() ? 99u : insp.bindings[0].descSet,
               insp.bindings.empty() ? 99u : insp.bindings[0].binding);
    }
}

static void TestM54IndirectQueryAndCache()
{
    // CommandSignature parser
    {
        EpiVk12CmdSigLayout l;
        const EpiVk12IndirectArgInput drawArg = { EPI_VK12_INDIRECT_DRAW, 0u };
        EXPECT_TRUE(EpiVk12ParseCommandSignature(16u, &drawArg, 1u, false, l));
        EXPECT_TRUE(l.valid && l.actionOp == EpiVk12IndirectOp::Draw && l.actionOffset == 0u && !l.hasStateChanges);
        EXPECT_TRUE(!EpiVk12ParseCommandSignature(12u, &drawArg, 1u, false, l));
        EXPECT_TRUE(!EpiVk12ParseCommandSignature(18u, &drawArg, 1u, false, l));

        const EpiVk12IndirectArgInput drawIdx[2] = {
            { EPI_VK12_INDIRECT_CONSTANT, 2u },
            { EPI_VK12_INDIRECT_DRAW_INDEXED, 0u },
        };
        EXPECT_TRUE(!EpiVk12ParseCommandSignature(28u, drawIdx, 2u, false, l));
        EXPECT_TRUE(EpiVk12ParseCommandSignature(28u, drawIdx, 2u, true, l));
        EXPECT_EQ(l.actionOffset, 8u);
        EXPECT_TRUE(l.hasStateChanges && l.actionOp == EpiVk12IndirectOp::DrawIndexed);

        const EpiVk12IndirectArgInput dispArg = { EPI_VK12_INDIRECT_DISPATCH, 0u };
        EXPECT_TRUE(EpiVk12ParseCommandSignature(12u, &dispArg, 1u, false, l));
        EXPECT_TRUE(l.actionOp == EpiVk12IndirectOp::Dispatch);

        const EpiVk12IndirectArgInput badOrder[2] = {
            { EPI_VK12_INDIRECT_DRAW, 0u },
            { EPI_VK12_INDIRECT_CONSTANT, 1u },
        };
        EXPECT_TRUE(!EpiVk12ParseCommandSignature(20u, badOrder, 2u, true, l));
    }

    // QueryHeap mapping & range validation
    {
        EXPECT_EQ(EpiVk12QueryHeapTypeToVk(0u), EPI_VK12_VK_QUERY_TYPE_OCCLUSION);
        EXPECT_EQ(EpiVk12QueryHeapTypeToVk(1u), EPI_VK12_VK_QUERY_TYPE_TIMESTAMP);
        EXPECT_EQ(EpiVk12QueryHeapTypeToVk(2u), EPI_VK12_VK_QUERY_TYPE_PIPELINE_STATISTICS);
        EXPECT_EQ(EpiVk12QueryHeapTypeToVk(5u), EPI_VK12_VK_QUERY_TYPE_TIMESTAMP);
        EXPECT_EQ(EpiVk12QueryHeapTypeToVk(99u), EPI_VK12_VK_QUERY_TYPE_UNSUPPORTED);
        EXPECT_EQ(EpiVk12QueryResultStride(0u), 8u);
        EXPECT_EQ(EpiVk12QueryResultStride(1u), 8u);
        EXPECT_EQ(EpiVk12QueryResultStride(2u), 8u);
        EXPECT_EQ(EpiVk12QueryResultStride(3u), 88u);
        EXPECT_EQ(EpiVk12QueryResultStride(99u), 0u);
        EXPECT_TRUE(EpiVk12ValidateQueryRange(8u, 0u, 8u));
        EXPECT_TRUE(EpiVk12ValidateQueryRange(8u, 6u, 2u));
        EXPECT_TRUE(!EpiVk12ValidateQueryRange(8u, 6u, 3u));
        EXPECT_TRUE(!EpiVk12ValidateQueryRange(8u, 0xFFFFFFFFu, 2u));
        EXPECT_TRUE(!EpiVk12ValidateQueryRange(8u, 0u, 0u));
    }

    // Persistent PipelineCache12 format, sanitization & atomic roundtrip
    {
        WCHAR name[64] = {};
        EpiVk12CacheFileName(L"C:\\Tools\\EpiD3D12Demo.exe", name);
        EXPECT_TRUE(wcscmp(name, L"epid3d12demo.bin") == 0);
        EpiVk12CacheFileName(L"C:\\x\\CON.exe", name);
        EXPECT_TRUE(wcscmp(name, L"con.bin") != 0 && wcsstr(name, L"-con.bin") != nullptr);

        EpiVk12CacheId id = {};
        id.vendorID = 0x5143u;
        id.deviceID = 0x06030500u;
        id.driverVersion = 0x00180000u;
        for (uint32_t i = 0; i < EPI_VK12_CACHE_UUID_SIZE; ++i) id.uuid[i] = (uint8_t)(i + 1u);
        id.icdStamp = 0x67001234u;
        id.icdBytes = 0x00816000u;

        const uint8_t payload[16] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };
        const EpiVk12CacheHeader h = EpiVk12CacheMakeHeader(id, payload, sizeof(payload));
        EXPECT_TRUE(EpiVk12CacheCheckHeader(h, sizeof(h) + sizeof(payload), id) == nullptr);
        EpiVk12CacheId other = id;
        other.icdStamp ^= 1u;
        EXPECT_TRUE(EpiVk12CacheCheckHeader(h, sizeof(h) + sizeof(payload), other) != nullptr);
        EpiVk12CacheHeader bad = h;
        bad.headerCrc ^= 1u;
        EXPECT_TRUE(EpiVk12CacheCheckHeader(bad, sizeof(h) + sizeof(payload), id) != nullptr);

        WCHAR tempDir[MAX_PATH] = {};
        if (GetTempPathW(MAX_PATH, tempDir) > 0) {
            EpiVk12CachePath p = {};
            WCHAR fn[64];
            swprintf_s(fn, L"epi12cache_test_%lu.bin", GetCurrentProcessId());
            EXPECT_TRUE(EpiVk12CacheJoin(p, tempDir, fn));
            EXPECT_EQ(EpiVk12CacheWrite(p, h, payload, false), (DWORD)ERROR_SUCCESS);
            EpiVk12CacheBlob got;
            EXPECT_TRUE(EpiVk12CacheRead(p, id, got) == nullptr);
            EXPECT_EQ(got.bytes, sizeof(h) + sizeof(payload));
            EXPECT_TRUE(memcmp(got.data + sizeof(h), payload, sizeof(payload)) == 0);
            DeleteFileW(p);
        }
    }
    printf("  M5.4 command-signature / query-heap / pipeline-cache12 tests OK\n");
}

static EpiVk12VkProbeCaps MakeAdreno642LVkCaps()
{
    EpiVk12VkProbeCaps vk = {};
    vk.gpuUsable = true;
    vk.hasLogicOp = true;
    vk.hasVertexPipelineStoresAndAtomics = true;
    vk.hasStorageImageReadWithoutFormat = true;
    vk.hasStorageImageWriteWithoutFormat = true;
    vk.hasDescriptorIndexing = true;
    vk.hasDescriptorPartiallyBound = true;
    vk.hasNullDescriptor = true;
    vk.hasRobustBufferAccess = true;
    vk.hasSamplerFilterMinmax = true;
    vk.hasShaderResourceResidency = true;
    vk.hasShaderResourceMinLod = true;
    vk.hasSparseBinding = true;
    vk.hasSparseResidencyBuffer = true;
    vk.hasSparseResidencyImage2DFeature = false; // Turnip a6xx gates raw flag on ubwc_all_formats_compatible
    vk.hasSparseResidencyImage2DProbed = true;   // Live 256x256 sparse 2D image probe passes on A642L + PRR
    vk.hasSparseResidencyAliased = true;
    vk.hasSparseQueue = true;
    vk.hasInt64 = true;
    vk.maxPerStageUniformBuffers = 262144u;
    vk.maxPerStageSampledImages  = 262144u;
    vk.maxPerStageStorageBuffers = 262144u;
    vk.maxPerStageStorageImages  = 262144u;
    vk.maxPerStageSamplers       = 262144u;
    return vk;
}

static void TestFl12CapsAndFallback()
{
    // 1. Adreno 642L (KMD PRR=1 + live-probed 2D sparse image) -> genuine FL 12_0 + Tier 2 Binding + Tier 2 Tiled
    {
        const auto vk = MakeAdreno642LVkCaps();
        const auto c = EpiVk12ComputeD3d12Caps(vk);
        EXPECT_EQ(c.pipelineLevel, EPI_VK12_3DPIPELINELEVEL_12_0);
        EXPECT_EQ(c.resourceBindingTier, EPI_VK12_RESOURCE_BINDING_TIER_2);
        EXPECT_EQ(c.tiledResourcesTier, EPI_VK12_TILED_RESOURCES_TIER_2);
        EXPECT_TRUE(c.outputMergerLogicOp);
        EXPECT_TRUE(c.typedUavLoadAdditionalFormats);
        EXPECT_TRUE(c.int64Ops);
    }

    // 2. Native Vulkan sparseResidencyImage2D feature flag (e.g. a7xx or desktop) -> FL 12_0
    {
        auto vk = MakeAdreno642LVkCaps();
        vk.hasSparseResidencyImage2DFeature = true;
        vk.hasSparseResidencyImage2DProbed = false;
        const auto c = EpiVk12ComputeD3d12Caps(vk);
        EXPECT_EQ(c.pipelineLevel, EPI_VK12_3DPIPELINELEVEL_12_0);
        EXPECT_EQ(c.tiledResourcesTier, EPI_VK12_TILED_RESOURCES_TIER_2);
    }

    // 3. Graceful fallback when ANY Vulkan sparse prerequisite is missing -> TiledTier=NOT_SUPPORTED + FL 11_0
    auto checkSparseFallback = [](auto mutator) {
        auto vk = MakeAdreno642LVkCaps();
        mutator(vk);
        const auto c = EpiVk12ComputeD3d12Caps(vk);
        EXPECT_EQ(c.tiledResourcesTier, EPI_VK12_TILED_RESOURCES_TIER_NOT_SUPPORTED);
        EXPECT_EQ(c.pipelineLevel, EPI_VK12_3DPIPELINELEVEL_11_0);
    };
    checkSparseFallback([](EpiVk12VkProbeCaps& v) { v.hasSparseBinding = false; });
    checkSparseFallback([](EpiVk12VkProbeCaps& v) { v.hasSparseResidencyBuffer = false; });
    checkSparseFallback([](EpiVk12VkProbeCaps& v) { v.hasSparseResidencyImage2DFeature = false; v.hasSparseResidencyImage2DProbed = false; });
    checkSparseFallback([](EpiVk12VkProbeCaps& v) { v.hasSparseResidencyAliased = false; });
    checkSparseFallback([](EpiVk12VkProbeCaps& v) { v.hasSparseQueue = false; });
    checkSparseFallback([](EpiVk12VkProbeCaps& v) { v.hasSamplerFilterMinmax = false; });
    checkSparseFallback([](EpiVk12VkProbeCaps& v) { v.hasShaderResourceResidency = false; });
    checkSparseFallback([](EpiVk12VkProbeCaps& v) { v.hasShaderResourceMinLod = false; });

    // 4. Missing TypedUAVLoadAdditionalFormats -> FL 11_0
    {
        auto vk = MakeAdreno642LVkCaps();
        vk.hasStorageImageReadWithoutFormat = false;
        const auto c = EpiVk12ComputeD3d12Caps(vk);
        EXPECT_TRUE(!c.typedUavLoadAdditionalFormats);
        EXPECT_EQ(c.pipelineLevel, EPI_VK12_3DPIPELINELEVEL_11_0);
    }

    // 5. Missing LogicOp or insufficient per-stage descriptor limits -> Tier 1 / FL 11_0
    {
        auto vk = MakeAdreno642LVkCaps();
        vk.hasLogicOp = false;
        EXPECT_EQ(EpiVk12ComputeD3d12Caps(vk).pipelineLevel, EPI_VK12_3DPIPELINELEVEL_11_0);

        vk = MakeAdreno642LVkCaps();
        vk.maxPerStageStorageBuffers = 32u; // < 64 UAVs required for Tier 2
        const auto c = EpiVk12ComputeD3d12Caps(vk);
        EXPECT_EQ(c.resourceBindingTier, EPI_VK12_RESOURCE_BINDING_TIER_1);
        EXPECT_EQ(c.pipelineLevel, EPI_VK12_3DPIPELINELEVEL_11_0);
    }

    // 6. Tiled format eligibility (power-of-2 blockBytes, no 96-bit RGB32, no 2-plane D32S8, no typeless)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(28u));  // R8G8B8A8_UNORM (4B)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(87u));  // B8G8R8A8_UNORM (4B)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(10u));  // R16G16B16A16_FLOAT (8B)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(2u));   // R32G32B32A32_FLOAT (16B)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(61u));  // R8_UNORM (1B)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(71u));  // BC1_UNORM (8B block)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(98u));  // BC7_UNORM (16B block)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(40u));  // D32_FLOAT (4B)
    EXPECT_TRUE(EpiVk12FormatSupportsTiled(45u));  // D24_UNORM_S8_UINT (4B)
    EXPECT_TRUE(!EpiVk12FormatSupportsTiled(6u));  // R32G32B32_FLOAT (12B - not power of 2)
    EXPECT_TRUE(!EpiVk12FormatSupportsTiled(20u)); // D32_FLOAT_S8X24_UINT (2-plane)
    EXPECT_TRUE(!EpiVk12FormatSupportsTiled(27u)); // R8G8B8A8_TYPELESS
    EXPECT_TRUE(!EpiVk12FormatSupportsTiled(0u));  // UNKNOWN
    printf("  FL 12_0 caps negotiation & fallback tests OK\n");
}

static void TestTier2ResourceBindingLimits()
{
    // Build a Tier 2 root signature exercising:
    // - 14 CBVs (b0..b13)
    // - 128 SRVs (t0..t127)
    // - 64 UAVs (u0..u63)
    // - 16 Samplers (s0..s15)
    // - Unbounded SRV array (t0..unbounded in space 1)
    EpiVk12RsDesc rs;
    rs.version = 2u;

    EpiVk12RsParam pCbvSrvUav;
    pCbvSrvUav.type = EpiVk12RsParamType::Table;
    pCbvSrvUav.visibility = EpiVk12RsVisibility::All;
    pCbvSrvUav.ranges.push_back({ EpiVk12RsRangeType::Cbv, 14u, 0u, 0u, 0u, 0u, 0u });
    pCbvSrvUav.ranges.push_back({ EpiVk12RsRangeType::Srv, 128u, 0u, 0u, 0u, EPI_VK12_RS_OFFSET_APPEND, 0u });
    pCbvSrvUav.ranges.push_back({ EpiVk12RsRangeType::Uav, 64u, 0u, 0u, 0u, EPI_VK12_RS_OFFSET_APPEND, 0u });
    pCbvSrvUav.ranges.push_back({ EpiVk12RsRangeType::Srv, EPI_VK12_RS_UNBOUNDED_COUNT, 0u, 1u, 0u, EPI_VK12_RS_OFFSET_APPEND, 0u });
    rs.params.push_back(pCbvSrvUav);

    EpiVk12RsParam pSamp;
    pSamp.type = EpiVk12RsParamType::Table;
    pSamp.visibility = EpiVk12RsVisibility::Pixel;
    pSamp.ranges.push_back({ EpiVk12RsRangeType::Sampler, 16u, 0u, 0u, 0u, 0u, 0u });
    rs.params.push_back(pSamp);

    EXPECT_TRUE(EpiVk12ResolveTableOffsets(rs));
    EXPECT_EQ(rs.params[0].ranges[0].resolvedOffsetInTable, 0u);
    EXPECT_EQ(rs.params[0].ranges[1].resolvedOffsetInTable, 14u);
    EXPECT_EQ(rs.params[0].ranges[2].resolvedOffsetInTable, 142u);
    EXPECT_EQ(rs.params[0].ranges[3].resolvedOffsetInTable, 206u);

    EpiVk12RsPlan plan;
    EpiVk12BuildRootSigPlan(rs, plan);

    // Every Tier 2 scalar register must resolve cleanly (b13, t127, u63, s15)
    bool isPush = false;
    uint32_t pushOff = 0, set = 99, bind = 99;
    EXPECT_TRUE(plan.FindCbv(EpiVk12ShaderStage::Pixel, 0, 13, 1, isPush, pushOff, set, bind));
    EXPECT_TRUE(!isPush && set == 0u);
    EXPECT_TRUE(plan.FindSrvOrUav(false, EpiVk12ShaderStage::Pixel, 0, 127, 1, 0, set, bind));
    EXPECT_EQ(set, 0u);
    EXPECT_TRUE(plan.FindSrvOrUav(true, EpiVk12ShaderStage::Compute, 0, 63, 1, 1, set, bind));
    EXPECT_EQ(set, 0u);
    EXPECT_TRUE(plan.FindSampler(EpiVk12ShaderStage::Pixel, 0, 15, 1, set, bind));
    EXPECT_EQ(set, 0u);
    // Unbounded SRV array in space 1
    EXPECT_TRUE(plan.FindSrvOrUav(false, EpiVk12ShaderStage::Pixel, 1, 0, 256, 0, set, bind));
    EXPECT_EQ(set, 0u);

    // Descriptor type counts for dynamic pool sizing must exceed Tier 2 minimums
    uint32_t counts[8] = {};
    plan.CalcDescriptorTypeCounts(counts);
    EXPECT_TRUE(counts[EPI_VK12_VK_DESC_UNIFORM_BUFFER] >= 28u);
    EXPECT_TRUE(counts[EPI_VK12_VK_DESC_SAMPLED_IMAGE] >= 384u);
    EXPECT_TRUE(counts[EPI_VK12_VK_DESC_STORAGE_IMAGE] >= 128u);
    EXPECT_TRUE(counts[EPI_VK12_VK_DESC_SAMPLER] >= 32u);

    // Full Tier 2 1,000,000-descriptor heap GPU handle encoding/decoding without overflow
    const uint32_t bigHeapId = 42u;
    const uint32_t testIndices[] = { 0u, 1u, 65535u, 500000u, 999999u };
    for (uint32_t idx : testIndices) {
        const uint64_t gh = EpiVk12EncodeGpuHandle(bigHeapId, idx);
        uint32_t outH = 0, outI = 0;
        EXPECT_TRUE(EpiVk12DecodeGpuHandle(gh, &outH, &outI));
        EXPECT_EQ(outH, bigHeapId);
        EXPECT_EQ(outI, idx);
    }
    printf("  Tier 2 resource binding limits & 1M-heap handle tests OK\n");
}

static void TestTiledResourcesAndSparseTranslation()
{
    const uint64_t kHeapMem = 0xCAFE0000ULL;
    const uint64_t kHeapBytes = 8ULL * EPI_VK12_TILE_BYTES; // 512 KiB = 8 tiles

    // 1. Reserved 4-tile (256 KiB) buffer: map, NULL unmap, SKIP, REUSE_SINGLE_TILE, CopyTileMappings
    {
        const auto bufLayout = EpiVk12BuildTiledBufferLayout(256u * 1024u);
        EXPECT_TRUE(bufLayout.isBuffer);
        EXPECT_EQ(bufLayout.totalTiles, 4u);
        EXPECT_EQ(bufLayout.totalBytes, 256u * 1024u);

        std::vector<EpiVk12TileBinding> mapA(bufLayout.totalTiles);
        std::vector<EpiVk12SparseBindOp> ops;

        // Map all 4 tiles linearly to heap tiles 2..5 -> coalesces into 1 contiguous bind!
        const EpiVk12TileCoord c0 = { 0, 0, 0, 0 };
        const EpiVk12TileRegion rAll = { 4, false, 4, 1, 1 };
        const uint32_t flNone = EPI_VK12_TILE_RANGE_NONE;
        const uint32_t hOff2 = 2u;
        const uint32_t cnt4 = 4u;
        EXPECT_TRUE(EpiVk12TranslateUpdateTileMappings(
            bufLayout, mapA, 1, &c0, &rAll, kHeapMem, kHeapBytes, 1, &flNone, &hOff2, &cnt4, ops));
        EXPECT_EQ(ops.size(), 1u);
        EXPECT_TRUE(!ops[0].isImageTile);
        EXPECT_EQ(ops[0].resourceOffset, 0u);
        EXPECT_EQ(ops[0].sizeBytes, 4ULL * EPI_VK12_TILE_BYTES);
        EXPECT_EQ(ops[0].memHandle, kHeapMem);
        EXPECT_EQ(ops[0].memOffset, 2ULL * EPI_VK12_TILE_BYTES);

        // Update with 3 ranges: SKIP tile 0, NULL tiles 1..2 (PRR zero), REUSE_SINGLE_TILE heap[7] on tile 3
        const uint32_t flags3[3] = {
            EPI_VK12_TILE_RANGE_SKIP,
            EPI_VK12_TILE_RANGE_NULL,
            EPI_VK12_TILE_RANGE_REUSE_SINGLE_TILE
        };
        const uint32_t offs3[3] = { 0u, 0u, 7u };
        const uint32_t cnts3[3] = { 1u, 2u, 1u };
        EXPECT_TRUE(EpiVk12TranslateUpdateTileMappings(
            bufLayout, mapA, 1, &c0, &rAll, kHeapMem, kHeapBytes, 3, flags3, offs3, cnts3, ops));
        EXPECT_EQ(ops.size(), 2u);
        // Op 0: tiles 1..2 coalesced NULL unbind
        EXPECT_EQ(ops[0].resourceOffset, 1ULL * EPI_VK12_TILE_BYTES);
        EXPECT_EQ(ops[0].sizeBytes, 2ULL * EPI_VK12_TILE_BYTES);
        EXPECT_EQ(ops[0].memHandle, 0u);
        // Op 1: tile 3 mapped to heap tile 7
        EXPECT_EQ(ops[1].resourceOffset, 3ULL * EPI_VK12_TILE_BYTES);
        EXPECT_EQ(ops[1].sizeBytes, EPI_VK12_TILE_BYTES);
        EXPECT_EQ(ops[1].memHandle, kHeapMem);
        EXPECT_EQ(ops[1].memOffset, 7ULL * EPI_VK12_TILE_BYTES);
        // Shadow table reflects SKIP (tile 0 kept heap[2]), NULL (1,2), REUSE (3 -> heap[7])
        EXPECT_EQ(mapA[0].memHandle, kHeapMem);
        EXPECT_EQ(mapA[0].memOffset, 2ULL * EPI_VK12_TILE_BYTES);
        EXPECT_EQ(mapA[1].memHandle, 0u);
        EXPECT_EQ(mapA[2].memHandle, 0u);
        EXPECT_EQ(mapA[3].memHandle, kHeapMem);
        EXPECT_EQ(mapA[3].memOffset, 7ULL * EPI_VK12_TILE_BYTES);

        // CopyTileMappings from mapA -> mapB preserves exact mixed mapped/NULL/aliased tiles
        std::vector<EpiVk12TileBinding> mapB(bufLayout.totalTiles);
        EXPECT_TRUE(EpiVk12TranslateCopyTileMappings(
            bufLayout, mapB, c0, bufLayout, mapA, c0, rAll, ops));
        EXPECT_EQ(ops.size(), 3u); // tile 0 (heap[2]), tiles 1..2 (NULL), tile 3 (heap[7])
        EXPECT_EQ(mapB[0].memOffset, 2ULL * EPI_VK12_TILE_BYTES);
        EXPECT_EQ(mapB[1].memHandle, 0u);
        EXPECT_EQ(mapB[2].memHandle, 0u);
        EXPECT_EQ(mapB[3].memOffset, 7ULL * EPI_VK12_TILE_BYTES);

        // Out-of-bounds heap tile offset must fail cleanly without crashing
        const uint32_t badOff = 99u;
        EXPECT_TRUE(!EpiVk12TranslateUpdateTileMappings(
            bufLayout, mapA, 1, &c0, &rAll, kHeapMem, kHeapBytes, 1, &flNone, &badOff, &cnt4, ops));
    }

    // 2. Reserved 512x512 R8G8B8A8_UNORM 2D texture (tile=128x128 -> mip0=4x4, mip1=2x2, mip2=1x1, mip3..9 packed)
    {
        const auto shape = EpiVk12Standard2DTileShape(28u, 1u);
        EXPECT_EQ(shape.widthInTexels, 128u);
        EXPECT_EQ(shape.heightInTexels, 128u);

        const auto texLayout = EpiVk12BuildTiledTexture2DLayout(
            512u, 512u, 10u, 1u, 28u, 1u, nullptr, 3u, 21ULL * EPI_VK12_TILE_BYTES, EPI_VK12_TILE_BYTES, 0u, false);
        EXPECT_EQ(texLayout.numStandardMips, 3u);
        EXPECT_EQ(texLayout.numPackedMips, 7u);
        EXPECT_EQ(texLayout.numTilesForPackedMips, 1u);
        EXPECT_EQ(texLayout.tilesPerSliceStandard, 21u); // 16 + 4 + 1
        EXPECT_EQ(texLayout.totalTiles, 22u);

        std::vector<EpiVk12TileBinding> texMap(texLayout.totalTiles);
        std::vector<EpiVk12SparseBindOp> ops;

        // Box update: 2x2 tiles starting at (1,1) in mip 0 -> 4 image tile binds at (128,128)..(256,256)
        const EpiVk12TileCoord boxCoord = { 1, 1, 0, 0 };
        const EpiVk12TileRegion boxReg = { 4, true, 2, 2, 1 };
        const uint32_t flNone = EPI_VK12_TILE_RANGE_NONE;
        const uint32_t hOff0 = 0u;
        const uint32_t cnt4 = 4u;
        EXPECT_TRUE(EpiVk12TranslateUpdateTileMappings(
            texLayout, texMap, 1, &boxCoord, &boxReg, kHeapMem, kHeapBytes, 1, &flNone, &hOff0, &cnt4, ops));
        EXPECT_EQ(ops.size(), 4u);
        EXPECT_TRUE(ops[0].isImageTile && ops[0].mipLevel == 0u && ops[0].texelX == 128u && ops[0].texelY == 128u && ops[0].texelW == 128u && ops[0].texelH == 128u);
        EXPECT_TRUE(ops[3].isImageTile && ops[3].mipLevel == 0u && ops[3].texelX == 256u && ops[3].texelY == 256u && ops[3].memOffset == 3ULL * EPI_VK12_TILE_BYTES);

        // Linear update spanning mip 2 (1 tile) + packed mip tail (1 opaque tile)
        const EpiVk12TileCoord mip2Coord = { 0, 0, 0, 2 };
        const EpiVk12TileRegion linReg = { 2, false, 2, 1, 1 };
        const uint32_t hOff4 = 4u;
        const uint32_t cnt2 = 2u;
        EXPECT_TRUE(EpiVk12TranslateUpdateTileMappings(
            texLayout, texMap, 1, &mip2Coord, &linReg, kHeapMem, kHeapBytes, 1, &flNone, &hOff4, &cnt2, ops));
        EXPECT_EQ(ops.size(), 2u);
        EXPECT_TRUE(ops[0].isImageTile && ops[0].mipLevel == 2u && ops[0].texelW == 128u && ops[0].texelH == 128u);
        EXPECT_TRUE(!ops[1].isImageTile && ops[1].resourceOffset == 21ULL * EPI_VK12_TILE_BYTES && ops[1].memOffset == 5ULL * EPI_VK12_TILE_BYTES);

        // Non-power-of-two 129x129 R8G8B8A8_UNORM tiled texture must allocate 2x2 = 4 tiles (256 KiB)
        const auto npot = EpiVk12BuildTiledTexture2DLayout(129u, 129u, 1u, 1u, 28u, 1u);
        EXPECT_EQ(npot.totalTiles, 4u);
        EXPECT_EQ(npot.totalBytes, 4ULL * EPI_VK12_TILE_BYTES);

        // Unmap mip 0 box to NULL (PRR zero)
        const uint32_t flNull = EPI_VK12_TILE_RANGE_NULL;
        EXPECT_TRUE(EpiVk12TranslateUpdateTileMappings(
            texLayout, texMap, 1, &boxCoord, &boxReg, 0u, 0u, 1, &flNull, nullptr, &cnt4, ops));
        EXPECT_EQ(ops.size(), 4u);
        for (const auto& op : ops) {
            EXPECT_TRUE(op.isImageTile && op.memHandle == 0u && op.memOffset == 0u);
        }
    }
    printf("  Reserved resources + UpdateTileMappings / CopyTileMappings -> vkQueueBindSparse tests OK\n");
}

int main()
{
    TestFormatMapping();
    TestDescriptorHandles();
    TestHeapAndResourceLayout();
    TestD3d12AppsOptIn();
    TestSync2StateMapping();
    TestRootSignatureParser();
    TestDxilToSpirvRealShaders();
    TestM54IndirectQueryAndCache();
    TestFl12CapsAndFallback();
    TestTier2ResourceBindingLimits();
    TestTiledResourcesAndSparseTranslation();

    if (g_Fail != 0) {
        fprintf(stderr, "umd12_host_test: %d FAILED\n", g_Fail);
        return 1;
    }
    printf("umd12_host_test: ALL PASS\n");
    return 0;
}
