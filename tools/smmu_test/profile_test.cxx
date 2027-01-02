// SPDX-License-Identifier: MIT
// Host verification of Milestone E / M6 (Phases 6-1, 6-2, 6-3):
//   - Declarative Adreno 6xx/7xx/8xx SoC & Panel profiles
//   - SM7325 / spacewar 100% bit-exact ground-truth parity
//   - PnP HWID matching & GenericGop Day-1 safe fallback
//   - Bounds-checked ACPI 6.x _DSD Device Properties parser (valid + malformed/truncated/fuzz)
//   - Runtime resolution precedence (Registry > _DSD > HWID > Default) + clamping + fail-closed guard
//   - EPI_ESCAPE_QUERY_GPU_INFO 128-byte ABI parity with Turnip's tu_knl_epinephrine.cc
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <vector>

#include "../../src/epinephrine/epi_soc_profile.hxx"
#include "../../src/epinephrine/epi_tsens.hxx"
#include "../../src/epinephrine/epi_panel_profile.hxx"
#include "../../src/epinephrine/epi_profile_select.hxx"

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

// ---- Wire-accurate Windows ACPI_EVAL_OUTPUT_BUFFER_V1 test encoder ----

static void AppendLe16(std::vector<uint8_t>& v, uint16_t x)
{
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
}

static void AppendLe32(std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
}

static std::vector<uint8_t> EncodeAcpiArgRaw(uint16_t type, const uint8_t* data, uint16_t dataLen)
{
    std::vector<uint8_t> out;
    AppendLe16(out, type);
    AppendLe16(out, dataLen);
    for (uint16_t i = 0; i < dataLen; ++i)
    {
        out.push_back(data[i]);
    }
    // Windows ACPI_METHOD_ARGUMENT_LENGTH pads DataLength < 4 up to 4 bytes.
    for (uint16_t i = dataLen; i < 4u; ++i)
    {
        out.push_back(0u);
    }
    return out;
}

static std::vector<uint8_t> EncodeAcpiU32(uint32_t val)
{
    uint8_t b[4] = {
        static_cast<uint8_t>(val & 0xFFu),
        static_cast<uint8_t>((val >> 8) & 0xFFu),
        static_cast<uint8_t>((val >> 16) & 0xFFu),
        static_cast<uint8_t>((val >> 24) & 0xFFu),
    };
    return EncodeAcpiArgRaw(EPI_ACPI_ARG_INTEGER, b, 4u);
}

static std::vector<uint8_t> EncodeAcpiU64(uint64_t val)
{
    uint8_t b[8] = {};
    for (unsigned int i = 0; i < 8u; ++i)
    {
        b[i] = static_cast<uint8_t>((val >> (i * 8u)) & 0xFFu);
    }
    return EncodeAcpiArgRaw(EPI_ACPI_ARG_INTEGER, b, 8u);
}

static std::vector<uint8_t> EncodeAcpiString(const char* s, bool includeNul = true)
{
    const size_t n = strlen(s) + (includeNul ? 1u : 0u);
    return EncodeAcpiArgRaw(EPI_ACPI_ARG_STRING,
                            reinterpret_cast<const uint8_t*>(s),
                            static_cast<uint16_t>(n));
}

static std::vector<uint8_t> EncodeAcpiBuffer(const uint8_t* data, uint16_t len)
{
    return EncodeAcpiArgRaw(EPI_ACPI_ARG_BUFFER, data, len);
}

static std::vector<uint8_t> EncodeAcpiPackage(const std::vector<std::vector<uint8_t>>& elems)
{
    std::vector<uint8_t> body;
    for (const auto& e : elems)
    {
        body.insert(body.end(), e.begin(), e.end());
    }
    return EncodeAcpiArgRaw(EPI_ACPI_ARG_PACKAGE,
                            body.empty() ? nullptr : body.data(),
                            static_cast<uint16_t>(body.size()));
}

static std::vector<uint8_t> EncodeAcpiPairStr(const char* key, const char* val, bool includeValNul = true)
{
    return EncodeAcpiPackage({ EncodeAcpiString(key), EncodeAcpiString(val, includeValNul) });
}

static std::vector<uint8_t> EncodeAcpiPairU32(const char* key, uint32_t val)
{
    return EncodeAcpiPackage({ EncodeAcpiString(key), EncodeAcpiU32(val) });
}

static std::vector<uint8_t> EncodeAcpiPairU64(const char* key, uint64_t val)
{
    return EncodeAcpiPackage({ EncodeAcpiString(key), EncodeAcpiU64(val) });
}

static std::vector<uint8_t> BuildAcpiEvalOut(const std::vector<std::vector<uint8_t>>& topArgs)
{
    std::vector<uint8_t> body;
    for (const auto& a : topArgs)
    {
        body.insert(body.end(), a.begin(), a.end());
    }
    std::vector<uint8_t> out;
    AppendLe32(out, EPI_ACPI_EVAL_OUT_SIG);
    AppendLe32(out, static_cast<uint32_t>(12u + body.size()));
    AppendLe32(out, static_cast<uint32_t>(topArgs.size()));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

static const uint8_t kDsdDevPropsUuid[16] = {
    0x14u, 0xD8u, 0xFFu, 0xDAu,
    0xBAu, 0x6Eu,
    0x8Cu, 0x4Du,
    0x8Au, 0x91u, 0xBCu, 0x9Bu, 0xBFu, 0x4Au, 0xA3u, 0x01u,
};

static const uint8_t kOtherVendorUuid[16] = {
    0x01u, 0x02u, 0x03u, 0x04u,
    0x05u, 0x06u,
    0x07u, 0x08u,
    0x09u, 0x0Au, 0x0Bu, 0x0Cu, 0x0Du, 0x0Eu, 0x0Fu, 0x10u,
};

// ---- Test Suites ----

static void TestSm7325GroundTruth()
{
    const EPI_SOC_PROFILE* def = EpiDefaultSocProfile();
    CHECK(def == &g_EpiSocSm7325);
    CHECK(EpiFindSocProfile(EPI_SOC_SM7325) == &g_EpiSocSm7325);
    CHECK(EpiFindSocProfileById(EPI_SOC_SM7325) == &g_EpiSocSm7325);
    CHECK(EpiFindSocProfile(EPI_SOC_UNKNOWN) == nullptr);
    CHECK(EpiFindSocProfileById(0u) == nullptr);

    // Identity & Vulkan/Turnip geometry (100% byte-identical to Phase 6-1/6-2 live spacewar)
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
    CHECK(EPI_GPU_FEAT_SPARSE_PRR == (1u << 6));
    CHECK(def->Features == (EPI_GPU_FEAT_GPUMMU | EPI_GPU_FEAT_SPARSE_VMA | EPI_GPU_FEAT_PM4_IB1 |
                            EPI_GPU_FEAT_IRQ_FENCE | EPI_GPU_FEAT_GX_DVFS | EPI_GPU_FEAT_WARM_RESTART));
    CHECK((def->Features & EPI_GPU_FEAT_SPARSE_PRR) == 0u);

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

    // TSENS Bank 1 GPU die sensor hardware contract (live-verified on spacewar)
    CHECK(def->TsensSrotBase == 0x0C223000ULL);
    CHECK(def->TsensTmBase == 0x0C265000ULL);
    CHECK(def->TsensSensorMask == 0x06u);
    CHECK(def->TsensSensorCount == 12u);
    CHECK(def->TsensMinDeciC == -400);
    CHECK(def->TsensMaxDeciC == 1300);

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
        EPI_SOC_SM7325,
        EPI_SOC_SM8150,
        EPI_SOC_SM8250,
        EPI_SOC_SM8350,
        EPI_SOC_SC8280XP,
        EPI_SOC_SM8450,
        EPI_SOC_SM8550,
        EPI_SOC_SM8650,
        EPI_SOC_X1E80100,
        EPI_SOC_SM8750,
    };
    CHECK(EPI_SOC_PROFILE_COUNT == 10u);

    for (unsigned int i = 0u; i < EPI_SOC_PROFILE_COUNT; ++i)
    {
        const EPI_SOC_PROFILE* p = EpiFindSocProfile(kExpectedIds[i]);
        CHECK(p != nullptr);
        CHECK(EpiFindSocProfileById(static_cast<unsigned int>(kExpectedIds[i])) == p);
        if (!p) { continue; }
        CHECK(EpiValidateSocProfile(p) == 1);
        CHECK(p->SocId == static_cast<unsigned int>(kExpectedIds[i]));
        CHECK(IsNonEmpty(p->Name));
        CHECK(IsNonEmpty(p->AdapterDesc));
        CHECK(strlen(p->AdapterDesc) < kEscapeAdapterNameLen);
        CHECK(p->ChipId != 0u);
        CHECK(p->GpuId != 0u);
        // GMEM must be non-zero, 64 KiB aligned, and <= 16 MiB.
        CHECK(p->GmemSizeBytes >= 256u * 1024u && p->GmemSizeBytes <= 16u * 1024u * 1024u);
        CHECK((p->GmemSizeBytes & (64u * 1024u - 1u)) == 0u);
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

        // Unique ChipId & Name round-trip lookup
        CHECK(EpiFindSocProfileByChipId(p->ChipId) == p);
        CHECK(EpiFindSocProfileByName(p->Name) == p);
        for (unsigned int k = i + 1u; k < EPI_SOC_PROFILE_COUNT; ++k)
        {
            CHECK(g_EpiSocProfiles[i]->SocId != g_EpiSocProfiles[k]->SocId);
            CHECK(g_EpiSocProfiles[i]->ChipId != g_EpiSocProfiles[k]->ChipId);
        }

        if (kExpectedIds[i] == EPI_SOC_SM7325)
        {
            CHECK(p->ReferenceOnly == 0u);
            CHECK(p->TsensSrotBase == 0x0C223000ULL && p->TsensTmBase == 0x0C265000ULL);
            CHECK(p->TsensSensorMask == 0x06u && p->TsensSensorCount == 12u);
            CHECK(p->TsensMinDeciC == -400 && p->TsensMaxDeciC == 1300);
        }
        else
        {
            CHECK(p->ReferenceOnly == 1u);
            // Non-SM7325 unverified SoCs must never touch SM7325 TSENS MMIO
            CHECK(p->TsensSrotBase == 0ULL && p->TsensTmBase == 0ULL);
            CHECK(p->TsensSensorMask == 0u && p->TsensSensorCount == 0u);
            CHECK(p->TsensMinDeciC == -400 && p->TsensMaxDeciC == 1300);
        }
    }

    // Case-insensitive name lookup & negative lookups
    CHECK(EpiFindSocProfileByName("sm7325") == &g_EpiSocSm7325);
    CHECK(EpiFindSocProfileByName("sc8280xp") == &g_EpiSocSc8280xp);
    CHECK(EpiFindSocProfileByName("x1e80100") == &g_EpiSocX1e80100);
    CHECK(EpiFindSocProfileByName("sm8750") == &g_EpiSocSm8750);
    CHECK(EpiFindSocProfileByName("UNKNOWN_SOC") == nullptr);
    CHECK(EpiFindSocProfileByName("") == nullptr);
    CHECK(EpiFindSocProfileByName(nullptr) == nullptr);
    CHECK(EpiFindSocProfileByChipId(0u) == nullptr);
    CHECK(EpiFindSocProfileByChipId(0xDEADBEEFu) == nullptr);

    // Verify exact Mesa freedreno_devices.py + Linux mainline constants across all 9 reference SoCs
    CHECK(g_EpiSocSm8150.ChipId == 0x06040001u && g_EpiSocSm8150.GpuId == 640u &&
          g_EpiSocSm8150.GmemSizeBytes == 1024u * 1024u && g_EpiSocSm8150.CcuCount == 2u &&
          g_EpiSocSm8150.HighestBankBit == 15u && g_EpiSocSm8150.GpuBase == 0x02C00000ULL &&
          strcmp(g_EpiSocSm8150.SqeFwName, "a630_sqe.fw") == 0 &&
          strcmp(g_EpiSocSm8150.GmuFwName, "a640_gmu.bin") == 0);
    CHECK(g_EpiSocSm8250.ChipId == 0x06050002u && g_EpiSocSm8250.GpuId == 650u &&
          g_EpiSocSm8250.GmemSizeBytes == 1024u * 1024u + 128u * 1024u && g_EpiSocSm8250.CcuCount == 3u &&
          g_EpiSocSm8250.HighestBankBit == 16u && strcmp(g_EpiSocSm8250.SqeFwName, "a650_sqe.fw") == 0);
    CHECK(g_EpiSocSm8350.ChipId == 0x06060001u && g_EpiSocSm8350.GpuId == 660u &&
          g_EpiSocSm8350.GmemSizeBytes == 1024u * 1024u + 512u * 1024u && g_EpiSocSm8350.CcuCount == 3u &&
          g_EpiSocSm8350.HighestBankBit == 16u && strcmp(g_EpiSocSm8350.SqeFwName, "a660_sqe.fw") == 0);
    CHECK(g_EpiSocSc8280xp.ChipId == 0x06090000u && g_EpiSocSc8280xp.GpuId == 690u &&
          g_EpiSocSc8280xp.GmemSizeBytes == 4u * 1024u * 1024u && g_EpiSocSc8280xp.CcuCount == 8u &&
          g_EpiSocSc8280xp.HighestBankBit == 16u && strcmp(g_EpiSocSc8280xp.ZapFwName, "a690_zap.mbn") == 0);
    CHECK(g_EpiSocSm8450.ChipId == 0x07030001u && g_EpiSocSm8450.GpuId == 730u &&
          g_EpiSocSm8450.GmemSizeBytes == 2u * 1024u * 1024u && g_EpiSocSm8450.CcuCount == 4u &&
          g_EpiSocSm8450.VaBits == 48u && strcmp(g_EpiSocSm8450.GmuFwName, "gmu_gen70000.bin") == 0);
    CHECK(g_EpiSocSm8550.ChipId == 0x43050A01u && g_EpiSocSm8550.GpuId == 740u &&
          g_EpiSocSm8550.GmemSizeBytes == 3u * 1024u * 1024u && g_EpiSocSm8550.CcuCount == 6u &&
          g_EpiSocSm8550.VaBits == 48u && strcmp(g_EpiSocSm8550.SqeFwName, "gen70200_sqe.fw") == 0);
    CHECK(g_EpiSocSm8650.ChipId == 0x43051401u && g_EpiSocSm8650.GpuId == 750u &&
          g_EpiSocSm8650.GmemSizeBytes == 3u * 1024u * 1024u && g_EpiSocSm8650.CcuCount == 6u &&
          g_EpiSocSm8650.VaBits == 48u && strcmp(g_EpiSocSm8650.SqeFwName, "gen70900_sqe.fw") == 0);
    CHECK(g_EpiSocX1e80100.ChipId == 0x43050C01u && g_EpiSocX1e80100.GpuId == 740u &&
          g_EpiSocX1e80100.GmemSizeBytes == 3u * 1024u * 1024u && g_EpiSocX1e80100.CcuCount == 6u &&
          g_EpiSocX1e80100.VaBits == 48u && strcmp(g_EpiSocX1e80100.SqeFwName, "gen70500_sqe.fw") == 0);
    CHECK(g_EpiSocSm8750.ChipId == 0x44050001u && g_EpiSocSm8750.GpuId == 830u &&
          g_EpiSocSm8750.GmemSizeBytes == 12u * 1024u * 1024u && g_EpiSocSm8750.CcuCount == 6u &&
          g_EpiSocSm8750.VaBits == 48u && strcmp(g_EpiSocSm8750.SqeFwName, "gen80000_sqe.fw") == 0);

    // HWID lookup table (all 10 SoCs + spacewar SUBSYS_IDP07325 + VEN/DEV + case-insensitive)
    struct HwidCase { const char* hwid; const EPI_SOC_PROFILE* expected; };
    static const HwidCase kHwidCases[] = {
        { "ACPI\\AKAT0001",                           &g_EpiSocSm7325 },
        { "acpi\\akat0001",                           &g_EpiSocSm7325 },
        { "ACPI\\VEN_AKAT&DEV_0001",                  &g_EpiSocSm7325 },
        { "ACPI\\VEN_QCOM&DEV_0A36&SUBSYS_IDP07325",  &g_EpiSocSm7325 },
        { "ACPI\\AKAT8150",                           &g_EpiSocSm8150 },
        { "ACPI\\VEN_AKAT&DEV_8150",                  &g_EpiSocSm8150 },
        { "ACPI\\AKAT8250",                           &g_EpiSocSm8250 },
        { "ACPI\\AKAT8350",                           &g_EpiSocSm8350 },
        { "ACPI\\AKAT8280",                           &g_EpiSocSc8280xp },
        { "ACPI\\AKAT8450",                           &g_EpiSocSm8450 },
        { "ACPI\\AKAT8550",                           &g_EpiSocSm8550 },
        { "ACPI\\AKAT8650",                           &g_EpiSocSm8650 },
        { "ACPI\\AKAT0X1E",                           &g_EpiSocX1e80100 },
        { "ACPI\\VEN_AKAT&DEV_0X1E",                  &g_EpiSocX1e80100 },
        { "ACPI\\AKAT8750",                           &g_EpiSocSm8750 },
        { "ACPI\\QCOM0A36",                           nullptr },
        { "",                                         nullptr },
        { nullptr,                                    nullptr },
    };
    for (const auto& tc : kHwidCases)
    {
        CHECK(EpiFindSocProfileByHwid(tc.hwid) == tc.expected);
    }
}

static void TestPanelProfiles()
{
    CHECK(EPI_PANEL_PROFILE_COUNT == 2u);
    CHECK(EpiDefaultPanelProfile() == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiFindPanelProfile(EPI_PANEL_SPACEWAR_RM692E5) == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiFindPanelProfile(EPI_PANEL_GENERIC_GOP) == &g_EpiPanelGenericGop);
    CHECK(EpiValidatePanelProfile(&g_EpiPanelSpacewarRm692e5) == 1);
    CHECK(EpiValidatePanelProfile(&g_EpiPanelGenericGop) == 1);

    // Name lookups (exact + aliases + negative)
    CHECK(EpiFindPanelProfileByName("spacewar-rm692e5") == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiFindPanelProfileByName("SPACEWAR-RM692E5") == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiFindPanelProfileByName("spacewar") == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiFindPanelProfileByName("generic-uefi-gop") == &g_EpiPanelGenericGop);
    CHECK(EpiFindPanelProfileByName("GENERIC-GOP") == &g_EpiPanelGenericGop);
    CHECK(EpiFindPanelProfileByName("gop") == &g_EpiPanelGenericGop);
    CHECK(EpiFindPanelProfileByName("unknown-panel") == nullptr);
    CHECK(EpiFindPanelProfileByName("") == nullptr);
    CHECK(EpiFindPanelProfileByName(nullptr) == nullptr);

    // HWID-to-panel Day-1 safety invariant: ONLY spacewar gets RM692E5; EVERY other HWID gets GenericGop!
    CHECK(EpiSelectPanelProfileForHwid("ACPI\\AKAT0001") == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiSelectPanelProfileForHwid("ACPI\\VEN_AKAT&DEV_0001") == &g_EpiPanelSpacewarRm692e5);
    CHECK(EpiSelectPanelProfileForHwid("ACPI\\VEN_QCOM&DEV_0A36&SUBSYS_IDP07325") == &g_EpiPanelSpacewarRm692e5);

    static const char* const kNonSpacewarHwids[] = {
        "ACPI\\AKAT8150", "ACPI\\AKAT8250", "ACPI\\AKAT8350", "ACPI\\AKAT8280",
        "ACPI\\AKAT8450", "ACPI\\AKAT8550", "ACPI\\AKAT8650", "ACPI\\AKAT0X1E",
        "ACPI\\AKAT8750", "ACPI\\QCOM9999", "", nullptr
    };
    for (const char* hwid : kNonSpacewarHwids)
    {
        const EPI_PANEL_PROFILE* p = EpiSelectPanelProfileForHwid(hwid);
        CHECK(p == &g_EpiPanelGenericGop);
        CHECK(p->SupportsDcs == 0u);
        CHECK(p->SupportsBrightness == 0u);
        CHECK(p->SupportsPanelPower == 0u);
        CHECK(p->SupportsDynamicRefresh == 0u);
        CHECK(p->SupportsDsiBoost == 0u);
    }

    // Spacewar Visionox RM692E5 invariants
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

    // Generic UEFI GOP fallback safety invariants
    const EPI_PANEL_PROFILE* gop = &g_EpiPanelGenericGop;
    CHECK(gop->PanelId == EPI_PANEL_GENERIC_GOP);
    CHECK(IsNonEmpty(gop->Name));
    CHECK(gop->PanelMode == EPI_PANEL_MODE_GOP_ONLY);
    CHECK(gop->RefreshMask == 1u && gop->DefaultRefreshHz == 60u);
    CHECK(gop->ResetGpio == EPI_PANEL_GPIO_NONE);
    CHECK(gop->DsiBaseLinkKhz == 0u && gop->DsiBoostLinkKhz == 0u && gop->DsiLanes == 0u);
    CHECK(gop->UseUefiGopFallback == 1u);
    CHECK(gop->SupportsMdpVig0Scanout == 1u);
}

static void TestAcpiDsdParserValid()
{
    // 1. Flat Windows acpi.sys V1 layout with multiple UUIDs (unrelated UUID first, then Device Properties UUID)
    //    exercising all 11 supported epinephrine,* keys, mixed u32/u64 ints, unknown key, and wrong-type key.
    auto unrelatedPkg = EncodeAcpiPackage({ EncodeAcpiPairU32("vendor,ignored", 42u) });
    auto devPropsPkg = EncodeAcpiPackage({
        EncodeAcpiPairStr("vendor,unknown-key", "skip-me"),
        EncodeAcpiPairStr("epinephrine,gmem-bytes", "wrong-type-ignored"),
        EncodeAcpiPairStr("epinephrine,soc-name", "SM8550"),
        EncodeAcpiPairU32("epinephrine,chip-id", 0x43050A01u),
        EncodeAcpiPairU32("epinephrine,gpu-id", 740u),
        EncodeAcpiPairU32("epinephrine,gmem-bytes", 3u * 1024u * 1024u),
        EncodeAcpiPairU32("epinephrine,va-bits", 48u),
        EncodeAcpiPairU32("epinephrine,max-freq-hz", 680000000u),
        EncodeAcpiPairU64("epinephrine,gpu-base", 0x03D00000ULL),
        EncodeAcpiPairU64("epinephrine,gmu-base", 0x03D6A000ULL),
        EncodeAcpiPairU32("epinephrine,gpu-cc-base", 0x03D90000u),  // 32-bit int accepted for u64 base
        EncodeAcpiPairU64("epinephrine,smmu-base", 0x0000000103DA0000ULL), // >4GiB u64 test
        EncodeAcpiPairStr("epinephrine,panel-name", "generic-uefi-gop"),
    });

    auto buf = BuildAcpiEvalOut({
        EncodeAcpiBuffer(kOtherVendorUuid, 16u),
        unrelatedPkg,
        EncodeAcpiBuffer(kDsdDevPropsUuid, 16u),
        devPropsPkg,
    });

    EPI_DSD_PROPERTIES props = {};
    CHECK(EpiParseAcpiDsdProperties(buf.data(), buf.size(), &props) == 1);
    const unsigned int all11 = EPI_DSD_PROP_SOC_NAME | EPI_DSD_PROP_CHIP_ID | EPI_DSD_PROP_GPU_ID |
                               EPI_DSD_PROP_GMEM_BYTES | EPI_DSD_PROP_VA_BITS | EPI_DSD_PROP_MAX_FREQ_HZ |
                               EPI_DSD_PROP_GPU_BASE | EPI_DSD_PROP_GMU_BASE | EPI_DSD_PROP_GPU_CC_BASE |
                               EPI_DSD_PROP_SMMU_BASE | EPI_DSD_PROP_PANEL_NAME;
    CHECK(props.PresentMask == all11);
    CHECK(strcmp(props.SocName, "SM8550") == 0);
    CHECK(props.ChipId == 0x43050A01u);
    CHECK(props.GpuId == 740u);
    CHECK(props.GmemBytes == 3u * 1024u * 1024u);
    CHECK(props.VaBits == 48u);
    CHECK(props.MaxFreqHz == 680000000u);
    CHECK(props.GpuBase == 0x03D00000ULL);
    CHECK(props.GmuBase == 0x03D6A000ULL);
    CHECK(props.GpuCcBase == 0x03D90000ULL);
    CHECK(props.SmmuBase == 0x0000000103DA0000ULL);
    CHECK(strcmp(props.PanelName, "generic-uefi-gop") == 0);

    // 2. Single outer-PACKAGE-wrapped _DSD buffer + non-NUL-terminated string
    auto wrappedInner = EncodeAcpiPackage({
        EncodeAcpiBuffer(kDsdDevPropsUuid, 16u),
        EncodeAcpiPackage({
            EncodeAcpiPairStr("EPINEPHRINE,SOC-NAME", "X1E80100", /*includeValNul=*/false),
            EncodeAcpiPairU32("epinephrine,va-bits", 44u),
        }),
    });
    auto wrappedBuf = BuildAcpiEvalOut({ wrappedInner });
    EPI_DSD_PROPERTIES wrappedProps = {};
    CHECK(EpiParseAcpiDsdProperties(wrappedBuf.data(), wrappedBuf.size(), &wrappedProps) == 1);
    CHECK(wrappedProps.PresentMask == (EPI_DSD_PROP_SOC_NAME | EPI_DSD_PROP_VA_BITS));
    CHECK(strcmp(wrappedProps.SocName, "X1E80100") == 0);
    CHECK(wrappedProps.VaBits == 44u);
}

static void TestAcpiDsdParserMalformedAndFuzz()
{
    EPI_DSD_PROPERTIES props = {};

    // NULL / tiny / bad signature / bad length / forged count
    CHECK(EpiParseAcpiDsdProperties(nullptr, 0u, &props) == 0);
    CHECK(EpiParseAcpiDsdProperties(nullptr, 64u, &props) == 0);
    uint8_t tiny[11] = {};
    CHECK(EpiParseAcpiDsdProperties(tiny, sizeof(tiny), &props) == 0);

    std::vector<uint8_t> badSig(32, 0u);
    CHECK(EpiParseAcpiDsdProperties(badSig.data(), badSig.size(), &props) == 0);

    std::vector<uint8_t> badLen;
    AppendLe32(badLen, EPI_ACPI_EVAL_OUT_SIG);
    AppendLe32(badLen, 9999u); // > BufSize
    AppendLe32(badLen, 2u);
    CHECK(EpiParseAcpiDsdProperties(badLen.data(), badLen.size(), &props) == 0);

    std::vector<uint8_t> forgedCount;
    AppendLe32(forgedCount, EPI_ACPI_EVAL_OUT_SIG);
    AppendLe32(forgedCount, 32u);
    AppendLe32(forgedCount, 0xFFFFFFFFu);
    forgedCount.resize(32u, 0u);
    CHECK(EpiParseAcpiDsdProperties(forgedCount.data(), forgedCount.size(), &props) == 0);

    // Wrong UUID only -> returns 0 and empty PresentMask
    auto wrongUuidBuf = BuildAcpiEvalOut({
        EncodeAcpiBuffer(kOtherVendorUuid, 16u),
        EncodeAcpiPackage({ EncodeAcpiPairStr("epinephrine,soc-name", "SM8250") }),
    });
    CHECK(EpiParseAcpiDsdProperties(wrongUuidBuf.data(), wrongUuidBuf.size(), &props) == 0);
    CHECK(props.PresentMask == 0u);

    // Odd element count (UUID without matching package) -> fail-closed
    auto oddBuf = BuildAcpiEvalOut({ EncodeAcpiBuffer(kDsdDevPropsUuid, 16u) });
    CHECK(EpiParseAcpiDsdProperties(oddBuf.data(), oddBuf.size(), &props) == 0);

    // Valid baseline buffer: test EVERY single truncated prefix length [0 .. size-1]!
    auto validBuf = BuildAcpiEvalOut({
        EncodeAcpiBuffer(kDsdDevPropsUuid, 16u),
        EncodeAcpiPackage({
            EncodeAcpiPairStr("epinephrine,soc-name", "SM8650"),
            EncodeAcpiPairU32("epinephrine,gmem-bytes", 3u * 1024u * 1024u),
            EncodeAcpiPairU64("epinephrine,gpu-base", 0x03D00000ULL),
        }),
    });
    CHECK(EpiParseAcpiDsdProperties(validBuf.data(), validBuf.size(), &props) == 1);
    for (size_t truncLen = 0u; truncLen < validBuf.size(); ++truncLen)
    {
        EPI_DSD_PROPERTIES t = {};
        CHECK(EpiParseAcpiDsdProperties(validBuf.data(), truncLen, &t) == 0);
        CHECK(t.PresentMask == 0u);
    }

    // Crafted inner DataLength overflow (0xFFFF inside nested property package)
    auto overflowBuf = validBuf;
    // Corrupt DataLength field of the second top-level argument (the properties package)
    const size_t pkgHeaderOff = 12u + (4u + 16u);
    overflowBuf[pkgHeaderOff + 2u] = 0xFFu;
    overflowBuf[pkgHeaderOff + 3u] = 0xFFu;
    CHECK(EpiParseAcpiDsdProperties(overflowBuf.data(), overflowBuf.size(), &props) == 0);
    CHECK(props.PresentMask == 0u);

    // Deterministic fuzz sweep over single-byte and multi-byte mutations of validBuf (never crashes, always NUL-terminated)
    uint32_t rng = 0x13579BDFu;
    for (unsigned int iter = 0u; iter < 512u; ++iter)
    {
        std::vector<uint8_t> fuzz = validBuf;
        for (unsigned int mut = 0u; mut < 3u; ++mut)
        {
            rng = rng * 1664525u + 1013904223u;
            const size_t idx = rng % fuzz.size();
            rng = rng * 1664525u + 1013904223u;
            fuzz[idx] = static_cast<uint8_t>(rng >> 24);
        }
        EPI_DSD_PROPERTIES fprops = {};
        (void)EpiParseAcpiDsdProperties(fuzz.data(), fuzz.size(), &fprops);
        CHECK(fprops.SocName[sizeof(fprops.SocName) - 1u] == '\0');
        CHECK(fprops.PanelName[sizeof(fprops.PanelName) - 1u] == '\0');
    }
}

static void TestProfileResolutionAndPrecedence()
{
    // 1. Default (empty/NULL HWID) -> SM7325 + SpacewarRm692e5 (100% spacewar parity)
    EPI_ACTIVE_PROFILES act = {};
    EpiResolveRuntimeProfiles(nullptr, nullptr, nullptr, &act);
    CHECK(act.Initialized == 1u && act.ValidationFallback == 0u);
    CHECK(act.Soc.SocId == EPI_SOC_SM7325 && act.SocSource == EPI_PROFILE_SRC_DEFAULT);
    CHECK(act.Panel.PanelId == EPI_PANEL_SPACEWAR_RM692E5 && act.PanelSource == EPI_PROFILE_SRC_DEFAULT);
    CHECK(EpiActiveSocProfile(&act)->ChipId == 0x06030500u);
    CHECK(EpiActivePanelProfile(&act)->ResetGpio == 44u);

    // 2. spacewar HWID (AKAT0001 / SUBSYS_IDP07325) -> SM7325 + SpacewarRm692e5
    EpiResolveRuntimeProfiles("ACPI\\AKAT0001", nullptr, nullptr, &act);
    CHECK(act.Soc.SocId == EPI_SOC_SM7325 && act.SocSource == EPI_PROFILE_SRC_HARDWARE_ID);
    CHECK(act.Panel.PanelId == EPI_PANEL_SPACEWAR_RM692E5 && act.PanelSource == EPI_PROFILE_SRC_HARDWARE_ID);

    EpiResolveRuntimeProfiles("ACPI\\VEN_QCOM&DEV_0A36&SUBSYS_IDP07325", nullptr, nullptr, &act);
    CHECK(act.Soc.SocId == EPI_SOC_SM7325 && act.SocSource == EPI_PROFILE_SRC_HARDWARE_ID);
    CHECK(act.Panel.PanelId == EPI_PANEL_SPACEWAR_RM692E5 && act.PanelSource == EPI_PROFILE_SRC_HARDWARE_ID);

    // 3. All non-spacewar HWIDs -> matched SoC + GenericGop (safe Day-1 boot!)
    struct MultiHwidExpect { const char* hwid; EPI_SOC_ID socId; };
    static const MultiHwidExpect kMulti[] = {
        { "ACPI\\AKAT8150", EPI_SOC_SM8150 },
        { "ACPI\\AKAT8250", EPI_SOC_SM8250 },
        { "ACPI\\AKAT8350", EPI_SOC_SM8350 },
        { "ACPI\\AKAT8280", EPI_SOC_SC8280XP },
        { "ACPI\\AKAT8450", EPI_SOC_SM8450 },
        { "ACPI\\AKAT8550", EPI_SOC_SM8550 },
        { "ACPI\\AKAT8650", EPI_SOC_SM8650 },
        { "ACPI\\AKAT0X1E", EPI_SOC_X1E80100 },
        { "ACPI\\AKAT8750", EPI_SOC_SM8750 },
    };
    for (const auto& m : kMulti)
    {
        EpiResolveRuntimeProfiles(m.hwid, nullptr, nullptr, &act);
        CHECK(act.Soc.SocId == static_cast<unsigned int>(m.socId));
        CHECK(act.SocSource == EPI_PROFILE_SRC_HARDWARE_ID);
        CHECK(act.Panel.PanelId == EPI_PANEL_GENERIC_GOP);
        CHECK(act.PanelSource == EPI_PROFILE_SRC_HARDWARE_ID);
        CHECK(act.Panel.SupportsDcs == 0u && act.Panel.SupportsBrightness == 0u);
        CHECK(act.ValidationFallback == 0u);
    }

    // 4. Unknown non-empty HWID -> default SoC + safe GenericGop (NEVER spacewar DCS!)
    EpiResolveRuntimeProfiles("ACPI\\QCOM9999", nullptr, nullptr, &act);
    CHECK(act.Soc.SocId == EPI_SOC_SM7325 && act.SocSource == EPI_PROFILE_SRC_DEFAULT);
    CHECK(act.Panel.PanelId == EPI_PANEL_GENERIC_GOP && act.PanelSource == EPI_PROFILE_SRC_DEFAULT);

    // 5. ACPI _DSD overrides HWID + safe clamping of out-of-range values
    EPI_DSD_PROPERTIES dsd = {};
    dsd.PresentMask = EPI_DSD_PROP_SOC_NAME | EPI_DSD_PROP_VA_BITS | EPI_DSD_PROP_GMEM_BYTES |
                      EPI_DSD_PROP_MAX_FREQ_HZ | EPI_DSD_PROP_GPU_BASE | EPI_DSD_PROP_SMMU_BASE;
    strncpy_s(dsd.SocName, sizeof(dsd.SocName), "SM8450", _TRUNCATE);
    dsd.VaBits = 64u;                   // clamped to 48
    dsd.GmemBytes = 0x05001234u;        // > 16 MiB & unaligned -> clamped to 16 MiB
    dsd.MaxFreqHz = 3500000000u;        // > 2 GHz -> clamped to 2 GHz
    dsd.GpuBase = 0x03D00123ULL;        // unaligned -> rejected (keeps SM8450 0x03D00000)
    dsd.SmmuBase = 0x03DB0000ULL;       // valid page-aligned -> accepted!

    EpiResolveRuntimeProfiles("ACPI\\AKAT8250", &dsd, nullptr, &act);
    CHECK(act.Soc.SocId == EPI_SOC_SM8450 && act.SocSource == EPI_PROFILE_SRC_ACPI_DSD);
    CHECK(act.Soc.VaBits == 48u);
    CHECK(act.Soc.GmemSizeBytes == 16u * 1024u * 1024u);
    CHECK(act.Soc.MaxFreqHz == 2000000000u);
    CHECK(act.Soc.GpuBase == 0x03D00000ULL);
    CHECK(act.Soc.GpuSmmuBase == 0x03DB0000ULL);
    CHECK((act.DsdAppliedMask & EPI_DSD_PROP_GPU_BASE) == 0u);
    CHECK((act.DsdAppliedMask & EPI_DSD_PROP_SMMU_BASE) != 0u);

    // Lower-bound clamping check (va-bits 16 -> 32, gmem 4 KiB -> 64 KiB, unaligned 0x12345 -> 64 KiB, freq -> 100 MHz)
    EPI_DSD_PROPERTIES dsdLo = {};
    dsdLo.PresentMask = EPI_DSD_PROP_VA_BITS | EPI_DSD_PROP_GMEM_BYTES | EPI_DSD_PROP_MAX_FREQ_HZ;
    dsdLo.VaBits = 16u;
    dsdLo.GmemBytes = 4096u;
    dsdLo.MaxFreqHz = 1000u;
    EpiResolveRuntimeProfiles("ACPI\\AKAT8250", &dsdLo, nullptr, &act);
    CHECK(act.Soc.VaBits == 32u);
    CHECK(act.Soc.GmemSizeBytes == 64u * 1024u);
    CHECK(act.Soc.MaxFreqHz == 100000000u);

    dsdLo.GmemBytes = 0x12345u; // non-64KiB aligned -> rounds down to 64 KiB
    EpiResolveRuntimeProfiles("ACPI\\AKAT8250", &dsdLo, nullptr, &act);
    CHECK(act.Soc.GmemSizeBytes == 64u * 1024u);

    // 6. Precedence: Registry > ACPI _DSD > PnP HWID > Default
    EPI_PROFILE_OVERRIDE regOv = { "SC8280XP", "generic-uefi-gop" };
    EpiResolveRuntimeProfiles("ACPI\\AKAT0001", &dsd, &regOv, &act);
    CHECK(act.Soc.SocId == EPI_SOC_SC8280XP);
    CHECK(act.SocSource == EPI_PROFILE_SRC_REGISTRY_OVERRIDE);
    CHECK(act.Soc.GmemSizeBytes == 4u * 1024u * 1024u); // clean SC8280XP profile, not polluted by _DSD
    CHECK(act.Panel.PanelId == EPI_PANEL_GENERIC_GOP);
    CHECK(act.PanelSource == EPI_PROFILE_SRC_REGISTRY_OVERRIDE);

    // Partial registry override: only PanelOverride set -> SoC stays from _DSD!
    EPI_PROFILE_OVERRIDE regPanelOnly = { nullptr, "spacewar-rm692e5" };
    EpiResolveRuntimeProfiles("ACPI\\AKAT8250", &dsd, &regPanelOnly, &act);
    CHECK(act.Soc.SocId == EPI_SOC_SM8450 && act.SocSource == EPI_PROFILE_SRC_ACPI_DSD);
    CHECK(act.Panel.PanelId == EPI_PANEL_SPACEWAR_RM692E5 && act.PanelSource == EPI_PROFILE_SRC_REGISTRY_OVERRIDE);

    // 7. Fail-closed runtime corruption check
    EpiResolveRuntimeProfiles("ACPI\\AKAT8550", nullptr, nullptr, &act);
    act.Soc.GmemSizeBytes = 0u; // simulate corruption
    CHECK(EpiValidateAndRepairProfiles(&act) == 0);
    CHECK(act.ValidationFallback == 1u);
    CHECK(act.Soc.SocId == EPI_SOC_SM7325 && act.SocSource == EPI_PROFILE_SRC_DEFAULT);

    // Corrupt OPP monotonicity
    EpiResolveRuntimeProfiles("ACPI\\AKAT8550", nullptr, nullptr, &act);
    act.Soc.Opps[1].FreqHz = act.Soc.Opps[0].FreqHz;
    CHECK(EpiValidateAndRepairProfiles(&act) == 0);
    CHECK(act.ValidationFallback == 1u);
    CHECK(act.Soc.SocId == EPI_SOC_SM7325);

    // Corrupt GOP panel with illegal SupportsDcs=1
    EpiResolveRuntimeProfiles("ACPI\\AKAT8550", nullptr, nullptr, &act);
    act.Panel.SupportsDcs = 1u;
    CHECK(EpiValidateAndRepairProfiles(&act) == 0);
    CHECK(act.Panel.PanelId == EPI_PANEL_GENERIC_GOP && act.Panel.SupportsDcs == 0u);
}

static void TestEscapeGpuInfoAbi()
{
    CHECK(kEscapePanelHbm == 3u);
    CHECK(kEscapeQueryGpuInfo == 4u);

    // Default spacewar SM7325 handshake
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

    // Dynamically resolved X1E80100 handshake parity check
    EPI_ACTIVE_PROFILES x1e = {};
    EpiResolveRuntimeProfiles("ACPI\\AKAT0X1E", nullptr, nullptr, &x1e);
    KmdEscapeGpuInfoMirror kmdX = {};
    kmdX.Magic = kEscapeMagic;
    kmdX.Op = kEscapeQueryGpuInfo;
    kmdX.StructVersion = kEscapeGpuInfoVersion;
    kmdX.StructBytes = static_cast<uint32_t>(sizeof(kmdX));
    kmdX.ChipId = x1e.Soc.ChipId;
    kmdX.GpuId = x1e.Soc.GpuId;
    kmdX.GmemSizeBytes = x1e.Soc.GmemSizeBytes;
    kmdX.CcuCount = x1e.Soc.CcuCount;
    kmdX.GmemBase = x1e.Soc.GmemBase;
    kmdX.VaBits = x1e.Soc.VaBits;
    kmdX.MaxFreqHz = x1e.Soc.MaxFreqHz;
    kmdX.Features = x1e.Soc.Features;
    kmdX.SocId = x1e.Soc.SocId;
    kmdX.PanelId = x1e.Panel.PanelId;
    strncpy_s(kmdX.AdapterName, sizeof(kmdX.AdapterName), x1e.Soc.AdapterDesc, _TRUNCATE);

    memcpy(&tu, &kmdX, sizeof(tu));
    CHECK(tu.chip_id == 0x43050C01u && tu.gpu_id == 740u);
    CHECK(tu.gmem_size_bytes == 3u * 1024u * 1024u && tu.va_bits == 48u);
    CHECK(tu.soc_id == EPI_SOC_X1E80100 && tu.panel_id == EPI_PANEL_GENERIC_GOP);
    CHECK(strcmp(tu.adapter_name, "Epinephrine Adreno X1-85") == 0);
}

static void TestTsensReader()
{
    // 1. 12-bit signed sign-extension edge cases
    CHECK(EpiTsensSignExtend12(0x000u) == 0);
    CHECK(EpiTsensSignExtend12(0x190u) == 400);      // +40.0 C
    CHECK(EpiTsensSignExtend12(0x7FFu) == 2047);     // max positive 12-bit
    CHECK(EpiTsensSignExtend12(0xFFFu) == -1);       // -0.1 C
    CHECK(EpiTsensSignExtend12(0xE70u) == -400);     // -40.0 C
    CHECK(EpiTsensSignExtend12(0x800u) == -2048);    // min negative 12-bit
    CHECK(EpiTsensSignExtend12(EPI_TSENS_STATUS_VALID | 0x000001C2u) == 450); // upper bits masked

    struct FakeTsensIo
    {
        unsigned int srotCtrl = 0u;
        unsigned int tmTrdy = 0u;
        unsigned int statusSeq[16][4] = {};
        mutable unsigned int statusReads[16] = {};
        mutable unsigned int srotReads = 0u;
        mutable unsigned int trdyReads = 0u;

        unsigned int ReadSrot(unsigned int offset) const
        {
            ++srotReads;
            return (offset == EPI_TSENS_SROT_CTRL) ? srotCtrl : 0xFFFFFFFFu;
        }
        unsigned int ReadTm(unsigned int offset) const
        {
            if (offset == EPI_TSENS_TM_TRDY)
            {
                ++trdyReads;
                return tmTrdy;
            }
            if (offset >= EPI_TSENS_TM_STATUS && ((offset - EPI_TSENS_TM_STATUS) & 3u) == 0u)
            {
                const unsigned int ch = (offset - EPI_TSENS_TM_STATUS) / 4u;
                if (ch < 16u)
                {
                    const unsigned int idx = statusReads[ch] < 3u ? statusReads[ch] : 3u;
                    ++statusReads[ch];
                    return statusSeq[ch][idx];
                }
            }
            return 0xFFFFFFFFu;
        }
    };

    const unsigned int kCtrlAll12 = 1u | (((1u << 12u) - 1u) << 3u);
    const unsigned int kTrdyReady = 8u;
    const unsigned int kMaskGpu = g_EpiSocSm7325.TsensSensorMask; // 0x06 (ch1 | ch2)

    // 2. Dual-channel max (ch2 > ch1) + unmasked channel ch0 ignored even if hotter
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = kTrdyReady;
        io.statusSeq[0][0] = EPI_TSENS_STATUS_VALID | 900u; // ch0 not in mask -> ignored
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | 425u; // 42.5 C
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | 468u; // 46.8 C
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 468u);
        CHECK(io.statusReads[0] == 0u && io.statusReads[1] == 1u && io.statusReads[2] == 1u);
    }

    // 3. Dual-channel max (ch1 > ch2)
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = kTrdyReady;
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | 512u; // 51.2 C
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | 480u; // 48.0 C
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 512u);
    }

    // 4. Single valid channel: ch2 disabled in SROT_CTRL, ch1 valid
    {
        FakeTsensIo io;
        io.srotCtrl = 1u | (1u << (3u + 1u)); // only ch1 enabled
        io.tmTrdy = kTrdyReady;
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | 395u;
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | 700u; // disabled in ctrl -> skipped
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 395u);
        CHECK(io.statusReads[1] == 1u && io.statusReads[2] == 0u);
    }

    // 5. Single valid channel: ch1 returns 0xFFFFFFFF (bus error), ch2 valid
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = kTrdyReady;
        io.statusSeq[1][0] = 0xFFFFFFFFu;
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | 440u;
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 440u);
    }

    // 6. Retry on valid bit: ch1 becomes valid on 3rd read; ch2 never becomes valid in 3 reads
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = kTrdyReady;
        io.statusSeq[1][0] = 410u;                          // bit 21 clear
        io.statusSeq[1][1] = 410u;                          // bit 21 clear
        io.statusSeq[1][2] = EPI_TSENS_STATUS_VALID | 435u; // valid on 3rd read
        io.statusSeq[2][0] = 600u;
        io.statusSeq[2][1] = 600u;
        io.statusSeq[2][2] = 600u;                          // still invalid after 3 reads
        io.statusSeq[2][3] = EPI_TSENS_STATUS_VALID | 600u; // 4th read must never happen
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 435u);
        CHECK(io.statusReads[1] == 3u && io.statusReads[2] == 3u);
    }

    // 7. SROT_CTRL == 0xFFFFFFFF / disabled (bit 0 == 0) / TRDY not ready (bit 3 == 0) / TRDY == 0xFFFFFFFF
    {
        FakeTsensIo io;
        io.srotCtrl = 0xFFFFFFFFu;
        io.tmTrdy = kTrdyReady;
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | 450u;
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 0u);
        CHECK(io.statusReads[1] == 0u);
    }
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12 & ~1u; // controller disabled
        io.tmTrdy = kTrdyReady;
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | 450u;
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 0u);
        CHECK(io.statusReads[1] == 0u);
    }
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = 0u; // not ready
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | 450u;
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 0u);
        CHECK(io.statusReads[1] == 0u);
    }
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = 0xFFFFFFFFu;
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | 450u;
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 0u);
        CHECK(io.statusReads[1] == 0u);
    }

    // 8. Negative temperatures clamp to 0; negative + positive picks positive
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = kTrdyReady;
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | (static_cast<unsigned int>(-50) & 0xFFFu);  // -5.0 C
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | (static_cast<unsigned int>(-100) & 0xFFFu); // -10.0 C
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 0u);

        io.statusReads[1] = io.statusReads[2] = 0u;
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | 0u; // 0.0 C
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 0u);

        io.statusReads[1] = io.statusReads[2] = 0u;
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | 15u; // +1.5 C
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 15u);
    }

    // 9. Out-of-range rejection (< minDeciC or > maxDeciC) + boundary acceptance
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = kTrdyReady;
        io.statusSeq[1][0] = EPI_TSENS_STATUS_VALID | (static_cast<unsigned int>(-401) & 0xFFFu); // < -400
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | 1301u;                                      // > 1300
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 0u);

        io.statusReads[1] = io.statusReads[2] = 0u;
        io.statusSeq[2][0] = EPI_TSENS_STATUS_VALID | 1300u; // exact upper bound
        CHECK(EpiTsensReadMaxDeciC(io, 12u, kMaskGpu, -400, 1300) == 1300u);
    }

    // 10. Zero sensorCount or zero sensorMask never touches MMIO
    {
        FakeTsensIo io;
        io.srotCtrl = kCtrlAll12;
        io.tmTrdy = kTrdyReady;
        CHECK(EpiTsensReadMaxDeciC(io, 0u, kMaskGpu, -400, 1300) == 0u);
        CHECK(EpiTsensReadMaxDeciC(io, 12u, 0u, -400, 1300) == 0u);
        CHECK(io.srotReads == 0u && io.trdyReads == 0u);
    }
}

int main()
{
    TestSm7325GroundTruth();
    TestAllSocProfiles();
    TestPanelProfiles();
    TestAcpiDsdParserValid();
    TestAcpiDsdParserMalformedAndFuzz();
    TestProfileResolutionAndPrecedence();
    TestEscapeGpuInfoAbi();
    TestTsensReader();
    printf("profile_test: %d checks, %d failures\n", g_Checks, g_Fails);
    return g_Fails ? 1 : 0;
}
