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
        return p == EpiUmdPm4Odd(reg);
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

    if (g_Fails == 0) { printf("umd_pm4_test: ALL PASS\n"); return 0; }
    printf("umd_pm4_test: %d FAILURES\n", g_Fails);
    return 1;
}
