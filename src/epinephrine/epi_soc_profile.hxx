// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Declarative SoC / GPU hardware profile table (Milestone E / M6).
// Pure C/C++ POD/inline header: no kernel or WDK headers, zero floating-point, host-test-safe.
//
// SM7325 (Adreno 642L / A635) values match the live-verified spacewar hardware constants in
// epi_gmu.cxx, epi_gpu.cxx, epi_smmu.cxx, epi_zap.cxx, epi_hw.hxx, and wddm/adapter.inc.
// All non-SM7325 reference profiles across Adreno 6xx / 7xx / 8xx carry ReferenceOnly = 1 and
// public Linux mainline (drivers/gpu/drm/msm/adreno/a6xx_catalog.c, arch/arm64/boot/dts/qcom/*.dtsi)
// and Mesa Freedreno (src/freedreno/common/freedreno_devices.py) constants ([UNVERIFIED ON LIVE HW]).
#pragma once
#include <stddef.h>

// SoC identifiers exported via EPI_ESCAPE_GPU_INFO.SocId.
// Existing enum values (0..5) are frozen for ABI compatibility.
enum EPI_SOC_ID
{
    EPI_SOC_UNKNOWN  = 0u,
    EPI_SOC_SM7325   = 1u,   // Qualcomm SM7325   (Kodiak)  - Adreno 642L / A635      [LIVE-VERIFIED on spacewar]
    EPI_SOC_SM8250   = 2u,   // Qualcomm SM8250   (Kona)    - Adreno 650              [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8350   = 3u,   // Qualcomm SM8350   (Lahaina) - Adreno 660              [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8450   = 4u,   // Qualcomm SM8450   (Waipio)  - Adreno 730              [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8550   = 5u,   // Qualcomm SM8550   (Kalama)  - Adreno 740              [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8150   = 6u,   // Qualcomm SM8150   (Hana)    - Adreno 640              [UNVERIFIED ON LIVE HW]
    EPI_SOC_SC8280XP = 7u,   // Qualcomm SC8280XP (Makena)  - Adreno 690 (8cx Gen 3)  [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8650   = 8u,   // Qualcomm SM8650   (Lanai)   - Adreno 750 (8 Gen 3)    [UNVERIFIED ON LIVE HW]
    EPI_SOC_X1E80100 = 9u,   // Qualcomm X1E80100 (Hamoa)   - Adreno X1-85 (X Elite)  [UNVERIFIED ON LIVE HW]
    EPI_SOC_SM8750   = 10u,  // Qualcomm SM8750   (Pakala)  - Adreno 830 (Gen 8)      [UNVERIFIED ON LIVE HW]
};

// Capability bitmask exported via EPI_ESCAPE_GPU_INFO.Features.
#define EPI_GPU_FEAT_GPUMMU       (1u << 0)   // WDDM 2.x per-process SMMU GpuMmu
#define EPI_GPU_FEAT_SPARSE_VMA   (1u << 1)   // Sparse virtual address binding / map-zero
#define EPI_GPU_FEAT_PM4_IB1      (1u << 2)   // Protected user-mode PM4 IB1 submission (W-5a)
#define EPI_GPU_FEAT_IRQ_FENCE    (1u << 3)   // Hardware IRQ-driven fence completion (W-3b-2)
#define EPI_GPU_FEAT_GX_DVFS      (1u << 4)   // Runtime HFI GX OPP scaling
#define EPI_GPU_FEAT_WARM_RESTART (1u << 5)   // Live GPU warm restart / TDR recovery (W-7a)
#define EPI_GPU_FEAT_SPARSE_PRR   (1u << 6)   // Hardware PRR sparse residency (Milestone B2b; set at runtime)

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

    // TSENS GPU thermal monitor (strictly read-only AOSS status registers; 0 = unverified/disabled)
    unsigned long long TsensSrotBase;    // TSENS SROT register page base (0 if unavailable)
    unsigned long long TsensTmBase;      // TSENS TM register page base (0 if unavailable)
    unsigned int       TsensSensorMask;  // Bitmask of GPU die sensor channels in this bank
    unsigned int       TsensSensorCount; // Total sensor channels in this TSENS bank
    int                TsensMinDeciC;    // Lowest plausible reading in deci-Celsius
    int                TsensMaxDeciC;    // Highest plausible reading in deci-Celsius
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
    },

    0x0C223000ULL, /* TSENS Bank 1 SROT (live-verified on spacewar) */
    0x0C265000ULL, /* TSENS Bank 1 TM   (live-verified on spacewar) */
    0x06u,         /* Bank 1 channels 1 & 2: Adreno 642L GPU die sensors */
    12u,
    -400,
    1300
};

// ---- SM8150 (Hana) / Adreno 640 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8150.dtsi (gpu@2c00000, gmu@2c6a000, gpucc@2c90000, iommu@2ca0000),
// a6xx_catalog.c (a630_sqe.fw, a640_gmu.bin, a640_zap.mbn), and freedreno_devices.py
// (GPUId(640), gmem_size = 1024 KiB, num_ccu = 2, highest_bank_bit = 15).
static const EPI_SOC_PROFILE g_EpiSocSm8150 = {
    EPI_SOC_SM8150,
    "SM8150",
    "Epinephrine Adreno 640",
    0x06040001u,
    640u,
    1024u * 1024u,
    0x01000000ULL,
    2u,
    36u,
    585000000u,
    15u,
    0x06040001u,
    EPI_GPU_FEAT_GPUMMU | EPI_GPU_FEAT_SPARSE_VMA | EPI_GPU_FEAT_PM4_IB1,
    1u, /* TRUE: reference only [UNVERIFIED ON LIVE HW] */

    0x02C00000ULL,
    0x00040000u,
    0x02C6A000ULL,
    0x00034000u,
    0x02C90000ULL,
    0x00009000u,
    0x000E0000u, /* 0x02C00000 + 0x000E0000 = 0x02CE0000 (RSCC) */
    0x02CA0000ULL,
    0x00010000u,
    0u,

    "a630_sqe.fw",
    "a640_gmu.bin",
    "a640_zap.mbn",
    13u,

    5u,
    {
        { 257000000u, 0u, 0u },
        { 345000000u, 0u, 0u },
        { 427000000u, 0u, 0u },
        { 499000000u, 0u, 0u },
        { 585000000u, 0u, 0u },
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

// ---- SM8250 (Kona) / Adreno 650 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8250.dtsi / a6xx_catalog.c and freedreno_devices.py
// (GPUId(650), gmem_size = 1152 KiB, num_ccu = 3, highest_bank_bit = 16).
static const EPI_SOC_PROFILE g_EpiSocSm8250 = {
    EPI_SOC_SM8250,
    "SM8250",
    "Epinephrine Adreno 650",
    0x06050002u,
    650u,
    1024u * 1024u + 128u * 1024u,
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
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

// ---- SM8350 (Lahaina) / Adreno 660 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8350.dtsi / a6xx_catalog.c and freedreno_devices.py
// (GPUId(660), gmem_size = 1536 KiB, num_ccu = 3, highest_bank_bit = 16).
static const EPI_SOC_PROFILE g_EpiSocSm8350 = {
    EPI_SOC_SM8350,
    "SM8350",
    "Epinephrine Adreno 660",
    0x06060001u,
    660u,
    1024u * 1024u + 512u * 1024u,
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
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

// ---- SC8280XP (Makena) / Adreno 690 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Snapdragon 8cx Gen 3 / Windows Dev Kit 2023.
// Public Linux mainline sc8280xp.dtsi / a6xx_catalog.c (a660_sqe.fw, a660_gmu.bin, a690_zap.mbn)
// and freedreno_devices.py (GPUId(690) / 0xffff06090000, gmem_size = 4 MiB, num_ccu = 8, HBB = 16).
static const EPI_SOC_PROFILE g_EpiSocSc8280xp = {
    EPI_SOC_SC8280XP,
    "SC8280XP",
    "Epinephrine Adreno 690",
    0x06090000u,
    690u,
    4u * 1024u * 1024u,
    0x01000000ULL,
    8u,
    36u,
    675000000u,
    16u,
    0x06090000u,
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
    "a690_zap.mbn",
    13u,

    4u,
    {
        { 265000000u, 0u, 0u },
        { 400000000u, 0u, 0u },
        { 570000000u, 0u, 0u },
        { 675000000u, 0u, 0u },
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

// ---- SM8450 (Waipio) / Adreno 730 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8450.dtsi / a6xx_catalog.c and freedreno_devices.py
// (chip_id = 0x07030001 FD730, gmem_size = 2 MiB, num_ccu = 4, highest_bank_bit = 16).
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
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

// ---- SM8550 (Kalama) / Adreno 740 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Public Linux mainline sm8550.dtsi / a6xx_catalog.c and freedreno_devices.py
// (chip_id = 0x43050a01 FD740, gmem_size = 3 MiB, num_ccu = 6, highest_bank_bit = 16).
static const EPI_SOC_PROFILE g_EpiSocSm8550 = {
    EPI_SOC_SM8550,
    "SM8550",
    "Epinephrine Adreno 740",
    0x43050A01u,
    740u,
    3u * 1024u * 1024u,
    0x01000000ULL,
    6u,
    48u,
    680000000u,
    16u,
    0x43050A01u,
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
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

// ---- SM8650 (Lanai) / Adreno 750 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Snapdragon 8 Gen 3 (Adreno 7xx Gen 3).
// Public Linux mainline sm8650.dtsi / a6xx_catalog.c (gen70900_sqe.fw, gen70900_gmu.bin)
// and freedreno_devices.py (chip_id = 0x43051401 FD750, gmem_size = 3 MiB, num_ccu = 6, HBB = 16).
static const EPI_SOC_PROFILE g_EpiSocSm8650 = {
    EPI_SOC_SM8650,
    "SM8650",
    "Epinephrine Adreno 750",
    0x43051401u,
    750u,
    3u * 1024u * 1024u,
    0x01000000ULL,
    6u,
    48u,
    903000000u,
    16u,
    0x43051401u,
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

    "gen70900_sqe.fw",
    "gen70900_gmu.bin",
    "gen70900_zap.mbn",
    13u,

    4u,
    {
        { 220000000u, 0u, 0u },
        { 470000000u, 0u, 0u },
        { 680000000u, 0u, 0u },
        { 903000000u, 0u, 0u },
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

// ---- X1E80100 (Hamoa) / Adreno X1-85 - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Snapdragon X Elite laptop / desktop WoA platform (Adreno 7xx Gen 2 family).
// Public Linux mainline x1e80100.dtsi / a6xx_catalog.c (gen70500_sqe.fw, gen70500_gmu.bin,
// board-signed qcdxkmsuc8380.mbn ZAP) and freedreno_devices.py
// (chip_id = 0xffff43050c01 Adreno X1-85, gmem_size = 3 MiB, num_ccu = 6, highest_bank_bit = 16).
static const EPI_SOC_PROFILE g_EpiSocX1e80100 = {
    EPI_SOC_X1E80100,
    "X1E80100",
    "Epinephrine Adreno X1-85",
    0x43050C01u,
    740u,
    3u * 1024u * 1024u,
    0x01000000ULL,
    6u,
    48u,
    1250000000u,
    16u,
    0x43050C01u,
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

    "gen70500_sqe.fw",
    "gen70500_gmu.bin",
    "qcdxkmsuc8380.mbn",
    13u,

    4u,
    {
        { 250000000u, 0u, 0u },
        { 600000000u, 0u, 0u },
        { 900000000u, 0u, 0u },
        { 1250000000u, 0u, 0u },
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

// ---- SM8750 (Pakala) / Adreno 830 (Gen 8) - Reference Profile [UNVERIFIED ON LIVE HW] ----
// Snapdragon 8 Elite (Adreno 8xx Gen 1 / 3-slice architecture).
// Public Linux mainline sm8750.dtsi / a8xx_catalog.c (gen80000_sqe.fw, gen80000_gmu.bin)
// and freedreno_devices.py (chip_id = 0x44050001 Adreno (TM) 830, gmem_size = 12 MiB,
// num_ccu = 6 / num_slices = 3). Note: Gen 8 introduces slice-level registers and non-context
// kernel programming differences that require live-hardware validation before production use.
static const EPI_SOC_PROFILE g_EpiSocSm8750 = {
    EPI_SOC_SM8750,
    "SM8750",
    "Epinephrine Adreno 830",
    0x44050001u,
    830u,
    12u * 1024u * 1024u,
    0x01000000ULL,
    6u,
    48u,
    1100000000u,
    16u,
    0x44050001u,
    EPI_GPU_FEAT_GPUMMU | EPI_GPU_FEAT_SPARSE_VMA | EPI_GPU_FEAT_PM4_IB1,
    1u, /* TRUE: Gen 8 reference only [UNVERIFIED ON LIVE HW] */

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

    "gen80000_sqe.fw",
    "gen80000_gmu.bin",
    "gen80000_zap.mbn",
    13u,

    4u,
    {
        { 332000000u, 0u, 0u },
        { 650000000u, 0u, 0u },
        { 900000000u, 0u, 0u },
        { 1100000000u, 0u, 0u },
    },

    0ULL, 0ULL, 0u, 0u, -400, 1300
};

#define EPI_SOC_PROFILE_COUNT 10u

static const EPI_SOC_PROFILE* const g_EpiSocProfiles[EPI_SOC_PROFILE_COUNT] = {
    &g_EpiSocSm7325,
    &g_EpiSocSm8150,
    &g_EpiSocSm8250,
    &g_EpiSocSm8350,
    &g_EpiSocSc8280xp,
    &g_EpiSocSm8450,
    &g_EpiSocSm8550,
    &g_EpiSocSm8650,
    &g_EpiSocX1e80100,
    &g_EpiSocSm8750,
};

#ifndef EPI_ASCII_HELPERS_DEFINED
#define EPI_ASCII_HELPERS_DEFINED
static inline char EpiAsciiToUpper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static inline int EpiAsciiEqNoCase(const char* a, const char* b)
{
    if (a == NULL || b == NULL)
    {
        return 0;
    }
    while (*a != '\0' && *b != '\0')
    {
        if (EpiAsciiToUpper(*a) != EpiAsciiToUpper(*b))
        {
            return 0;
        }
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static inline int EpiAsciiContainsNoCase(const char* haystack, const char* needle)
{
    if (haystack == NULL || needle == NULL || needle[0] == '\0')
    {
        return 0;
    }
    for (const char* h = haystack; *h != '\0'; ++h)
    {
        const char* p = h;
        const char* q = needle;
        while (*p != '\0' && *q != '\0' && EpiAsciiToUpper(*p) == EpiAsciiToUpper(*q))
        {
            ++p;
            ++q;
        }
        if (*q == '\0')
        {
            return 1;
        }
    }
    return 0;
}
#endif /* EPI_ASCII_HELPERS_DEFINED */

static inline const EPI_SOC_PROFILE* EpiFindSocProfileById(unsigned int SocId)
{
    if (SocId == (unsigned int)EPI_SOC_UNKNOWN)
    {
        return NULL;
    }
    for (unsigned int i = 0u; i < EPI_SOC_PROFILE_COUNT; ++i)
    {
        if (g_EpiSocProfiles[i]->SocId == SocId)
        {
            return g_EpiSocProfiles[i];
        }
    }
    return NULL;
}

static inline const EPI_SOC_PROFILE* EpiFindSocProfile(enum EPI_SOC_ID SocId)
{
    return EpiFindSocProfileById((unsigned int)SocId);
}

static inline const EPI_SOC_PROFILE* EpiFindSocProfileByChipId(unsigned int ChipId)
{
    if (ChipId == 0u)
    {
        return NULL;
    }
    for (unsigned int i = 0u; i < EPI_SOC_PROFILE_COUNT; ++i)
    {
        if (g_EpiSocProfiles[i]->ChipId == ChipId)
        {
            return g_EpiSocProfiles[i];
        }
    }
    return NULL;
}

static inline const EPI_SOC_PROFILE* EpiFindSocProfileByName(const char* Name)
{
    if (Name == NULL || Name[0] == '\0')
    {
        return NULL;
    }
    for (unsigned int i = 0u; i < EPI_SOC_PROFILE_COUNT; ++i)
    {
        if (EpiAsciiEqNoCase(g_EpiSocProfiles[i]->Name, Name))
        {
            return g_EpiSocProfiles[i];
        }
    }
    return NULL;
}

// Maps PnP / ACPI Hardware ID strings (e.g. "ACPI\\AKAT0001", "ACPI\\VEN_AKAT&DEV_8250",
// "ACPI\\VEN_QCOM&DEV_0A36&SUBSYS_IDP07325") to the corresponding declarative SoC profile.
// Returns NULL if the HWID is NULL, empty, or unrecognized.
static inline const EPI_SOC_PROFILE* EpiFindSocProfileByHwid(const char* Hwid)
{
    if (Hwid == NULL || Hwid[0] == '\0')
    {
        return NULL;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT0001") ||
        EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_0001") ||
        EpiAsciiContainsNoCase(Hwid, "IDP07325"))
    {
        return &g_EpiSocSm7325;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT8150") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_8150"))
    {
        return &g_EpiSocSm8150;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT8250") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_8250"))
    {
        return &g_EpiSocSm8250;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT8350") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_8350"))
    {
        return &g_EpiSocSm8350;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT8280") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_8280"))
    {
        return &g_EpiSocSc8280xp;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT8450") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_8450"))
    {
        return &g_EpiSocSm8450;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT8550") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_8550"))
    {
        return &g_EpiSocSm8550;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT8650") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_8650"))
    {
        return &g_EpiSocSm8650;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT0X1E") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_0X1E"))
    {
        return &g_EpiSocX1e80100;
    }
    if (EpiAsciiContainsNoCase(Hwid, "AKAT8750") || EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_8750"))
    {
        return &g_EpiSocSm8750;
    }
    return NULL;
}

static inline const EPI_SOC_PROFILE* EpiDefaultSocProfile(void)
{
    return &g_EpiSocSm7325;
}
