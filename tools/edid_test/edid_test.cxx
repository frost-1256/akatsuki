// SPDX-License-Identifier: MIT
// Host test: synthesize the EDID from a panel XML and compare it with a golden 128-byte EDID (hex string file).
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "../../src/epinephrine/epi_edid.hxx"
#include "../../src/epinephrine/epi_refresh.hxx"

static std::vector<char> ReadAll(const char* path)
{
    std::vector<char> b; FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) { return b; }
    char tmp[4096]; size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) { b.insert(b.end(), tmp, tmp + n); }
    fclose(f); return b;
}

// Multi-rate EDID: DTD1 60, DTD2 120, DTD3 name, DTD4 90 Hz.
static int TestRates(const unsigned char* base, const EPI_PANEL_TIMING& t)
{
    int bad = 0;
    auto check = [&bad](bool ok, const char* what) { if (!ok) { printf("  FAIL %s\n", what); ++bad; } };
    auto clock = [](const unsigned char* d) { return (unsigned int)(d[0] | (d[1] << 8)); };
    auto same = [](const unsigned char* a, const unsigned char* b, int from, int to)
    { for (int i = from; i < to; ++i) { if (a[i] != b[i]) { return false; } } return true; };
    const unsigned int total = 1181 * 2453;
    for (unsigned int mask = 0; mask <= EPI_REFRESH_ALL; ++mask)
    {
        unsigned char e[EPI_EDID_SIZE];
        for (int i = 0; i < EPI_EDID_SIZE; ++i) { e[i] = base[i]; }
        check(EpiEdidAddRefreshRates(e, &t, mask) == (mask | EPI_REFRESH_60), "returned rates");
        unsigned int sum = 0;
        for (unsigned char b : e) { sum += b; }
        check((sum & 0xFF) == 0, "checksum");
        check(same(e, base, 0, 72), "header and DTD1 unchanged");
        check(clock(e + 54) == total * 60ull / 10000, "60 Hz clock");
        check(same(e, base, 90, 108) && e[93] == 0xFC, "product name unchanged");
        check(e[126] == 0, "no extension block");
        const struct { unsigned int Bit, Hz, Offset; } slot[] = { { EPI_REFRESH_120, 120, 72 }, { EPI_REFRESH_90, 90, 108 } };
        for (const auto& s : slot)
        {
            if (mask & s.Bit)
            {
                const unsigned int c = clock(e + s.Offset);
                check(c == (unsigned long long)total * s.Hz / 10000, "pixel clock");
                check(same(e + 56, e + s.Offset + 2, 0, 16), "same timing as DTD1");
                check(EpiRefreshFromFrequency(c * 10000u, total) == s.Hz, "decoded rate");
                if (mask == EPI_REFRESH_ALL) { printf("  %u Hz: pclk10k=%u (%.3f Hz)\n", s.Hz, c, c * 10000.0 / total); }
            }
            else { check(same(e + s.Offset, base + s.Offset, 0, 18), "dummy descriptor kept"); }
        }
        if ((mask & ~EPI_REFRESH_60) == 0) { check(same(e, base, 0, 128), "60 Hz only = old EDID"); }
    }
    unsigned char e[EPI_EDID_SIZE];
    for (int i = 0; i < EPI_EDID_SIZE; ++i) { e[i] = base[i]; }
    EPI_PANEL_TIMING other = t; other.RefreshQ16 = 120u << 16;
    check(EpiEdidAddRefreshRates(e, &other, EPI_REFRESH_ALL) == 0 && same(e, base, 0, 128), "other base rate: not touched");
    other = t; other.HActive = 0xFFF; other.VActive = 0xFFF;   // 120 Hz clock does not fit into a DTD
    check((EpiEdidAddRefreshRates(e, &other, EPI_REFRESH_ALL) & EPI_REFRESH_120) == 0 && same(e + 72, base + 72, 0, 18), "clock overflow");
    printf("rates: %s\n", bad == 0 ? "PASS" : "FAIL");
    return bad;
}

int main(int argc, char** argv)
{
    if (argc < 3) { printf("usage: edid_test <panel.xml> <golden.hex>\n"); return 2; }
    std::vector<char> xml = ReadAll(argv[1]);
    std::vector<char> hex = ReadAll(argv[2]);
    unsigned char golden[EPI_EDID_SIZE]; unsigned int g = 0; int hi = -1;
    for (char c : hex)
    {
        int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) { continue; }
        if (hi < 0) { hi = d; } else { if (g < EPI_EDID_SIZE) { golden[g++] = (unsigned char)(hi * 16 + d); } hi = -1; }
    }
    if (xml.empty() || g != EPI_EDID_SIZE) { printf("input error xml=%zu golden=%u\n", xml.size(), g); return 2; }
    unsigned char edid[EPI_EDID_SIZE]; EPI_PANEL_TIMING t; int missing;
    int rc = EpiEdidFromPanelXml(xml.data(), (unsigned int)xml.size(), edid, &t, &missing);
    printf("rc=%d missing=%d active=%ux%u h(%u,%u,%u) v(%u,%u,%u) refreshQ16=0x%X pclk10k=%u invH=%u invV=%u\n", rc, missing,
           t.HActive, t.VActive, t.HFrontPorch, t.HBackPorch, t.HSyncPulse, t.VFrontPorch, t.VBackPorch, t.VSyncPulse,
           t.RefreshQ16, t.PixelClock10kHz, t.InvertHsync, t.InvertVsync);
    if (rc != 0) { return 1; }
    int diffs = 0;
    for (int i = 0; i < EPI_EDID_SIZE; ++i) { if (edid[i] != golden[i]) { printf("  diff @%3d syn=%02X gold=%02X\n", i, edid[i], golden[i]); ++diffs; } }
    printf("diffs=%d\n", diffs);
    return diffs == 0 && TestRates(edid, t) == 0 ? 0 : 1;
}
