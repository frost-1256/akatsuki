// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Adreno A6xx / QCOM SMMU-500 HW PRR (Partially Resident Region) probe.
// Pure C++ POD/inline header: zero floating-point, zero WDK headers, kernel + host-test safe.
//
// Hardware facts (Linux mainline references; register/bit definitions only, no Linux code copied):
//   - drivers/iommu/arm/arm-smmu/arm-smmu.h & arm-smmu-qcom.c:
//       ARM_SMMU_GFX_PRR_CFG_LADDR = 0x6008  (MMIO offset from Adreno SMMU-500 base 0x03DA0000)
//       ARM_SMMU_GFX_PRR_CFG_UADDR = 0x600C  (MMIO offset from Adreno SMMU-500 base 0x03DA0000)
//       ARM_SMMU_CB_ACTLR          = 0x0004  (Context Bank Auxiliary Control Register; CB0 = 0x10004)
//       GFX_ACTLR_PRR              = BIT(5)  (0x00000020; enables PRR matching on the GPU CB)
//       qcom_adreno_smmu_set_prr_addr() writes lower_32_bits(pa) -> 0x6008, upper_32_bits(pa) -> 0x600C.
//       qcom_adreno_smmu_set_prr_bit()  toggles GFX_ACTLR_PRR in CB_ACTLR (CB0 = GPU streams on SM7325).
//   - drivers/gpu/drm/msm/msm_iommu.c & drivers/gpu/drm/msm/adreno/a6xx_gpu.c:
//       Allocates a zero-filled 4 KiB physical PRR page (prr_page; Epinephrine can reuse W->ZeroPagePa).
//       When CB_ACTLR.PRR=1 and PRR_CFG_{U,L}ADDR == prr_page PA, any stage-1 ARMv8 LPAE leaf PTE that
//       resolves to prr_page PA is intercepted by the SMMU/UCHE PRR comparator: GPU reads return 0x00000000
//       and GPU writes are silently dropped without faulting or modifying DDR.
//       CRITICAL LPAE PTE NOTE:
//         Unbacked/Zero PTEs pointing to PrrPa must omit EPI_LPAE_AP_RO (be RW, matching IOMMU_READ|IOMMU_WRITE)
//         when HW PRR is active so GPU writes pass stage-1 permission checks and reach the PRR comparator.
//         When HW PRR is NOT confirmed (TZ-locked / unsupported), fail closed: keep EPI_GPU_FEAT_SPARSE_PRR = 0
//         and keep Zero PTEs read-only (EPI_LPAE_AP_RO).
//   - SM7325 (spacewar) SMMU-500 window: base 0x03DA0000, size 0x17000, CB0 at 0x10000, IDR2=0x5511 (36-bit OAS).
//     Both 0x6008/0x600C and 0x10004 lie strictly inside the existing 0x17000 SMMU MMIO mapping in epi_smmu.cxx.
//     On OEM firmware, TrustZone/XPU may lock PRR_CFG_{L,U}ADDR or CB_ACTLR (RAZ/WI or 0xFFFFFFFF); therefore
//     EpiSmmuProbeAndEnablePrr() write-verifies all three registers and rolls back fail-closed on any mismatch.
//
// ---- Coordinator Integration Hook (exact 5-line KMD wiring) ----
//   1. epi_wddm.hxx / epi_soc_profile.hxx:
//        #define EPI_GPU_FEAT_SPARSE_PRR (1u << 6)
//   2. epi_smmu.cxx (inside EpiSmmuEnable after CB0 enable; store EPI_PRR_STATUS Prr on EPI_SMMU):
//        C->Prr = EpiSmmuProbeAndEnablePrr(C->Regs, soc->GpuSmmuSize, soc->GpuSmmuCbIndex, prrPa);
//   3. epi_smmu.cxx (inside EpiSmmuDisable before ReleaseHardware):
//        EpiSmmuDisablePrr(C->Regs, EpiDefaultSocProfile()->GpuSmmuSize, &C->Prr);
//   4. wddm/control.inc (EPI_ESCAPE_QUERY_GPU_INFO):
//        info->Features = soc->Features | (W->PrrActive ? EPI_GPU_FEAT_SPARSE_PRR : 0u);
//   5. wddm/paging.inc (EpiPteToDesc, under `if (e.Zero)`):
//        readOnly = W->PrrActive ? FALSE : TRUE;
#pragma once

#include <stddef.h>
#ifdef _KERNEL_MODE
typedef unsigned char      epi_prr_u8;
typedef unsigned int       epi_prr_u32;
typedef unsigned long long epi_prr_u64;
#else
#include <stdint.h>
typedef uint8_t  epi_prr_u8;
typedef uint32_t epi_prr_u32;
typedef uint64_t epi_prr_u64;
#endif

// Feature bit exported via EPI_ESCAPE_GPU_INFO.Features (epi_wddm.hxx) and consumed by Turnip
// (src/turnip/tu_knl_epinephrine.cc). Bit 6 continues immediately after EPI_GPU_FEAT_WARM_RESTART (1u << 5).
#ifndef EPI_GPU_FEAT_SPARSE_PRR
#define EPI_GPU_FEAT_SPARSE_PRR (1u << 6)
#endif

// Qualcomm Adreno SMMU-500 PRR MMIO register offsets (bytes from SMMU base 0x03DA0000).
#define EPI_SMMU_GFX_PRR_CFG_LADDR    0x00006008u   // Lower 32 bits of 4 KiB-aligned PRR page PA
#define EPI_SMMU_GFX_PRR_CFG_UADDR    0x0000600Cu   // Upper 32 bits of PRR page PA
#define EPI_SMMU_CB0_OFFSET           0x00010000u   // Stage-1 Context Bank 0 base (matches epi_smmu.cxx Cb)
#define EPI_SMMU_CB_STRIDE            0x00001000u   // 4 KiB context bank stride (PAGESIZE = 4 KiB on SM7325)
#define EPI_SMMU_CB_ACTLR_OFFSET      0x00000004u   // ARM_SMMU_CB_ACTLR within context bank (CB0 -> 0x10004)
#define EPI_SMMU_GFX_ACTLR_PRR        (1u << 5)     // 0x00000020: GFX_ACTLR_PRR enable bit in CB_ACTLR

#define EPI_SMMU_PRR_PAGE_SIZE        0x1000ULL
#define EPI_SMMU_PRR_LADDR_MASK       0xFFFFF000u
#define EPI_SMMU_PRR_SM7325_PA_LIMIT  (1ULL << 36)  // SM7325 IDR2=0x5511 -> 36-bit OAS
#define EPI_SMMU_PRR_MAX_PA_LIMIT     (1ULL << 48)  // Architectural ARMv8 LPAE max OAS

enum EPI_PRR_FAIL_STAGE
{
    EPI_PRR_FAIL_NONE            = 0u,
    EPI_PRR_FAIL_INVALID_ARGS    = 1u,  // NULL regs, out-of-window offset, or unaligned/zero/out-of-range PrrPa
    EPI_PRR_FAIL_BUS_ALL_ONES    = 2u,  // 0xFFFFFFFF readback (TZ XPU decode block / unclocked window)
    EPI_PRR_FAIL_LADDR_MISMATCH  = 3u,  // PRR_CFG_LADDR write did not stick (TZ-locked / WI)
    EPI_PRR_FAIL_UADDR_MISMATCH  = 4u,  // PRR_CFG_UADDR write did not stick (TZ-locked / WI)
    EPI_PRR_FAIL_ACTLR_MISMATCH  = 5u,  // CB_ACTLR GFX_ACTLR_PRR bit 5 write did not stick (TZ-locked / WI)
};

// Pure POD result returned by EpiSmmuProbePrrReadOnly() and EpiSmmuProbeAndEnablePrr().
struct EPI_PRR_STATUS
{
    epi_prr_u8  Supported;       // 1 = PRR_CFG_{L,U}ADDR + CB_ACTLR.PRR write-verified & active, 0 = fail-closed
    epi_prr_u8  TzLocked;        // 1 = register read/write blocked or WI by TrustZone/XPU
    epi_prr_u8  LaddrMatched;    // 1 = PRR_CFG_LADDR readback matched programmed lower PA
    epi_prr_u8  UaddrMatched;    // 1 = PRR_CFG_UADDR readback matched programmed upper PA
    epi_prr_u8  ActlrMatched;    // 1 = CB_ACTLR readback had GFX_ACTLR_PRR (bit 5) set
    epi_prr_u8  FailStage;       // EPI_PRR_FAIL_STAGE diagnostic code
    epi_prr_u8  CbIndex;         // Context bank index probed (0 = GPU CB0)
    epi_prr_u8  Reserved0;       // 0
    epi_prr_u32 RawLaddr;        // Pre-write raw value of PRR_CFG_LADDR (0x6008)
    epi_prr_u32 RawUaddr;        // Pre-write raw value of PRR_CFG_UADDR (0x600C)
    epi_prr_u32 RawActlr;        // Pre-write raw value of CB_ACTLR (0x10004 + cb*0x1000)
    epi_prr_u32 ReadbackLaddr;   // Post-write readback of PRR_CFG_LADDR
    epi_prr_u32 ReadbackUaddr;   // Post-write readback of PRR_CFG_UADDR
    epi_prr_u32 ReadbackActlr;   // Post-write readback of CB_ACTLR
    epi_prr_u64 PrrPa;           // Active PRR physical page address (0 when Supported == 0)
};

static inline epi_prr_u32 EpiPrrCbActlrOffset(epi_prr_u32 CbIndex)
{
    return EPI_SMMU_CB0_OFFSET + (CbIndex * EPI_SMMU_CB_STRIDE) + EPI_SMMU_CB_ACTLR_OFFSET;
}

static inline epi_prr_u32 EpiPrrWindowValid(epi_prr_u32 RegWindowBytes, epi_prr_u32 CbIndex)
{
    if (CbIndex > 63u)
    {
        return 0u;
    }
    const epi_prr_u32 actlrOff = EpiPrrCbActlrOffset(CbIndex);
    if (RegWindowBytes < EPI_SMMU_GFX_PRR_CFG_UADDR + 4u)
    {
        return 0u;
    }
    if (RegWindowBytes < actlrOff + 4u)
    {
        return 0u;
    }
    return 1u;
}

static inline epi_prr_u32 EpiPrrRead32(volatile void* SmmuRegs, epi_prr_u32 ByteOffset)
{
    volatile epi_prr_u8* base = static_cast<volatile epi_prr_u8*>(SmmuRegs);
#if defined(READ_REGISTER_ULONG)
    return static_cast<epi_prr_u32>(READ_REGISTER_ULONG(reinterpret_cast<volatile ULONG*>(base + ByteOffset)));
#else
    volatile epi_prr_u32* reg = reinterpret_cast<volatile epi_prr_u32*>(base + ByteOffset);
    const epi_prr_u32 val = *reg;
#if defined(__clang__) || defined(__GNUC__)
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    return val;
#endif
}

static inline void EpiPrrWrite32(volatile void* SmmuRegs, epi_prr_u32 ByteOffset, epi_prr_u32 Value)
{
    volatile epi_prr_u8* base = static_cast<volatile epi_prr_u8*>(SmmuRegs);
#if defined(WRITE_REGISTER_ULONG)
    WRITE_REGISTER_ULONG(reinterpret_cast<volatile ULONG*>(base + ByteOffset), static_cast<ULONG>(Value));
#else
#if defined(__clang__) || defined(__GNUC__)
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    volatile epi_prr_u32* reg = reinterpret_cast<volatile epi_prr_u32*>(base + ByteOffset);
    *reg = Value;
#if defined(__clang__) || defined(__GNUC__)
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
#endif
}

// Read-only probe: snapshots PRR_CFG_LADDR, PRR_CFG_UADDR, and CB_ACTLR without writing hardware.
// Safe to call whenever the Adreno SMMU MMIO window is mapped and CX/SMMU AHB clocks are ungated.
static inline EPI_PRR_STATUS EpiSmmuProbePrrReadOnly(
    volatile void* SmmuRegs,
    epi_prr_u32 RegWindowBytes,
    epi_prr_u32 CbIndex)
{
    EPI_PRR_STATUS st = {};
    st.CbIndex = static_cast<epi_prr_u8>(CbIndex);
    if (SmmuRegs == NULL || !EpiPrrWindowValid(RegWindowBytes, CbIndex))
    {
        st.FailStage = static_cast<epi_prr_u8>(EPI_PRR_FAIL_INVALID_ARGS);
        return st;
    }

    const epi_prr_u32 actlrOff = EpiPrrCbActlrOffset(CbIndex);
    st.RawLaddr = EpiPrrRead32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_LADDR);
    st.RawUaddr = EpiPrrRead32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_UADDR);
    st.RawActlr = EpiPrrRead32(SmmuRegs, actlrOff);
    st.ReadbackLaddr = st.RawLaddr;
    st.ReadbackUaddr = st.RawUaddr;
    st.ReadbackActlr = st.RawActlr;

    if ((st.RawLaddr == 0xFFFFFFFFu && st.RawUaddr == 0xFFFFFFFFu) || st.RawActlr == 0xFFFFFFFFu)
    {
        st.TzLocked = 1u;
        st.FailStage = static_cast<epi_prr_u8>(EPI_PRR_FAIL_BUS_ALL_ONES);
    }
    return st;
}

// Safe write-verify probe + enable for Adreno SMMU-500 HW PRR.
// Preconditions:
//   - SmmuRegs maps the Adreno SMMU-500 MMIO window (0x03DA0000, size >= 0x10008 + CbIndex*0x1000).
//   - CX and GPU SMMU AHB/TBU clocks are on (WindowReady == TRUE).
//   - PrrPa is a non-zero, 4 KiB-aligned, zero-filled physical page below MaxPaExclusive (default 2^36 on SM7325).
// Fail-closed guarantees:
//   - If any of PRR_CFG_LADDR, PRR_CFG_UADDR, or CB_ACTLR.PRR does not stick on readback (TZ-locked / WI),
//     all modified registers are restored to their pre-probe values and Supported=0, TzLocked=1, PrrPa=0 is returned.
static inline EPI_PRR_STATUS EpiSmmuProbeAndEnablePrr(
    volatile void* SmmuRegs,
    epi_prr_u32 RegWindowBytes,
    epi_prr_u32 CbIndex,
    epi_prr_u64 PrrPa,
    epi_prr_u64 MaxPaExclusive = EPI_SMMU_PRR_SM7325_PA_LIMIT)
{
    EPI_PRR_STATUS st = EpiSmmuProbePrrReadOnly(SmmuRegs, RegWindowBytes, CbIndex);
    if (st.FailStage != EPI_PRR_FAIL_NONE)
    {
        return st;
    }

    const epi_prr_u64 limit = (MaxPaExclusive == 0ULL || MaxPaExclusive > EPI_SMMU_PRR_MAX_PA_LIMIT)
        ? EPI_SMMU_PRR_MAX_PA_LIMIT
        : MaxPaExclusive;
    if (PrrPa == 0ULL || (PrrPa & (EPI_SMMU_PRR_PAGE_SIZE - 1ULL)) != 0ULL || PrrPa >= limit)
    {
        st.FailStage = static_cast<epi_prr_u8>(EPI_PRR_FAIL_INVALID_ARGS);
        return st;
    }

    const epi_prr_u32 actlrOff = EpiPrrCbActlrOffset(CbIndex);
    const epi_prr_u32 wantLo = static_cast<epi_prr_u32>(PrrPa & 0xFFFFFFFFULL) & EPI_SMMU_PRR_LADDR_MASK;
    const epi_prr_u32 wantHi = static_cast<epi_prr_u32>(PrrPa >> 32);

    // Step 1: Program PRR_CFG_LADDR and PRR_CFG_UADDR and verify readback.
    EpiPrrWrite32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_LADDR, wantLo);
    EpiPrrWrite32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_UADDR, wantHi);

    st.ReadbackLaddr = EpiPrrRead32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_LADDR);
    st.ReadbackUaddr = EpiPrrRead32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_UADDR);
    st.LaddrMatched = ((st.ReadbackLaddr & EPI_SMMU_PRR_LADDR_MASK) == wantLo) ? 1u : 0u;
    st.UaddrMatched = (st.ReadbackUaddr == wantHi) ? 1u : 0u;

    if (!st.LaddrMatched || !st.UaddrMatched)
    {
        // Best-effort restore of original values and fail closed.
        EpiPrrWrite32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_LADDR, st.RawLaddr);
        EpiPrrWrite32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_UADDR, st.RawUaddr);
        st.TzLocked = 1u;
        st.FailStage = static_cast<epi_prr_u8>(!st.LaddrMatched ? EPI_PRR_FAIL_LADDR_MISMATCH
                                                                : EPI_PRR_FAIL_UADDR_MISMATCH);
        return st;
    }

    // Step 2: Enable GFX_ACTLR_PRR (bit 5) in CB_ACTLR and verify readback.
    const epi_prr_u32 wantActlr = st.RawActlr | EPI_SMMU_GFX_ACTLR_PRR;
    EpiPrrWrite32(SmmuRegs, actlrOff, wantActlr);
    st.ReadbackActlr = EpiPrrRead32(SmmuRegs, actlrOff);
    st.ActlrMatched = ((st.ReadbackActlr & EPI_SMMU_GFX_ACTLR_PRR) != 0u) ? 1u : 0u;

    if (!st.ActlrMatched)
    {
        // Roll back ACTLR and PRR_CFG_{L,U}ADDR cleanly; fail closed.
        EpiPrrWrite32(SmmuRegs, actlrOff, st.RawActlr);
        EpiPrrWrite32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_LADDR, st.RawLaddr);
        EpiPrrWrite32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_UADDR, st.RawUaddr);
        st.TzLocked = 1u;
        st.FailStage = static_cast<epi_prr_u8>(EPI_PRR_FAIL_ACTLR_MISMATCH);
        return st;
    }

    st.Supported = 1u;
    st.TzLocked = 0u;
    st.PrrPa = PrrPa;
    return st;
}

// Teardown helper for EpiSmmuDisable(): restores CB_ACTLR and PRR_CFG_{L,U}ADDR saved at enable time.
// Safe no-op when Saved == NULL or Saved->Supported == 0.
static inline void EpiSmmuDisablePrr(
    volatile void* SmmuRegs,
    epi_prr_u32 RegWindowBytes,
    const EPI_PRR_STATUS* Saved)
{
    if (SmmuRegs == NULL || Saved == NULL || !Saved->Supported)
    {
        return;
    }
    if (!EpiPrrWindowValid(RegWindowBytes, Saved->CbIndex))
    {
        return;
    }
    const epi_prr_u32 actlrOff = EpiPrrCbActlrOffset(Saved->CbIndex);
    EpiPrrWrite32(SmmuRegs, actlrOff, Saved->RawActlr);
    EpiPrrWrite32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_LADDR, Saved->RawLaddr);
    EpiPrrWrite32(SmmuRegs, EPI_SMMU_GFX_PRR_CFG_UADDR, Saved->RawUaddr);
}
