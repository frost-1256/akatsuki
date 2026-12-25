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
