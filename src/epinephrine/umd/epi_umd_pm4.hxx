// SPDX-License-Identifier: MIT
#pragma once
// Pure-C++ Adreno A6xx 2D-blit PM4 IB1 builder for Epinephrine WDDM 2.0 UMD (W-5b).
// Shared between src/epinephrine/umd/epiumd_dev20.inc and tools/smmu_test/umd_pm4_test.cxx.
// Uses the exact register/packet facts verified on real Adreno 642L silicon in W-3c / W-5a:
//   - R32_UINT linear 1D scanline chunks (max 0x4000 dwords = 64 KiB per CP_BLIT)
//   - All registers outside CP_PROTECT_REG (safe under hardware CP_SET_PROTECTED_MODE(1))
//   - No kernel-privileged packets (KMD RB0 handles TTBR0 switch, protected mode, CCU/UCHE flush)

#include <stdint.h>

struct EPI_UMD_PM4_BUF
{
    volatile uint32_t* Words;
    uint32_t           Capacity; // in DWORDs (e.g. 16384 for 64 KiB)
    uint32_t           Count;    // DWORDs currently written
};

static inline uint32_t EpiUmdPm4Odd(uint32_t v)
{
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (~v) & 1u;
}

static inline bool EpiUmdPm4Put(EPI_UMD_PM4_BUF* b, uint32_t val)
{
    if (b->Count >= b->Capacity) { return false; }
    b->Words[b->Count++] = val;
    return true;
}

static inline bool EpiUmdPm4Reg(EPI_UMD_PM4_BUF* b, uint32_t reg, uint32_t val)
{
    const uint32_t hdr = 0x40000001u | (reg << 8) | (EpiUmdPm4Odd(reg) << 27);
    return EpiUmdPm4Put(b, hdr) && EpiUmdPm4Put(b, val);
}

static inline bool EpiUmdPm4RegN(EPI_UMD_PM4_BUF* b, uint32_t reg, const uint32_t* vals, uint32_t cnt)
{
    if (cnt == 0u || cnt > 127u) { return false; }
    const uint32_t hdr = 0x40000000u | (reg << 8) | (EpiUmdPm4Odd(reg) << 27) | cnt | (EpiUmdPm4Odd(cnt) << 7);
    if (!EpiUmdPm4Put(b, hdr)) { return false; }
    for (uint32_t i = 0; i < cnt; ++i)
    {
        if (!EpiUmdPm4Put(b, vals[i])) { return false; }
    }
    return true;
}

static inline bool EpiUmdPm4Pkt7(EPI_UMD_PM4_BUF* b, uint32_t op, uint32_t cnt)
{
    const uint32_t hdr = 0x70000000u | (op << 16) | (EpiUmdPm4Odd(op) << 23) | cnt | (EpiUmdPm4Odd(cnt) << 15);
    return EpiUmdPm4Put(b, hdr);
}

// Conservative upper bound on DWORDs needed for one 1D R32_UINT chunk (FILL <= 36 dw, COPY <= 46 dw).
static const uint32_t EPI_UMD_PM4_FILL_CHUNK_DW = 36u;
static const uint32_t EPI_UMD_PM4_COPY_CHUNK_DW = 46u;

// Emit one 1D R32_UINT chunk (up to 64 KiB, arbitrary 4-byte alignment) into b.
// Returns bytes covered (multiple of 4), or 0 if b does not have enough capacity or args are invalid.
static inline uint32_t EpiUmdPm4EmitLinearChunk(EPI_UMD_PM4_BUF* b, bool copy,
                                                uint64_t dstVa, uint64_t srcVa,
                                                uint64_t leftBytes, uint32_t fillPattern)
{
    if (b == nullptr || b->Words == nullptr || dstVa == 0 || (dstVa & 3ull) != 0 ||
        leftBytes < 4ull || (leftBytes & 3ull) != 0 ||
        (copy && (srcVa == 0 || (srcVa & 3ull) != 0)))
    {
        return 0u;
    }
    const uint32_t need = copy ? EPI_UMD_PM4_COPY_CHUNK_DW : EPI_UMD_PM4_FILL_CHUNK_DW;
    if (b->Capacity < b->Count || (b->Capacity - b->Count) < need) { return 0u; }

    const uint32_t dx = static_cast<uint32_t>(dstVa & 63ull) / 4u;
    const uint32_t sx = copy ? (static_cast<uint32_t>(srcVa & 63ull) / 4u) : 0u;
    uint64_t count = leftBytes / 4ull;
    if (count > 0x4000ull - dx) { count = 0x4000ull - dx; }
    if (copy && count > 0x4000ull - sx) { count = 0x4000ull - sx; }
    const uint32_t width = static_cast<uint32_t>(count);
    if (width == 0u) { return 0u; }

    const uint32_t start = b->Count;
    bool ok = true;
    ok = ok && EpiUmdPm4Reg(b, 0x8E07u, 0x10000000u); // RB_CCU_CNTL sysmem mode
    ok = ok && EpiUmdPm4Reg(b, 0x8C01u, 0u);          // RB_2D_ROP_CNTL
    const uint32_t control = (7u << 24) | (15u << 20) | (0x4Bu << 8) | (copy ? 0u : 0x80u);
    ok = ok && EpiUmdPm4Reg(b, 0x8C00u, control);     // RB_2D_BLIT_CNTL
    ok = ok && EpiUmdPm4Reg(b, 0x8400u, control);     // GRAS_2D_BLIT_CNTL
    ok = ok && EpiUmdPm4Reg(b, 0xACC0u, 0xF000u | (0x4Bu << 3) | (2u << 1)); // SP_2D_DST_FORMAT
    if (copy)
    {
        ok = ok && EpiUmdPm4Reg(b, 0xB4C0u, 0x0050004Bu);
        ok = ok && EpiUmdPm4Reg(b, 0xB4C1u, (sx + width) | (1u << 15));
        ok = ok && EpiUmdPm4Reg(b, 0xB4C2u, static_cast<uint32_t>(srcVa & ~63ull));
        ok = ok && EpiUmdPm4Reg(b, 0xB4C3u, static_cast<uint32_t>(srcVa >> 32));
        ok = ok && EpiUmdPm4Reg(b, 0xB4C4u, 0u);
        ok = ok && EpiUmdPm4Reg(b, 0x8401u, sx << 8);
        ok = ok && EpiUmdPm4Reg(b, 0x8402u, (sx + width - 1u) << 8);
        ok = ok && EpiUmdPm4Reg(b, 0x8403u, 0u);
        ok = ok && EpiUmdPm4Reg(b, 0x8404u, 0u);
    }
    else
    {
        ok = ok && EpiUmdPm4Reg(b, 0x8C2Cu, fillPattern);
        ok = ok && EpiUmdPm4Reg(b, 0x8C2Du, 0u);
        ok = ok && EpiUmdPm4Reg(b, 0x8C2Eu, 0u);
        ok = ok && EpiUmdPm4Reg(b, 0x8C2Fu, 0u);
    }
    ok = ok && EpiUmdPm4Reg(b, 0x8C17u, 0x4Bu);
    ok = ok && EpiUmdPm4Reg(b, 0x8C18u, static_cast<uint32_t>(dstVa & ~63ull));
    ok = ok && EpiUmdPm4Reg(b, 0x8C19u, static_cast<uint32_t>(dstVa >> 32));
    ok = ok && EpiUmdPm4Reg(b, 0x8C1Au, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x8405u, dx);
    ok = ok && EpiUmdPm4Reg(b, 0x8406u, dx + width - 1u);
    ok = ok && EpiUmdPm4Pkt7(b, 0x26u, 0u); // CP_WAIT_FOR_IDLE
    ok = ok && EpiUmdPm4Pkt7(b, 0x2Cu, 1u); // CP_BLIT SCALE
    ok = ok && EpiUmdPm4Put(b, 3u);
    ok = ok && EpiUmdPm4Pkt7(b, 0x26u, 0u); // CP_WAIT_FOR_IDLE
    if (!ok)
    {
        b->Count = start;
        return 0u;
    }
    return width * 4u;
}

// ---- W-6a: Minimal A6xx 3D triangle pipeline PM4 builder ----
// Exact silicon-proven register sequence from G-5b + R-1 + V-1 (Adreno 642L / a660 gen4):
//   - Sysmem direct rendering (no GMEM / binning), linear 4-byte color MRT0 (FMT6_8_8_8_8_UNORM)
//   - VFD fetches 1 stream (stride 32 B): r0.xyzw = screen-space pos (float4), r1.xyzw = color (float4)
//   - VS (nop; end) passes r0/r1 to VPC (loc 0..3 = color varying, loc 4..7 = position)
//   - FS ((rpt3)bary.f (ei)r1.x, (r)0, r0.x; (rpt5)nop; end) interpolates varying color -> MRT0
//   - Every register is outside CP_PROTECT_REG (safe under hardware CP_SET_PROTECTED_MODE(1))

static const uint32_t EPI_UMD_3D_VS_WORDS[32] = {
    0x00000000u, 0x00000000u, 0x00000000u, 0x03000000u
};

static const uint32_t EPI_UMD_3D_FS_WORDS[32] = {
    0x00002000u, 0x47308B04u, 0x00000000u, 0x00000500u,
    0x00000000u, 0x03000000u
};

struct EPI_UMD_3D_DRAW_DESC
{
    uint64_t VsVa;          // 128-byte aligned GPU VA of EPI_UMD_3D_VS_WORDS
    uint64_t FsVa;          // 128-byte aligned GPU VA of EPI_UMD_3D_FS_WORDS
    uint64_t VbVa;          // 4-byte aligned GPU VA of vertex buffer (32 B/vertex)
    uint64_t RtVa;          // 64-byte aligned GPU VA of linear 4-byte MRT0 surface
    uint64_t FlushVa;       // 4-byte aligned GPU VA for PC_CCU_FLUSH_COLOR_TS scratch DWORD
    uint32_t VbBytes;       // byte size of VB (>= VertexCount * 32)
    uint32_t VertexCount;   // multiple of 3, >= 3 (TRILIST)
    uint32_t RtPitchBytes;  // row pitch in bytes (multiple of 64, non-zero)
    uint32_t ScissorMinX;   // inclusive min X
    uint32_t ScissorMinY;   // inclusive min Y
    uint32_t ScissorMaxX;   // exclusive max X (> ScissorMinX)
    uint32_t ScissorMaxY;   // exclusive max Y (> ScissorMinY)
};

// Conservative upper bound on DWORDs emitted by EpiUmdPm4EmitTri3d (actual ~342 dw).
static const uint32_t EPI_UMD_PM4_TRI3D_DW = 384u;

static inline bool EpiUmdPm4EmitTri3d(EPI_UMD_PM4_BUF* b, const EPI_UMD_3D_DRAW_DESC* d)
{
    if (b == nullptr || b->Words == nullptr || d == nullptr ||
        d->VsVa == 0 || (d->VsVa & 127ull) != 0 ||
        d->FsVa == 0 || (d->FsVa & 127ull) != 0 ||
        d->VbVa == 0 || (d->VbVa & 3ull) != 0 ||
        d->RtVa == 0 || (d->RtVa & 63ull) != 0 ||
        d->FlushVa == 0 || (d->FlushVa & 3ull) != 0 ||
        d->VertexCount < 3u || (d->VertexCount % 3u) != 0 ||
        d->VbBytes < d->VertexCount * 32u ||
        d->RtPitchBytes == 0 || (d->RtPitchBytes & 63u) != 0 || (d->RtPitchBytes / 64u) > 0xFFFFu ||
        d->ScissorMinX >= d->ScissorMaxX || d->ScissorMinY >= d->ScissorMaxY ||
        d->ScissorMaxX > 0x4000u || d->ScissorMaxY > 0x4000u)
    {
        return false;
    }
    if (b->Capacity < b->Count || (b->Capacity - b->Count) < EPI_UMD_PM4_TRI3D_DW) { return false; }

    const uint32_t start = b->Count;
    const uint32_t scTl = (d->ScissorMinY << 16) | d->ScissorMinX;
    const uint32_t scBr = ((d->ScissorMaxY - 1u) << 16) | (d->ScissorMaxX - 1u);
    const uint32_t scPair[2] = { scTl, scBr };
    const uint32_t pitch64 = d->RtPitchBytes / 64u;
    bool ok = true;

    // 1. G-5b cache/CCU/UCHE init (all outside CP_PROTECT_REG)
    ok = ok && EpiUmdPm4Pkt7(b, 0x46u, 1u) && EpiUmdPm4Put(b, 0x31u); // CACHE_INVALIDATE
    ok = ok && EpiUmdPm4Pkt7(b, 0x26u, 0u);                            // CP_WAIT_FOR_IDLE
    ok = ok && EpiUmdPm4Reg(b, 0x8E04u, 0x04100000u);
    ok = ok && EpiUmdPm4Reg(b, 0x8E01u, 0x00000000u);
    ok = ok && EpiUmdPm4Reg(b, 0x0E12u, 0x00000001u);
    ok = ok && EpiUmdPm4Reg(b, 0x8E07u, 0x10000000u);                  // RB_CCU_CNTL sysmem
    ok = ok && EpiUmdPm4Pkt7(b, 0x26u, 0u);

    // 2. R-1 tu6_init_static_regs (25 static register packets)
    ok = ok && EpiUmdPm4Reg(b, 0xAE00u, 0x00000006u);
    { const uint32_t v[2] = { 0x00001400u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0xAE03u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0xAE0Fu, 0x0000003Fu);
    ok = ok && EpiUmdPm4Reg(b, 0xB600u, 0x05008000u);
    ok = ok && EpiUmdPm4Reg(b, 0xB605u, 0x00000044u);
    { const uint32_t v[2] = { 0x00000080u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0xBE00u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0xBE04u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9600u, 0x02000000u);
    ok = ok && EpiUmdPm4Reg(b, 0x8600u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0xAB20u, 0u);
    { const uint32_t v[2] = { 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0xB182u, v, 2u); }
    { const uint32_t v[2] = { 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0xA9A8u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0xAB00u, 0x00000005u);
    { const uint32_t v[3] = { 0u, 0u, 1u }; ok = ok && EpiUmdPm4RegN(b, 0xA007u, v, 3u); }
    { const uint32_t v[2] = { 0x0000001Fu, 1u }; ok = ok && EpiUmdPm4RegN(b, 0x9804u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0x8110u, 0u);
    { const uint32_t v[7] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x8818u, v, 7u); }
    ok = ok && EpiUmdPm4Reg(b, 0x88F0u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9236u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x8099u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x80AFu, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9602u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9E72u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0xB309u, 0x000000A2u);
    { const uint32_t v[2] = { 0u, 0xFFFF0000u }; ok = ok && EpiUmdPm4RegN(b, 0x8864u, v, 2u); }

    // 3. Sysmem render begin + scissor + bypass markers
    ok = ok && EpiUmdPm4Pkt7(b, 0x43u, 3u) && EpiUmdPm4Put(b, 0x00040000u) && EpiUmdPm4Put(b, 0u) && EpiUmdPm4Put(b, 0u);
    ok = ok && EpiUmdPm4RegN(b, 0x80F0u, scPair, 2u); // GRAS_SC_WINDOW_SCISSOR_TL/BR
    ok = ok && EpiUmdPm4RegN(b, 0x840Au, scPair, 2u); // GRAS_2D_RESOLVE_CNTL_1/2
    { const uint32_t v[2] = { 0u, 1u }; ok = ok && EpiUmdPm4RegN(b, 0x8890u, v, 2u); }
    { const uint32_t v[2] = { 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x88D3u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0xB4D1u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0xB307u, 0u);
    { const uint32_t v[4] = { 0x00C00000u, 0u, 0u, 4u }; ok = ok && EpiUmdPm4RegN(b, 0x8800u, v, 4u); }
    { const uint32_t v[4] = { 2u, 0x00C00000u, 0u, 4u }; ok = ok && EpiUmdPm4RegN(b, 0x80A0u, v, 4u); }
    { const uint32_t v[2] = { 0u, 4u }; ok = ok && EpiUmdPm4RegN(b, 0xB300u, v, 2u); }
    ok = ok && EpiUmdPm4Pkt7(b, 0x65u, 1u) && EpiUmdPm4Put(b, 1u); // CP_SET_MARKER RM6_BYPASS
    ok = ok && EpiUmdPm4Pkt7(b, 0x1Du, 1u) && EpiUmdPm4Put(b, 0u); // CP_SKIP_IB2_ENABLE_GLOBAL
    ok = ok && EpiUmdPm4Pkt7(b, 0x64u, 1u) && EpiUmdPm4Put(b, 1u); // CP_SET_VISIBILITY_OVERRIDE
    ok = ok && EpiUmdPm4Pkt7(b, 0x63u, 1u) && EpiUmdPm4Put(b, 0u); // CP_SET_MODE

    // 4. Shaders (V-1: VS FULLREGFOOTPRINT=2, FS FULLREGFOOTPRINT=2 + VARYING)
    ok = ok && EpiUmdPm4Reg(b, 0xBB08u, 0x000000BFu); // HLSQ_INVALIDATE_CMD
    { const uint32_t v[3] = { 0x100u, 1u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0xA823u, v, 3u); }
    ok = ok && EpiUmdPm4Reg(b, 0xA83Bu, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0xA863u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0xA894u, 0u);
    { const uint32_t v[2] = { 0x100u, 1u }; ok = ok && EpiUmdPm4RegN(b, 0xAB04u, v, 2u); }
    { const uint32_t v[4] = { 0x101u, 0u, 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0xB800u, v, 4u); }
    { const uint32_t v[2] = { 0x101u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0xBB10u, v, 2u); }

    ok = ok && EpiUmdPm4Reg(b, 0xA800u, 0x00100100u); // SP_VS_CTRL_REG0 (V-1)
    {
        const uint32_t v[7] = { 0u, static_cast<uint32_t>(d->VsVa), static_cast<uint32_t>(d->VsVa >> 32), 0u, 0u, 0u, 0u };
        ok = ok && EpiUmdPm4RegN(b, 0xA81Bu, v, 7u);
    }
    ok = ok && EpiUmdPm4Pkt7(b, 0x32u, 3u) && EpiUmdPm4Put(b, 0x00620000u) &&
         EpiUmdPm4Put(b, static_cast<uint32_t>(d->VsVa)) && EpiUmdPm4Put(b, static_cast<uint32_t>(d->VsVa >> 32));

    ok = ok && EpiUmdPm4Reg(b, 0xA980u, 0x81400100u); // SP_FS_CTRL_REG0 (V-1)
    {
        const uint32_t v[7] = { 0u, static_cast<uint32_t>(d->FsVa), static_cast<uint32_t>(d->FsVa >> 32), 0u, 0u, 0u, 0u };
        ok = ok && EpiUmdPm4RegN(b, 0xA982u, v, 7u);
    }
    ok = ok && EpiUmdPm4Pkt7(b, 0x34u, 3u) && EpiUmdPm4Put(b, 0x00720000u) &&
         EpiUmdPm4Put(b, static_cast<uint32_t>(d->FsVa)) && EpiUmdPm4Put(b, static_cast<uint32_t>(d->FsVa >> 32));

    // 5. VPC / PC linkage (V-1: var0=r1.xyzw at loc 0..3, pos=r0.xyzw at loc 4..7)
    { const uint32_t v[2] = { 0u, 8u }; ok = ok && EpiUmdPm4RegN(b, 0x9B00u, v, 2u); }
    { const uint32_t v[2] = { 2u, 0x0F000F04u }; ok = ok && EpiUmdPm4RegN(b, 0xA802u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0xA813u, 0x00000400u);
    { const uint32_t v[2] = { 0u, 0x00FF0408u }; ok = ok && EpiUmdPm4RegN(b, 0x9300u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0x9101u, 0x00FFFF00u);
    ok = ok && EpiUmdPm4Reg(b, 0x9311u, 0x00FFFF00u);
    { const uint32_t v[2] = { 0x00000381u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x8000u, v, 2u); } // GRAS_CL_CNTL pixel coords
    ok = ok && EpiUmdPm4Reg(b, 0x9104u, 0x0000FFFFu);
    ok = ok && EpiUmdPm4Reg(b, 0x9314u, 0x0000FFFFu);
    ok = ok && EpiUmdPm4Reg(b, 0x809Bu, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9107u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9200u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9208u, 0u);
    {
        const uint32_t v[7] = { 0u, 0u, 0xFFFFFFF0u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u };
        ok = ok && EpiUmdPm4RegN(b, 0x9210u, v, 7u);
    }
    { const uint32_t v[3] = { 0xFF01FF04u, 0u, 1u }; ok = ok && EpiUmdPm4RegN(b, 0x9304u, v, 3u); }
    ok = ok && EpiUmdPm4Reg(b, 0x9806u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9808u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9980u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x9B07u, 0u);

    // 6. VFD vertex fetch (V-1: 1 stream stride 32 B, 2 vec4 float decodes -> r0, r1)
    {
        const uint32_t v[7] = { 0x201u, 0xFCFCFCFCu, 0xFCFCu, 0xFCFCFCFCu, 0xFCu, 0xFCFCu, 0u };
        ok = ok && EpiUmdPm4RegN(b, 0xA000u, v, 7u);
    }
    { const uint32_t v[2] = { 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0xA00Eu, v, 2u); }
    {
        const uint32_t v[4] = { static_cast<uint32_t>(d->VbVa), static_cast<uint32_t>(d->VbVa >> 32), d->VbBytes, 32u };
        ok = ok && EpiUmdPm4RegN(b, 0xA010u, v, 4u);
    }
    { const uint32_t v[2] = { 0xC8200000u, 1u }; ok = ok && EpiUmdPm4RegN(b, 0xA090u, v, 2u); }
    { const uint32_t v[2] = { 0xC8200200u, 1u }; ok = ok && EpiUmdPm4RegN(b, 0xA092u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0xA0D0u, 0x0Fu);
    ok = ok && EpiUmdPm4Reg(b, 0xA0D1u, 0x4Fu);

    // 7. FS inputs (barycentric IJ -> r0.xy) and MRT0 output (r1.xyzw)
    ok = ok && EpiUmdPm4Reg(b, 0xA99Eu, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0xB980u, 2u);
    {
        const uint32_t v[5] = { 7u, 0xFCFCFCFCu, 0xFCFCFC00u, 0xFCFCFCFCu, 0xFCFCu };
        ok = ok && EpiUmdPm4RegN(b, 0xB982u, v, 5u);
    }
    ok = ok && EpiUmdPm4Reg(b, 0x8005u, 1u);
    { const uint32_t v[7] = { 0x401u, 0u, 0u, 1u, 0xFu, 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x8809u, v, 7u); }
    { const uint32_t v[2] = { 0u, 0x10u }; ok = ok && EpiUmdPm4RegN(b, 0x8810u, v, 2u); }
    { const uint32_t v[2] = { 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x8100u, v, 2u); }
    ok = ok && EpiUmdPm4Reg(b, 0x8109u, 0u);
    { const uint32_t v[6] = { 0u, 0u, 0xFu, 0xFCFCFC00u, 1u, 4u }; ok = ok && EpiUmdPm4RegN(b, 0xA989u, v, 6u); }
    ok = ok && EpiUmdPm4Reg(b, 0xA996u, 0x30u);

    // 8. GRAS scissor + RB MRT0 + depth/stencil disabled
    ok = ok && EpiUmdPm4Reg(b, 0x8090u, 0u);
    ok = ok && EpiUmdPm4RegN(b, 0x80D0u, scPair, 2u);
    ok = ok && EpiUmdPm4RegN(b, 0x80B0u, scPair, 2u);
    ok = ok && EpiUmdPm4Reg(b, 0x8094u, 0u);
    ok = ok && EpiUmdPm4Reg(b, 0x8098u, 0u);
    { const uint32_t v[2] = { 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x8114u, v, 2u); }
    {
        const uint32_t v[8] = {
            0x780u, 0u, 0x30u, pitch64, 0u,
            static_cast<uint32_t>(d->RtVa), static_cast<uint32_t>(d->RtVa >> 32), 0u
        };
        ok = ok && EpiUmdPm4RegN(b, 0x8820u, v, 8u);
    }
    { const uint32_t v[3] = { 0u, 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x8870u, v, 3u); }
    { const uint32_t v[2] = { 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x8880u, v, 2u); }
    { const uint32_t v[3] = { 0u, 0u, 0u }; ok = ok && EpiUmdPm4RegN(b, 0x8887u, v, 3u); }
    ok = ok && EpiUmdPm4Reg(b, 0x8898u, 0u);

    // 9. Draw TRILIST + flush CCU to sysmem + invalidate UCHE for subsequent 2D reads
    ok = ok && EpiUmdPm4Pkt7(b, 0x38u, 3u) && EpiUmdPm4Put(b, 0x84u) && EpiUmdPm4Put(b, 1u) && EpiUmdPm4Put(b, d->VertexCount);
    ok = ok && EpiUmdPm4Pkt7(b, 0x46u, 4u) && EpiUmdPm4Put(b, 0x1Du) &&
         EpiUmdPm4Put(b, static_cast<uint32_t>(d->FlushVa)) && EpiUmdPm4Put(b, static_cast<uint32_t>(d->FlushVa >> 32)) &&
         EpiUmdPm4Put(b, 0xCAFE3D01u);
    ok = ok && EpiUmdPm4Pkt7(b, 0x26u, 0u);
    ok = ok && EpiUmdPm4Pkt7(b, 0x46u, 1u) && EpiUmdPm4Put(b, 0x31u);
    ok = ok && EpiUmdPm4Pkt7(b, 0x26u, 0u);

    if (!ok)
    {
        b->Count = start;
        return false;
    }
    return true;
}
