// SPDX-License-Identifier: MIT
// Host verification of Milestone E / M6 declarative SoC & Panel profiles and
// EPI_ESCAPE_QUERY_GPU_INFO ABI parity with Turnip's tu_knl_epinephrine.cc.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstddef>

#include "../../src/epinephrine/epi_soc_profile.hxx"
#include "../../src/epinephrine/epi_panel_profile.hxx"

static int g_Fails = 0, g_Checks = 0;
#define CHECK(cond) do { ++g_Checks; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); ++g_Fails; } } while (0)

// Wire-compatible mirrors of EPI_ESCAPE_GPU_INFO (epi_wddm.hxx) and epi_escape_gpu_info (tu_knl_epinephrine.cc).
static constexpr uint32_t kEscapeMagic          = 0x43534550u;
static constexpr uint32_t kEscapePanelHbm       = 3u;
static constexpr uint32_t kEscapeQueryGpuInfo   = 4u;
static constexpr uint32_t kEscapeGpuInfoVersion = 1u;
static constexpr size_t   kEscapeAdapterNameLen = 64u;

struct KmdEscapeGpuInfoMirror {
    uint32_t Magic;
    uint32_t Op;
    uint32_t StructVersion;
    uint32_t StructBytes;
    uint32_t ChipId;
    uint32_t GpuId;
    uint32_t GmemSizeBytes;
    uint32_t CcuCount;
    uint64_t GmemBase;
    uint32_t VaBits;
    uint32_t MaxFreqHz;
    uint32_t Features;
    uint32_t SocId;
    uint32_t PanelId;
    uint32_t Reserved;
    char     AdapterName[kEscapeAdapterNameLen];
};

struct TurnipEscapeGpuInfoMirror {
    uint32_t magic;
    uint32_t op;
    uint32_t struct_version;
    uint32_t struct_bytes;
    uint32_t chip_id;
    uint32_t gpu_id;
    uint32_t gmem_size_bytes;
    uint32_t ccu_count;
    uint64_t gmem_base;
    uint32_t va_bits;
    uint32_t max_freq_hz;
    uint32_t features;
    uint32_t soc_id;
    uint32_t panel_id;
    uint32_t reserved;
    char     adapter_name[kEscapeAdapterNameLen];
};

static_assert(sizeof(KmdEscapeGpuInfoMirror) == 128, "KMD EPI_ESCAPE_GPU_INFO ABI v1 size");
static_assert(sizeof(TurnipEscapeGpuInfoMirror) == sizeof(KmdEscapeGpuInfoMirror), "KMD/Turnip struct size parity");
static_assert(offsetof(KmdEscapeGpuInfoMirror, ChipId) == offsetof(TurnipEscapeGpuInfoMirror, chip_id) &&
              offsetof(KmdEscapeGpuInfoMirror, GpuId) == offsetof(TurnipEscapeGpuInfoMirror, gpu_id) &&
              offsetof(KmdEscapeGpuInfoMirror, GmemSizeBytes) == offsetof(TurnipEscapeGpuInfoMirror, gmem_size_bytes) &&
              offsetof(KmdEscapeGpuInfoMirror, CcuCount) == offsetof(TurnipEscapeGpuInfoMirror, ccu_count) &&
              offsetof(KmdEscapeGpuInfoMirror, GmemBase) == offsetof(TurnipEscapeGpuInfoMirror, gmem_base) &&
              offsetof(KmdEscapeGpuInfoMirror, VaBits) == offsetof(TurnipEscapeGpuInfoMirror, va_bits) &&
              offsetof(KmdEscapeGpuInfoMirror, MaxFreqHz) == offsetof(TurnipEscapeGpuInfoMirror, max_freq_hz) &&
              offsetof(KmdEscapeGpuInfoMirror, Features) == offsetof(TurnipEscapeGpuInfoMirror, features) &&
              offsetof(KmdEscapeGpuInfoMirror, SocId) == offsetof(TurnipEscapeGpuInfoMirror, soc_id) &&
              offsetof(KmdEscapeGpuInfoMirror, PanelId) == offsetof(TurnipEscapeGpuInfoMirror, panel_id) &&
              offsetof(KmdEscapeGpuInfoMirror, AdapterName) == offsetof(TurnipEscapeGpuInfoMirror, adapter_name),
              "KMD/Turnip field offset parity");

static bool IsNonEmpty(const char* s)
{
    return s != nullptr && s[0] != '\0';
}

static void TestSm7325GroundTruth()
{
    const EPI_SOC_PROFILE* def = EpiDefaultSocProfile();
    CHECK(def == &g_EpiSocSm7325);
    CHECK(EpiFindSocProfile(EPI_SOC_SM7325) == &g_EpiSocSm7325);
    CHECK(EpiFindSocProfile(EPI_SOC_UNKNOWN) == nullptr);

    // Identity & Vulkan/Turnip geometry
    CHECK(def->SocId == EPI_SOC_SM7325);
    CHECK(strcmp(def->Name, "SM7325") == 0);
    CHECK(strcmp(def->AdapterDesc, "Epinephrine Adreno 642L") == 0);
    CHECK(def->ChipId == 0x06030500u);
    CHECK(def->GpuId == 635u);
    CHECK(def->GmemSizeBytes == 512u * 1024u);
    CHECK(def->GmemBase == 0x01000000ULL);
    CHECK(def->CcuCount == 2u);
    CHECK(def->VaBits == 36u);
    CHECK(def->MaxFreqHz == 550000000u);
    CHECK(def->HighestBankBit == 14u);
    CHECK(def->GmuChipId == 0x06035000u);
    CHECK(def->ReferenceOnly == 0u);
    CHECK((def->Features & EPI_GPU_FEAT_GPUMMU) != 0u);
    CHECK((def->Features & EPI_GPU_FEAT_SPARSE_VMA) != 0u);
    CHECK((def->Features & EPI_GPU_FEAT_PM4_IB1) != 0u);
    CHECK((def->Features & EPI_GPU_FEAT_IRQ_FENCE) != 0u);
    CHECK((def->Features & EPI_GPU_FEAT_GX_DVFS) != 0u);
    CHECK((def->Features & EPI_GPU_FEAT_WARM_RESTART) != 0u);

    // MMIO bases & SMMU mapping (must match epi_gmu.cxx / epi_hw.hxx / epi_smmu.cxx)
    CHECK(def->GpuBase == 0x03D00000ULL);
    CHECK(def->GpuSize == 0x00040000u);
    CHECK(def->GmuBase == 0x03D6A000ULL);
    CHECK(def->GmuSize == 0x00034000u);
    CHECK(def->GpuCcBase == 0x03D90000ULL);
    CHECK(def->GpuCcSize == 0x00009000u);
    CHECK(def->RsccOffset == 0x000E0000u);
    CHECK(def->GpuBase + def->RsccOffset == 0x03DE0000ULL);
    CHECK(def->GpuSmmuBase == 0x03DA0000ULL);
    CHECK(def->GpuSmmuSize == 0x00017000u);
    CHECK(def->GpuSmmuCbIndex == 0u);

    // Firmware names & PAS ID (must match epi_gpu.cxx / epi_zap.cxx)
    CHECK(strcmp(def->SqeFwName, "a660_sqe.fw") == 0);
    CHECK(strcmp(def->GmuFwName, "a660_gmu.bin") == 0);
    CHECK(strcmp(def->ZapFwName, "a660_zap.elf") == 0);
    CHECK(def->ZapPasId == 13u);

    // OPP table (must match gmu/hfi.inc)
    CHECK(def->OppCount == 3u);
    CHECK(def->Opps[0].FreqHz == 315000000u && def->Opps[0].GxVote == 0x00400201u && def->Opps[0].BwVote == 0u);
    CHECK(def->Opps[1].FreqHz == 450000000u && def->Opps[1].GxVote == 0x00800302u && def->Opps[1].BwVote == 0u);
    CHECK(def->Opps[2].FreqHz == 550000000u && def->Opps[2].GxVote == 0x00C00403u && def->Opps[2].BwVote == 0u);
    CHECK(def->Opps[def->OppCount - 1u].FreqHz == def->MaxFreqHz);

    // Phase 6-2 parity: verify derived GMU/RSCC/GBIF addresses and HFI perf table packing match spacewar ground truth.
    CHECK(def->GpuBase + 0x1F400ULL * 4ULL == 0x03D7D000ULL);
    CHECK(def->GpuBase + 0x1F800ULL * 4ULL == 0x03D7E000ULL);
    CHECK(def->GpuBase + 0x23800ULL * 4ULL == 0x03D8E000ULL);
    CHECK(def->GpuBase + 0x1B400ULL * 4ULL == 0x03D6D000ULL);
    CHECK(def->GpuBase + 0x1C400ULL * 4ULL == 0x03D71000ULL);
    CHECK(def->GpuBase + 0xF000ULL == 0x03D0F000ULL);
    uint32_t perf[59] = {};
    perf[1] = def->OppCount + 1u;
    perf[2] = 2u;
    for (uint32_t i = 0u; i < 16u; ++i) { perf[4u + i * 3u] = 0xFFFFFFFFu; }
    for (uint32_t i = 0u; i < def->OppCount; ++i)
    {
        perf[6u + i * 3u] = def->Opps[i].GxVote;
        perf[8u + i * 3u] = def->Opps[i].FreqHz / 1000u;
    }
    CHECK(perf[1] == 4u);
    CHECK(perf[6] == 0x00400201u && perf[8] == 315000u);
    CHECK(perf[9] == 0x00800302u && perf[11] == 450000u);
    CHECK(perf[12] == 0x00C00403u && perf[14] == 550000u);
}

static void TestAllSocProfiles()
{
    static const EPI_SOC_ID kExpectedIds[] = {
        EPI_SOC_SM7325, EPI_SOC_SM8250, EPI_SOC_SM8350, EPI_SOC_SM8450, EPI_SOC_SM8550
    };
    CHECK(EPI_SOC_PROFILE_COUNT == 5u);

    for (unsigned int i = 0u; i < EPI_SOC_PROFILE_COUNT; ++i)
    {
        const EPI_SOC_PROFILE* p = EpiFindSocProfile(kExpectedIds[i]);
        CHECK(p != nullptr);
        if (!p) { continue; }
        CHECK(p->SocId == static_cast<unsigned int>(kExpectedIds[i]));
        CHECK(IsNonEmpty(p->Name));
        CHECK(IsNonEmpty(p->AdapterDesc));
        CHECK(strlen(p->AdapterDesc) < kEscapeAdapterNameLen);
        CHECK(p->ChipId != 0u);
        CHECK(p->GpuId != 0u);
        // GMEM must be non-zero and power-of-2 aligned (at least 256 KiB granularity).
        CHECK(p->GmemSizeBytes >= 256u * 1024u);
        CHECK((p->GmemSizeBytes & (256u * 1024u - 1u)) == 0u);
        CHECK(p->GmemBase != 0ULL && (p->GmemBase & 0xFFFFFULL) == 0ULL);
        CHECK(p->CcuCount >= 1u && p->CcuCount <= 8u);
        CHECK(p->VaBits >= 36u && p->VaBits <= 48u);
        CHECK(p->MaxFreqHz > 0u);
        CHECK(p->HighestBankBit >= 13u && p->HighestBankBit <= 16u);
        CHECK(p->GpuBase != 0ULL && p->GpuSize >= 0x10000u);
        CHECK(p->GmuBase != 0ULL && p->GmuSize >= 0x10000u);
        CHECK(p->GpuCcBase != 0ULL && p->GpuCcSize >= 0x1000u);
        CHECK(p->RsccOffset != 0u);
        CHECK(p->GpuSmmuBase != 0ULL && p->GpuSmmuSize >= 0x10000u);
        CHECK(IsNonEmpty(p->SqeFwName));
        CHECK(IsNonEmpty(p->GmuFwName));
        CHECK(IsNonEmpty(p->ZapFwName));
        CHECK(p->ZapPasId == 13u);
        CHECK(p->OppCount >= 2u && p->OppCount <= EPI_SOC_MAX_OPPS);
        for (unsigned int j = 0u; j < p->OppCount; ++j)
        {
            CHECK(p->Opps[j].FreqHz > 0u);
            if (j > 0u)
            {
                CHECK(p->Opps[j].FreqHz > p->Opps[j - 1u].FreqHz);
            }
        }
        CHECK(p->Opps[p->OppCount - 1u].FreqHz == p->MaxFreqHz);

        if (kExpectedIds[i] == EPI_SOC_SM7325)
        {
            CHECK(p->ReferenceOnly == 0u);
        }
        else
        {
            CHECK(p->ReferenceOnly == 1u);
        }
    }

    // Spot-check reference SoC identities
    CHECK(g_EpiSocSm8250.ChipId == 0x06050002u && g_EpiSocSm8250.GpuId == 650u && g_EpiSocSm8250.GmemSizeBytes == 1024u * 1024u);
    CHECK(g_EpiSocSm8350.ChipId == 0x06060001u && g_EpiSocSm8350.GpuId == 660u && g_EpiSocSm8350.GmemSizeBytes == 1024u * 1024u);
    CHECK(g_EpiSocSm8450.ChipId == 0x07030001u && g_EpiSocSm8450.GpuId == 730u && g_EpiSocSm8450.GmemSizeBytes == 2u * 1024u * 1024u);
    CHECK(g_EpiSocSm8550.ChipId == 0x07040001u && g_EpiSocSm8550.GpuId == 740u && g_EpiSocSm8550.GmemSizeBytes == 3u * 1024u * 1024u);
}

static void TestPanelProfiles()
{
    CHECK(EPI_PANEL_PROFILE_COUNT == 2u);
    CHECK(EpiDefaultPanelProfile() == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiFindPanelProfile(EPI_PANEL_SPACEWAR_RM692E5) == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiFindPanelProfile(EPI_PANEL_GENERIC_GOP) == &g_EpiPanelGenericGop);

    // Spacewar Visionox RM692E5
    const EPI_PANEL_PROFILE* sw = &g_EpiPanelSpacewarRm692e5;
    CHECK(sw->PanelId == EPI_PANEL_SPACEWAR_RM692E5);
    CHECK(IsNonEmpty(sw->Name));
    CHECK(sw->Width == 1080u && sw->Height == 2400u);
    CHECK(sw->DefaultRefreshHz == 60u && sw->RefreshMask == 7u);
    CHECK(sw->PanelMode == EPI_PANEL_MODE_DSI_CMD);
    CHECK(sw->DscVersionMajor == 1u && sw->DscVersionMinor == 1u);
    CHECK(sw->DsiLanes == 4u && sw->DsiBaseLinkKhz == 343500u && sw->DsiBoostLinkKhz == 687000u);
    CHECK(sw->ResetGpio == 44u);
    CHECK(sw->BacklightMinLevel == 16u && sw->BacklightMaxLevel == 4095u && sw->BacklightDefaultLevel == 2048u);
    CHECK(sw->SupportsDcs == 1u && sw->SupportsBrightness == 1u && sw->SupportsPanelPower == 1u);
    CHECK(sw->SupportsDynamicRefresh == 1u && sw->SupportsDsiBoost == 1u);
    CHECK(sw->SupportsMdpVig0Scanout == 1u && sw->UseUefiGopFallback == 1u);

    // Generic UEFI GOP fallback safety invariants: must disable all board-specific DSI writes!
    const EPI_PANEL_PROFILE* gop = &g_EpiPanelGenericGop;
    CHECK(gop->PanelId == EPI_PANEL_GENERIC_GOP);
    CHECK(IsNonEmpty(gop->Name));
    CHECK(gop->PanelMode == EPI_PANEL_MODE_GOP_ONLY);
    CHECK(gop->RefreshMask == 1u && gop->DefaultRefreshHz == 60u);
    CHECK(gop->ResetGpio == EPI_PANEL_GPIO_NONE);
    CHECK(gop->DsiBaseLinkKhz == 0u && gop->DsiBoostLinkKhz == 0u && gop->DsiLanes == 0u);
    CHECK(gop->SupportsDcs == 0u);
    CHECK(gop->SupportsBrightness == 0u);
    CHECK(gop->SupportsPanelPower == 0u);
    CHECK(gop->SupportsDynamicRefresh == 0u);
    CHECK(gop->SupportsDsiBoost == 0u);
    CHECK(gop->UseUefiGopFallback == 1u);
    CHECK(gop->SupportsMdpVig0Scanout == 1u);
}

static void TestEscapeGpuInfoAbi()
{
    CHECK(kEscapePanelHbm == 3u);
    CHECK(kEscapeQueryGpuInfo == 4u);

    const EPI_SOC_PROFILE* soc = EpiDefaultSocProfile();
    const EPI_PANEL_PROFILE* panel = EpiDefaultPanelProfile();

    KmdEscapeGpuInfoMirror kmd = {};
    kmd.Magic = kEscapeMagic;
    kmd.Op = kEscapeQueryGpuInfo;
    kmd.StructVersion = kEscapeGpuInfoVersion;
    kmd.StructBytes = static_cast<uint32_t>(sizeof(kmd));
    kmd.ChipId = soc->ChipId;
    kmd.GpuId = soc->GpuId;
    kmd.GmemSizeBytes = soc->GmemSizeBytes;
    kmd.CcuCount = soc->CcuCount;
    kmd.GmemBase = soc->GmemBase;
    kmd.VaBits = soc->VaBits;
    kmd.MaxFreqHz = soc->MaxFreqHz;
    kmd.Features = soc->Features;
    kmd.SocId = soc->SocId;
    kmd.PanelId = panel->PanelId;
    strncpy_s(kmd.AdapterName, sizeof(kmd.AdapterName), soc->AdapterDesc, _TRUNCATE);

    TurnipEscapeGpuInfoMirror tu = {};
    memcpy(&tu, &kmd, sizeof(tu));
    CHECK(tu.magic == kEscapeMagic);
    CHECK(tu.op == kEscapeQueryGpuInfo);
    CHECK(tu.struct_version == 1u);
    CHECK(tu.struct_bytes == 128u);
    CHECK(tu.chip_id == 0x06030500u);
    CHECK(tu.gpu_id == 635u);
    CHECK(tu.gmem_size_bytes == 512u * 1024u);
    CHECK(tu.ccu_count == 2u);
    CHECK(tu.gmem_base == 0x01000000ULL);
    CHECK(tu.va_bits == 36u);
    CHECK(tu.max_freq_hz == 550000000u);
    CHECK(tu.soc_id == EPI_SOC_SM7325);
    CHECK(tu.panel_id == EPI_PANEL_SPACEWAR_RM692E5);
    CHECK(strcmp(tu.adapter_name, "Epinephrine Adreno 642L") == 0);
}

int main()
{
    TestSm7325GroundTruth();
    TestAllSocProfiles();
    TestPanelProfiles();
    TestEscapeGpuInfoAbi();
    printf("profile_test: %d checks, %d failures\n", g_Checks, g_Fails);
    return g_Fails ? 1 : 0;
}
