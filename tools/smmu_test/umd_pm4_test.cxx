// SPDX-License-Identifier: MIT
// Host unit tests for W-5b UMD PM4 2D-blit encoder (src/epinephrine/umd/epi_umd_pm4.hxx).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../src/epinephrine/umd/epi_umd_pm4.hxx"

static int g_Fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s (line %d)\n", (msg), __LINE__); ++g_Fails; } } while (0)

static bool CheckOddParity(uint32_t hdr)
{
    const uint32_t type = hdr >> 28;
    if (type == 4u)
    {
        const uint32_t reg = (hdr >> 8) & 0x3FFFFu;
        const uint32_t p = (hdr >> 27) & 1u;
        const uint32_t cnt = hdr & 0x7Fu;
        const uint32_t pcnt = (hdr >> 7) & 1u;
        return p == EpiUmdPm4Odd(reg) && pcnt == EpiUmdPm4Odd(cnt);
    }
    if (type == 7u)
    {
        const uint32_t op = (hdr >> 16) & 0x7Fu;
        const uint32_t pop = (hdr >> 23) & 1u;
        const uint32_t cnt = hdr & 0x7FFFu;
        const uint32_t pcnt = (hdr >> 15) & 1u;
        return pop == EpiUmdPm4Odd(op) && pcnt == EpiUmdPm4Odd(cnt);
    }
    return false;
}

// Exact CP_PROTECT_REG values from src/epinephrine/gmu/gx_init.inc (GmuGxStageETable 0x850..0x87F).
static bool IsProtectedReg(uint32_t r)
{
    static const uint32_t kProt[] = {
        0x13FC0000u, 0x00140501u, 0x0BD0050Bu, 0x8000050Eu, 0x80000510u, 0x80000534u,
        0x82080800u, 0x802008A0u, 0x809008ABu, 0x02B808DEu, 0x81340900u, 0x89C8098Du,
        0x80040E00u, 0x80300E03u, 0x830C3C00u, 0x7FFC3CC4u, 0x873C8630u, 0x80008E00u,
        0x80008E08u, 0x807C8E50u, 0x89FC8E80u, 0x876C9624u, 0x80449E60u, 0x861C9E78u,
        0x873CA630u, 0x8000AE02u, 0x84BCAE50u, 0x8000B604u, 0x8018B608u, 0x8004BE02u,
        0x857CBE20u, 0x97FCD000u, 0xAFFCF000u, 0x7FFCFC00u, 0xFFFD8400u, 0xFFFDA400u,
        0x910DF400u, 0x01EDF844u, 0x8001F860u, 0x806DF887u, 0x8001F8C0u
    };
    for (size_t i = 0; i < sizeof(kProt) / sizeof(kProt[0]); ++i)
    {
        const uint32_t base = kProt[i] & 0x3FFFFu;
        const uint32_t len = (kProt[i] >> 18) & 0x1FFFu;
        if (r >= base && r <= base + len) { return true; }
    }
    return false;
}

static bool VerifyStream(const uint32_t* words, uint32_t count, uint32_t* outBlits)
{
    uint32_t i = 0, blits = 0;
    while (i < count)
    {
        const uint32_t h = words[i];
        if (!CheckOddParity(h)) { return false; }
        const uint32_t type = h >> 28;
        if (type == 4u)
        {
            const uint32_t cnt = h & 0x7Fu;
            if (i + 1u + cnt > count) { return false; }
            i += 1u + cnt;
        }
        else if (type == 7u)
        {
            const uint32_t op = (h >> 16) & 0x7Fu;
            const uint32_t cnt = h & 0x7FFFu;
            if (i + 1u + cnt > count) { return false; }
            if (op == 0x2Cu) { ++blits; }
            i += 1u + cnt;
        }
        else
        {
            return false;
        }
    }
    *outBlits = blits;
    return true;
}

int main(void)
{
    // 1. 256 KiB FILL splits into 4 exact 64 KiB CP_BLIT chunks with valid odd parity.
    {
        uint32_t buf[512] = {};
        EPI_UMD_PM4_BUF b = { buf, 512u, 0u };
        uint64_t dst = 0x100021000ull;
        uint64_t left = 256u * 1024u;
        uint32_t chunks = 0;
        while (left != 0)
        {
            const uint32_t n = EpiUmdPm4EmitLinearChunk(&b, false, dst, 0, left, 0xFF112233u);
            CHECK(n == 65536u, "64 KiB aligned fill chunk");
            dst += n;
            left -= n;
            ++chunks;
        }
        uint32_t blits = 0;
        CHECK(chunks == 4u, "4 fill chunks for 256 KiB");
        CHECK(b.Count <= 4u * EPI_UMD_PM4_FILL_CHUNK_DW, "fill dwords within bound");
        CHECK(VerifyStream(buf, b.Count, &blits) && blits == 4u, "fill PM4 stream parity & blit count");
    }

    // 2. Unaligned 4-byte COPY respects 0x4000-dx / 0x4000-sx limits and produces valid PM4.
    {
        uint32_t buf[512] = {};
        EPI_UMD_PM4_BUF b = { buf, 512u, 0u };
        const uint32_t n = EpiUmdPm4EmitLinearChunk(&b, true, 0x20004ull, 0x6003Cull, 65536u, 0);
        // sx = 60/4 = 15 -> max width = 0x4000 - 15 = 16369 dwords = 65476 bytes
        CHECK(n == (0x4000u - 15u) * 4u, "unaligned copy clamps to 0x4000 - sx");
        uint32_t blits = 0;
        CHECK(b.Count <= EPI_UMD_PM4_COPY_CHUNK_DW, "copy dwords within bound");
        CHECK(VerifyStream(buf, b.Count, &blits) && blits == 1u, "copy PM4 stream parity & blit count");
    }

    // 3. Capacity exhaustion rolls back Count cleanly without partial packet corruption.
    {
        uint32_t buf[64] = {};
        EPI_UMD_PM4_BUF b = { buf, 40u, 10u };
        const uint32_t n = EpiUmdPm4EmitLinearChunk(&b, true, 0x20000ull, 0x60000ull, 4096u, 0);
        CHECK(n == 0u && b.Count == 10u, "insufficient capacity rejects cleanly");
    }

    // 4. Rejects unaligned or zero addresses / zero length.
    {
        uint32_t buf[64] = {};
        EPI_UMD_PM4_BUF b = { buf, 64u, 0u };
        CHECK(EpiUmdPm4EmitLinearChunk(&b, false, 0x20002ull, 0, 64u, 0) == 0u, "rejects 2-byte aligned dst");
        CHECK(EpiUmdPm4EmitLinearChunk(&b, true, 0x20000ull, 0, 64u, 0) == 0u, "rejects null src on copy");
        CHECK(EpiUmdPm4EmitLinearChunk(&b, false, 0x20000ull, 0, 6u, 0) == 0u, "rejects non-4B length");
    }

    // 5. W-6a 3D triangle PM4 stream: parity, zero CP_PROTECT hits, key packets & dynamic fields.
    {
        uint32_t buf[512] = {};
        EPI_UMD_PM4_BUF b = { buf, 512u, 0u };
        EPI_UMD_3D_DRAW_DESC dd = {};
        dd.VsVa = 0x100020000ull;
        dd.FsVa = 0x100020080ull;
        dd.VbVa = 0x100020200ull;
        dd.RtVa = 0x100040000ull;
        dd.FlushVa = 0x100020100ull;
        dd.VbBytes = 96u;
        dd.VertexCount = 3u;
        dd.RtPitchBytes = 1024u;
        dd.ScissorMinX = 0u;
        dd.ScissorMinY = 0u;
        dd.ScissorMaxX = 256u;
        dd.ScissorMaxY = 256u;

        CHECK(EpiUmdPm4EmitTri3d(&b, &dd), "EpiUmdPm4EmitTri3d emits cleanly");
        CHECK(b.Count > 300u && b.Count <= EPI_UMD_PM4_TRI3D_DW, "3D IB size within bound");

        uint32_t i = 0, protHits = 0, draws = 0, vsLoads = 0, fsLoads = 0, ccuFlushes = 0;
        uint32_t gotPitch64 = 0, gotRtLo = 0, gotRtHi = 0, gotVbLo = 0, gotVerts = 0, gotScBr = 0;
        bool streamOk = true;
        while (i < b.Count)
        {
            const uint32_t h = buf[i];
            if (!CheckOddParity(h)) { streamOk = false; break; }
            const uint32_t ty = h >> 28;
            if (ty == 4u)
            {
                const uint32_t reg = (h >> 8) & 0x3FFFFu;
                const uint32_t cnt = h & 0x7Fu;
                if (i + 1u + cnt > b.Count) { streamOk = false; break; }
                for (uint32_t k = 0; k < cnt; ++k)
                {
                    if (IsProtectedReg(reg + k)) { ++protHits; }
                }
                if (reg == 0x8820u && cnt == 8u)
                {
                    gotPitch64 = buf[i + 4u];
                    gotRtLo = buf[i + 6u];
                    gotRtHi = buf[i + 7u];
                }
                if (reg == 0xA010u && cnt == 4u) { gotVbLo = buf[i + 1u]; }
                if (reg == 0x80F0u && cnt == 2u) { gotScBr = buf[i + 2u]; }
                i += 1u + cnt;
            }
            else if (ty == 7u)
            {
                const uint32_t op = (h >> 16) & 0x7Fu;
                const uint32_t cnt = h & 0x7FFFu;
                if (i + 1u + cnt > b.Count) { streamOk = false; break; }
                if (op == 0x32u && cnt == 3u) { ++vsLoads; }
                if (op == 0x34u && cnt == 3u) { ++fsLoads; }
                if (op == 0x38u && cnt == 3u && buf[i + 1u] == 0x84u) { ++draws; gotVerts = buf[i + 3u]; }
                if (op == 0x46u && cnt == 4u && buf[i + 1u] == 0x1Du) { ++ccuFlushes; }
                i += 1u + cnt;
            }
            else { streamOk = false; break; }
        }
        CHECK(streamOk, "3D PM4 stream parity & framing");
        CHECK(protHits == 0u, "zero CP_PROTECT_REG violations in 3D IB");
        CHECK(vsLoads == 1u && fsLoads == 1u && draws == 1u && ccuFlushes == 1u, "VS/FS load + TRILIST draw + CCU flush");
        CHECK(gotPitch64 == 16u && gotRtLo == 0x00040000u && gotRtHi == 1u, "MRT0 pitch64 & VA");
        CHECK(gotVbLo == 0x00020200u && gotVerts == 3u && gotScBr == 0x00FF00FFu, "VB VA, vertex count & scissor");
    }

    // 6. W-6a validation & capacity rollback.
    {
        uint32_t buf[512] = {};
        EPI_UMD_PM4_BUF b = { buf, 200u, 10u };
        EPI_UMD_3D_DRAW_DESC dd = { 0x20000ull, 0x20080ull, 0x20200ull, 0x40000ull, 0x20100ull, 96u, 3u, 1024u, 0, 0, 256, 256 };
        CHECK(!EpiUmdPm4EmitTri3d(&b, &dd) && b.Count == 10u, "3D insufficient capacity rolls back cleanly");
        b.Capacity = 512u;
        dd.VsVa = 0x20040ull; // not 128-byte aligned
        CHECK(!EpiUmdPm4EmitTri3d(&b, &dd), "3D rejects unaligned VS VA");
        dd.VsVa = 0x20000ull; dd.RtPitchBytes = 100u; // not 64-byte aligned
        CHECK(!EpiUmdPm4EmitTri3d(&b, &dd), "3D rejects non-64B pitch");
        dd.RtPitchBytes = 1024u; dd.VertexCount = 4u; // not multiple of 3
        CHECK(!EpiUmdPm4EmitTri3d(&b, &dd), "3D rejects non-TRILIST vertex count");
    }

    if (g_Fails == 0) { printf("umd_pm4_test: ALL PASS\n"); return 0; }
    printf("umd_pm4_test: %d FAILURES\n", g_Fails);
    return 1;
}
