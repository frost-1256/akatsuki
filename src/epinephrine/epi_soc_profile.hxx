// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Declarative SoC / GPU hardware profile table (Milestone E / M6).
// Pure C/C++ POD header: no kernel or WDK headers, zero floating-point, host-test-safe.
//
// SM7325 (Adreno 642L / A635) values match the live-verified spacewar hardware constants in
// epi_gmu.cxx, epi_gpu.cxx, epi_smmu.cxx, epi_zap.cxx, epi_hw.hxx, and wddm/adapter.inc.
// Reference profiles for SM8250 / SM8350 / SM8450 / SM8550 carry ReferenceOnly = 1 and
// public Linux mainline a6xx_gpu.c / freedreno_devices.py constants ([UNVERIFIED ON LIVE HW]).
#pragma once
#include <stddef.h>

// SoC identifiers exported via EPI_ESCAPE_GPU_INFO.SocId.
enum EPI_SOC_ID
{
    EPI_SOC_UNKNOWN = 0u,
    EPI_SOC_SM7325  = 1u,   // Qualcomm SM7325 (Kodiak)  - Adreno 642L / A635 [LIVE-VERIFIED on spacewar]
    EPI_SOC_SM8250  = 2u,   // Qualcomm SM8250 (Kona)    - Adreno 650         [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8350  = 3u,   // Qualcomm SM8350 (Lahaina) - Adreno 660         [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8450  = 4u,   // Qualcomm SM8450 (Waipio)  - Adreno 730         [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8550  = 5u,   // Qualcomm SM8550 (Kalama)  - Adreno 740         [UNVERIFIED ON LIVE HW]
};

// Capability bitmask exported via EPI_ESCAPE_GPU_INFO.Features.
#define EPI_GPU_FEAT_GPUMMU       (1u << 0)   // WDDM 2.x per-process SMMU GpuMmu
#define EPI_GPU_FEAT_SPARSE_VMA   (1u << 1)   // Sparse virtual address binding / map-zero
#define EPI_GPU_FEAT_PM4_IB1      (1u << 2)   // Protected user-mode PM4 IB1 submission (W-5a)
#define EPI_GPU_FEAT_IRQ_FENCE    (1u << 3)   // Hardware IRQ-driven fence completion (W-3b-2)
#define EPI_GPU_FEAT_GX_DVFS      (1u << 4)   // Runtime HFI GX OPP scaling
#define EPI_GPU_FEAT_WARM_RESTART (1u << 5)   // Live GPU warm restart / TDR recovery (W-7a)

#define EPI_SOC_MAX_OPPS 8u

struct EPI_SOC_OPP
{
    unsigned int FreqHz;    // GPU GX clock frequency in Hz
    unsigned int GxVote;    // GMU HFI GX RPMh vote word (0 if placeholder/unverified)
    unsigned int BwVote;    // GMU HFI DDR bandwidth level index
};

struct EPI_SOC_PROFILE
{
    // Identity & Vulkan/Turnip geometry
    unsigned int       SocId;            // EPI_SOC_ID
    const char*        Name;             // Short SoC identifier (e.g. "SM7325")
    const char*        AdapterDesc;      // Human-readable adapter description
    unsigned int       ChipId;           // Freedreno chip_id (e.g. 0x06030500 for A642L)
    unsigned int       GpuId;            // Freedreno numeric gpu_id (e.g. 635)
    unsigned int       GmemSizeBytes;    // On-chip GMEM size in bytes
    unsigned long long GmemBase;         // On-chip GMEM base address
    unsigned int       CcuCount;         // Number of CCUs / SP clusters
    unsigned int       VaBits;           // Supported GPU virtual address width (36..48)
    unsigned int       MaxFreqHz;        // Maximum GX frequency in Hz
    unsigned int       HighestBankBit;   // UBWC highest_bank_bit (14..16)
    unsigned int       GmuChipId;        // Packed GMU chip ID written to GMU_GENERAL_7
    unsigned int       Features;         // EPI_GPU_FEAT_* bitmask
    unsigned char      ReferenceOnly;    // 0 = verified on live HW, 1 = reference only [UNVERIFIED ON LIVE HW]

    // MMIO bases & SMMU mapping
    unsigned long long GpuBase;          // Adreno GX/RBBM register base
    unsigned int       GpuSize;          // Adreno GX/RBBM aperture size
    unsigned long long GmuBase;          // GMU CX register window base
    unsigned int       GmuSize;          // GMU CX register window size
    unsigned long long GpuCcBase;        // GPU_CC clock controller base
    unsigned int       GpuCcSize;        // GPU_CC register aperture size
    unsigned int       RsccOffset;       // RSCC offset from GpuBase (GpuBase + RsccOffset)
    unsigned long long GpuSmmuBase;      // Adreno SMMU-500 register base
    unsigned int       GpuSmmuSize;      // Adreno SMMU register aperture size
    unsigned int       GpuSmmuCbIndex;   // Context bank index for GPU streams (CB0)

    // Firmware filenames & TrustZone PAS ID
    const char*        SqeFwName;        // CP SQE microcode filename
    const char*        GmuFwName;        // GMU CM3 firmware filename
    const char*        ZapFwName;        // TrustZone ZAP shader ELF/MBN filename
    unsigned int       ZapPasId;         // Qualcomm SCM PAS peripheral ID (13 = GPU)

    // Operating performance points (strictly increasing FreqHz)
    unsigned int       OppCount;
    EPI_SOC_OPP        Opps[EPI_SOC_MAX_OPPS];
};

// ---- SM7325 (Kodiak) / Adreno 642L (A635) - LIVE-PROVEN on Nothing Phone (1) "spacewar" ----
// Every constant below matches the live-verified values in:
//   epi_gmu.cxx (GPU 0x03D00000, RSCC 0x03DE0000, V_GMU_CHIPID 0x06035000)
//   epi_hw.hxx  (GPU_CC 0x03D90000 len 0x9000)
//   epi_smmu.cxx (SMMU 0x03DA0000 len 0x17000, CB0 GPU / CB1 GMU)
//   epi_gpu.cxx (a660_sqe.fw, a660_gmu.bin, a660_zap.elf)
//   epi_zap.cxx (PAS ID 13)
//   gmu/hfi.inc (OPPs: 315 MHz 0x00400201, 450 MHz 0x00800302, 550 MHz 0x00C00403)
//   epi_wddm.hxx (EPI_GPUVA_BITS 36)
//   tu_knl_epinephrine.cc (chip_id 0x06030500, gpu_id 635, GMEM 512 KiB @ 0x01000000, HBB 14)
static const EPI_SOC_PROFILE g_EpiSocSm7325 = {
    EPI_SOC_SM7325,
    "SM7325",
    "Epinephrine Adreno 642L",
    0x06030500u,
    635u,
    512u * 1024u,
    0x01000000ULL,
    2u,
    36u,
    550000000u,
    14u,
    0x06035000u,
    EPI_GPU_FEAT_GPUMMU | EPI_GPU_FEAT_SPARSE_VMA | EPI_GPU_FEAT_PM4_IB1 |
        EPI_GPU_FEAT_IRQ_FENCE | EPI_GPU_FEAT_GX_DVFS | EPI_GPU_FEAT_WARM_RESTART,
    0u, /* FALSE: verified on live spacewar HW */

    0x03D00000ULL,
    0x00040000u,
    0x03D6A000ULL,
    0x00034000u,
    0x03D90000ULL,
    0x00009000u,
    0x000E0000u, /* 0x03D00000 + 0x000E0000 = 0x03DE0000 (RSCC) */
    0x03DA0000ULL,
    0x00017000u,
    0u,

    "a660_sqe.fw",
    "a660_gmu.bin",
    "a660_zap.elf",
    13u,

    3u,
    {
        { 315000000u, 0x00400201u, 0u },
        { 450000000u, 0x00800302u, 0u },
        { 550000000u, 0x00C00403u, 0u },
    }
};

// ---- SM8250 (Kona) / Adreno 650 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8250.dtsi / a6xx_catalog.c / freedreno_devices.py constants.
static const EPI_SOC_PROFILE g_EpiSocSm8250 = {
    EPI_SOC_SM8250,
    "SM8250",
    "Epinephrine Adreno 650",
    0x06050002u,
    650u,
    1024u * 1024u,
    0x01000000ULL,
    3u,
    36u,
    587000000u,
    16u,
    0x06050002u,
    EPI_GPU_FEAT_GPUMMU | EPI_GPU_FEAT_SPARSE_VMA | EPI_GPU_FEAT_PM4_IB1,
    1u, /* TRUE: reference only [UNVERIFIED ON LIVE HW] */

    0x03D00000ULL,
    0x00040000u,
    0x03D6A000ULL,
    0x00034000u,
    0x03D90000ULL,
    0x00009000u,
    0x000E0000u,
    0x03DA0000ULL,
    0x00020000u,
    0u,

    "a650_sqe.fw",
    "a650_gmu.bin",
    "a650_zap.mbn",
    13u,

    4u,
    {
        { 305000000u, 0u, 0u },
        { 400000000u, 0u, 0u },
        { 490000000u, 0u, 0u },
        { 587000000u, 0u, 0u },
    }
};

// ---- SM8350 (Lahaina) / Adreno 660 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8350.dtsi / a6xx_catalog.c / freedreno_devices.py constants.
static const EPI_SOC_PROFILE g_EpiSocSm8350 = {
    EPI_SOC_SM8350,
    "SM8350",
    "Epinephrine Adreno 660",
    0x06060001u,
    660u,
    1024u * 1024u,
    0x01000000ULL,
    3u,
    36u,
    840000000u,
    16u,
    0x06060001u,
    EPI_GPU_FEAT_GPUMMU | EPI_GPU_FEAT_SPARSE_VMA | EPI_GPU_FEAT_PM4_IB1,
    1u, /* TRUE: reference only [UNVERIFIED ON LIVE HW] */

    0x03D00000ULL,
    0x00040000u,
    0x03D6A000ULL,
    0x00034000u,
    0x03D90000ULL,
    0x00009000u,
    0x000E0000u,
    0x03DA0000ULL,
    0x00020000u,
    0u,

    "a660_sqe.fw",
    "a660_gmu.bin",
    "a660_zap.mbn",
    13u,

    4u,
    {
        { 315000000u, 0u, 0u },
        { 491000000u, 0u, 0u },
        { 676000000u, 0u, 0u },
        { 840000000u, 0u, 0u },
    }
};

// ---- SM8450 (Waipio) / Adreno 730 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8450.dtsi / a6xx_catalog.c / freedreno_devices.py constants.
static const EPI_SOC_PROFILE g_EpiSocSm8450 = {
    EPI_SOC_SM8450,
    "SM8450",
    "Epinephrine Adreno 730",
    0x07030001u,
    730u,
    2u * 1024u * 1024u,
    0x01000000ULL,
    4u,
    48u,
    818000000u,
    16u,
    0x07030001u,
    EPI_GPU_FEAT_GPUMMU | EPI_GPU_FEAT_SPARSE_VMA | EPI_GPU_FEAT_PM4_IB1,
    1u, /* TRUE: reference only [UNVERIFIED ON LIVE HW] */

    0x03D00000ULL,
    0x00040000u,
    0x03D6A000ULL,
    0x00034000u,
    0x03D90000ULL,
    0x00009000u,
    0x000E0000u,
    0x03DA0000ULL,
    0x00020000u,
    0u,

    "a730_sqe.fw",
    "gmu_gen70000.bin",
    "a730_zap.mbn",
    13u,

    4u,
    {
        { 220000000u, 0u, 0u },
        { 415000000u, 0u, 0u },
        { 608000000u, 0u, 0u },
        { 818000000u, 0u, 0u },
    }
};

// ---- SM8550 (Kalama) / Adreno 740 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8550.dtsi / a6xx_catalog.c / freedreno_devices.py constants.
// Note: Freedreno also matches GPUId(740) / chip_id 0x43050a01; 0x07040001 is used as the
// canonical Adreno 740 profile identifier here until live hardware bring-up confirms fuse/speedbin.
static const EPI_SOC_PROFILE g_EpiSocSm8550 = {
    EPI_SOC_SM8550,
    "SM8550",
    "Epinephrine Adreno 740",
    0x07040001u,
    740u,
    3u * 1024u * 1024u,
    0x01000000ULL,
    6u,
    48u,
    680000000u,
    16u,
    0x07040001u,
    EPI_GPU_FEAT_GPUMMU | EPI_GPU_FEAT_SPARSE_VMA | EPI_GPU_FEAT_PM4_IB1,
    1u, /* TRUE: reference only [UNVERIFIED ON LIVE HW] */

    0x03D00000ULL,
    0x00040000u,
    0x03D6A000ULL,
    0x00034000u,
    0x03D90000ULL,
    0x00009000u,
    0x000E0000u,
    0x03DA0000ULL,
    0x00020000u,
    0u,

    "gen70200_sqe.fw",
    "gmu_gen70200.bin",
    "gen70200_zap.mbn",
    13u,

    4u,
    {
        { 220000000u, 0u, 0u },
        { 403000000u, 0u, 0u },
        { 538000000u, 0u, 0u },
        { 680000000u, 0u, 0u },
    }
};

#define EPI_SOC_PROFILE_COUNT 5u

static const EPI_SOC_PROFILE* const g_EpiSocProfiles[EPI_SOC_PROFILE_COUNT] = {
    &g_EpiSocSm7325,
    &g_EpiSocSm8250,
    &g_EpiSocSm8350,
    &g_EpiSocSm8450,
    &g_EpiSocSm8550,
};

static inline const EPI_SOC_PROFILE* EpiFindSocProfile(enum EPI_SOC_ID SocId)
{
    for (unsigned int i = 0u; i < EPI_SOC_PROFILE_COUNT; ++i)
    {
        if (g_EpiSocProfiles[i]->SocId == (unsigned int)SocId)
        {
            return g_EpiSocProfiles[i];
        }
    }
    return NULL;
}

static inline const EPI_SOC_PROFILE* EpiDefaultSocProfile(void)
{
    return &g_EpiSocSm7325;
}
