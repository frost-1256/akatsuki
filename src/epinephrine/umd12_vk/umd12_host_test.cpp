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

    if (g_Fail != 0) {
        fprintf(stderr, "umd12_host_test: %d FAILED\n", g_Fail);
        return 1;
    }
    printf("umd12_host_test: ALL PASS\n");
    return 0;
}
