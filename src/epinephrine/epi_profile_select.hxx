// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Dynamic Multi-SoC & Panel Profile Selector + ACPI _DSD Parser
// (Milestone M6 Phase 6-3).
//
// Pure C/C++ POD/inline header: zero floating-point, zero heap allocation in pure resolution/parsing
// helpers, zero WDK header dependencies outside `#ifdef _KERNEL_MODE`, host-test-safe.
//
// Resolution precedence (highest to lowest):
//   1. Registry override (Device Parameters\EpiSocOverride / EpiPanelOverride)
//   2. ACPI 6.x _DSD Device Properties (UUID daffd814-6eba-4d8c-8a91-bc9bbf4aa301)
//   3. PnP / ACPI Hardware ID (ACPI\AKAT0001 -> SM7325 + SpacewarRm692e5; other AKAT* -> matched SoC + GenericGop)
//   4. Compiled default (SM7325 + SpacewarRm692e5 on empty HWID; fail-closed recovery if corrupted)
//
// ---- Coordinator Integration Hook for wddm/adapter.inc / bdd.cxx (6 lines) ----
//   // Global or adapter-owned active profile state (zero-init defaults to SM7325 + SpacewarRm692e5):
//   static EPI_ACTIVE_PROFILES g_EpiActiveProfiles = {};
//   // In StartDevice (PASSIVE_LEVEL, after DxgkCbGetDeviceInformation):
//   EpiQueryAcpiDsdAndResolve(m_DeviceInfo.PhysicalDeviceObject, NULL, NULL, &g_EpiActiveProfiles);
//   // Then expose &g_EpiActiveProfiles.Soc / &g_EpiActiveProfiles.Panel in adapter.inc / control.inc:
//   const EPI_SOC_PROFILE*   soc   = EpiActiveSocProfile(&g_EpiActiveProfiles);
//   const EPI_PANEL_PROFILE* panel = EpiActivePanelProfile(&g_EpiActiveProfiles);
#pragma once
#include <stddef.h>
#include "epi_soc_profile.hxx"
#include "epi_panel_profile.hxx"

// Profile selection provenance (useful for EpiDiag telemetry & debugging).
enum EPI_PROFILE_SOURCE
{
    EPI_PROFILE_SRC_DEFAULT           = 0u,
    EPI_PROFILE_SRC_HARDWARE_ID       = 1u,
    EPI_PROFILE_SRC_ACPI_DSD          = 2u,
    EPI_PROFILE_SRC_REGISTRY_OVERRIDE = 3u,
};

// Bitmask of recognized ACPI _DSD keys applied from Device Properties UUID.
#define EPI_DSD_PROP_SOC_NAME    (1u << 0)
#define EPI_DSD_PROP_CHIP_ID     (1u << 1)
#define EPI_DSD_PROP_GPU_ID      (1u << 2)
#define EPI_DSD_PROP_GMEM_BYTES  (1u << 3)
#define EPI_DSD_PROP_VA_BITS     (1u << 4)
#define EPI_DSD_PROP_MAX_FREQ_HZ (1u << 5)
#define EPI_DSD_PROP_GPU_BASE    (1u << 6)
#define EPI_DSD_PROP_GMU_BASE    (1u << 7)
#define EPI_DSD_PROP_GPU_CC_BASE (1u << 8)
#define EPI_DSD_PROP_SMMU_BASE   (1u << 9)
#define EPI_DSD_PROP_PANEL_NAME  (1u << 10)

#define EPI_DSD_SOC_NAME_MAX     32u
#define EPI_DSD_PANEL_NAME_MAX   48u
#define EPI_PROFILE_HWID_MAX_LEN 128u

// Safe clamping limits for ACPI _DSD numeric overrides.
#define EPI_DSD_VA_BITS_MIN      32u
#define EPI_DSD_VA_BITS_MAX      48u
#define EPI_DSD_GMEM_ALIGN_BYTES (64u * 1024u)
#define EPI_DSD_GMEM_MIN_BYTES   (64u * 1024u)
#define EPI_DSD_GMEM_MAX_BYTES   (16u * 1024u * 1024u)
#define EPI_DSD_FREQ_MIN_HZ      100000000u
#define EPI_DSD_FREQ_MAX_HZ      2000000000u
#define EPI_DSD_MMIO_MIN_BASE    0x00100000ULL
#define EPI_DSD_MMIO_MAX_BASE    0x0000FFFFFFFF0000ULL

// ACPI_EVAL_OUTPUT_BUFFER_V1 wire constants (matches WDK <acpiioct.h>).
#define EPI_ACPI_EVAL_OUT_SIG    0x426F6541u /* 'BoeA' */
#define EPI_ACPI_ARG_INTEGER     0u
#define EPI_ACPI_ARG_STRING      1u
#define EPI_ACPI_ARG_BUFFER      2u
#define EPI_ACPI_ARG_PACKAGE     3u

struct EPI_DSD_PROPERTIES
{
    unsigned int       PresentMask;   // EPI_DSD_PROP_*
    unsigned int       ChipId;
    unsigned int       GpuId;
    unsigned int       GmemBytes;
    unsigned int       VaBits;
    unsigned int       MaxFreqHz;
    unsigned long long GpuBase;
    unsigned long long GmuBase;
    unsigned long long GpuCcBase;
    unsigned long long SmmuBase;
    char               SocName[EPI_DSD_SOC_NAME_MAX];
    char               PanelName[EPI_DSD_PANEL_NAME_MAX];
};

struct EPI_PROFILE_OVERRIDE
{
    const char* SocOverride;          // Optional Registry Device Parameters\EpiSocOverride
    const char* PanelOverride;        // Optional Registry Device Parameters\EpiPanelOverride
};

struct EPI_ACTIVE_PROFILES
{
    EPI_SOC_PROFILE   Soc;
    EPI_PANEL_PROFILE Panel;
    unsigned int      SocSource;           // EPI_PROFILE_SOURCE
    unsigned int      PanelSource;         // EPI_PROFILE_SOURCE
    unsigned int      DsdAppliedMask;      // EPI_DSD_PROP_* bitmask applied to active profiles
    unsigned char     Initialized;         // 1 once resolved
    unsigned char     ValidationFallback;  // 1 if runtime validation triggered fail-closed fallback
    unsigned char     Reserved[2];
    char              HardwareId[EPI_PROFILE_HWID_MAX_LEN];
};

// ---- Internal pure-C++ byte/string helpers (zero CRT / alignment-safe) ----

static inline void EpiZeroMem(void* Dst, size_t Bytes)
{
    unsigned char* p = (unsigned char*)Dst;
    for (size_t i = 0u; i < Bytes; ++i)
    {
        p[i] = 0u;
    }
}

static inline unsigned short EpiReadLe16(const unsigned char* p)
{
    return (unsigned short)((unsigned short)p[0] | ((unsigned short)p[1] << 8));
}

static inline unsigned int EpiReadLe32(const unsigned char* p)
{
    return (unsigned int)p[0] |
           ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

static inline unsigned long long EpiReadLe64(const unsigned char* p)
{
    return (unsigned long long)EpiReadLe32(p) |
           ((unsigned long long)EpiReadLe32(p + 4) << 32);
}

static inline void EpiCopyBoundedAscii(char* Dst, size_t DstSize, const char* Src, size_t SrcMaxLen)
{
    if (Dst == NULL || DstSize == 0u)
    {
        return;
    }
    if (Src == NULL)
    {
        Dst[0] = '\0';
        return;
    }
    size_t i = 0u;
    while (i + 1u < DstSize && i < SrcMaxLen && Src[i] != '\0')
    {
        Dst[i] = Src[i];
        ++i;
    }
    Dst[i] = '\0';
}

static inline int EpiAcpiStrEqNoCase(const unsigned char* Buf, size_t BufLen, const char* Literal)
{
    if (Buf == NULL || Literal == NULL)
    {
        return 0;
    }
    size_t len = 0u;
    while (len < BufLen && Buf[len] != 0u)
    {
        ++len;
    }
    size_t i = 0u;
    for (; i < len && Literal[i] != '\0'; ++i)
    {
        if (EpiAsciiToUpper((char)Buf[i]) != EpiAsciiToUpper(Literal[i]))
        {
            return 0;
        }
    }
    return (i == len && Literal[i] == '\0') ? 1 : 0;
}

// ---- Runtime Profile Validation (Fail-Closed Safety Guard) ----

static inline int EpiIsValidMmioBase(unsigned long long Addr)
{
    return (Addr >= EPI_DSD_MMIO_MIN_BASE &&
            Addr <= EPI_DSD_MMIO_MAX_BASE &&
            (Addr & 0xFFFULL) == 0ULL) ? 1 : 0;
}

static inline int EpiValidateSocProfile(const EPI_SOC_PROFILE* p)
{
    if (p == NULL) { return 0; }
    if (p->SocId == (unsigned int)EPI_SOC_UNKNOWN) { return 0; }
    if (p->Name == NULL || p->Name[0] == '\0') { return 0; }
    if (p->AdapterDesc == NULL || p->AdapterDesc[0] == '\0') { return 0; }
    if (p->ChipId == 0u || p->GpuId == 0u) { return 0; }
    if (p->GmemSizeBytes < EPI_DSD_GMEM_MIN_BYTES ||
        p->GmemSizeBytes > EPI_DSD_GMEM_MAX_BYTES ||
        (p->GmemSizeBytes & (EPI_DSD_GMEM_ALIGN_BYTES - 1u)) != 0u)
    {
        return 0;
    }
    if (p->GmemBase == 0ULL || (p->GmemBase & 0xFFFFFULL) != 0ULL) { return 0; }
    if (p->CcuCount < 1u || p->CcuCount > 16u) { return 0; }
    if (p->VaBits < EPI_DSD_VA_BITS_MIN || p->VaBits > EPI_DSD_VA_BITS_MAX) { return 0; }
    if (p->MaxFreqHz < EPI_DSD_FREQ_MIN_HZ || p->MaxFreqHz > EPI_DSD_FREQ_MAX_HZ) { return 0; }
    if (p->HighestBankBit < 13u || p->HighestBankBit > 16u) { return 0; }
    if (!EpiIsValidMmioBase(p->GpuBase) || p->GpuSize < 0x10000u) { return 0; }
    if (!EpiIsValidMmioBase(p->GmuBase) || p->GmuSize < 0x10000u) { return 0; }
    if (!EpiIsValidMmioBase(p->GpuCcBase) || p->GpuCcSize < 0x1000u) { return 0; }
    if (p->RsccOffset == 0u || (p->RsccOffset & 0xFFFU) != 0u) { return 0; }
    if (!EpiIsValidMmioBase(p->GpuSmmuBase) || p->GpuSmmuSize < 0x10000u) { return 0; }
    if (p->SqeFwName == NULL || p->SqeFwName[0] == '\0') { return 0; }
    if (p->GmuFwName == NULL || p->GmuFwName[0] == '\0') { return 0; }
    if (p->ZapFwName == NULL || p->ZapFwName[0] == '\0') { return 0; }
    if (p->OppCount < 1u || p->OppCount > EPI_SOC_MAX_OPPS) { return 0; }
    for (unsigned int i = 0u; i < p->OppCount; ++i)
    {
        if (p->Opps[i].FreqHz == 0u) { return 0; }
        if (i > 0u && p->Opps[i].FreqHz <= p->Opps[i - 1u].FreqHz) { return 0; }
    }
    return 1;
}

static inline int EpiValidatePanelProfile(const EPI_PANEL_PROFILE* p)
{
    if (p == NULL) { return 0; }
    if (p->Name == NULL || p->Name[0] == '\0') { return 0; }
    if (p->DefaultRefreshHz < 30u || p->DefaultRefreshHz > 240u) { return 0; }
    if (p->RefreshMask == 0u) { return 0; }
    if (p->PanelMode == (unsigned int)EPI_PANEL_MODE_GOP_ONLY)
    {
        if (p->SupportsDcs != 0u || p->SupportsBrightness != 0u ||
            p->SupportsPanelPower != 0u || p->SupportsDynamicRefresh != 0u ||
            p->SupportsDsiBoost != 0u)
        {
            return 0;
        }
    }
    return 1;
}

static inline int EpiValidateAndRepairProfiles(EPI_ACTIVE_PROFILES* Active)
{
    if (Active == NULL)
    {
        return 0;
    }
    int ok = 1;
    if (!EpiValidateSocProfile(&Active->Soc))
    {
        Active->Soc = *EpiDefaultSocProfile();
        Active->SocSource = (unsigned int)EPI_PROFILE_SRC_DEFAULT;
        Active->ValidationFallback = 1u;
        ok = 0;
    }
    if (!EpiValidatePanelProfile(&Active->Panel))
    {
        Active->Panel = g_EpiPanelGenericGop;
        Active->PanelSource = (unsigned int)EPI_PROFILE_SRC_DEFAULT;
        Active->ValidationFallback = 1u;
        ok = 0;
    }
    return ok;
}

// ---- Bounds-Checked, Zero-Allocation ACPI 6.x _DSD Device Properties Parser ----

struct EPI_ACPI_ARG_VIEW
{
    unsigned short       Type;
    unsigned short       DataLength;
    const unsigned char* Data;
    size_t               StepBytes;
};

static inline int EpiAcpiReadArg(const unsigned char* Cursor, const unsigned char* End, EPI_ACPI_ARG_VIEW* Out)
{
    if (Cursor == NULL || End == NULL || Out == NULL || Cursor >= End)
    {
        return 0;
    }
    const size_t avail = (size_t)(End - Cursor);
    // Minimum ACPI_METHOD_ARGUMENT_V1 length is 4 (Type+DataLength) + 4 (min payload).
    if (avail < 8u)
    {
        return 0;
    }
    const unsigned short type = EpiReadLe16(Cursor);
    const unsigned short dataLen = EpiReadLe16(Cursor + 2);
    const size_t payloadStep = (dataLen < 4u) ? 4u : (size_t)dataLen;
    const size_t step = 4u + payloadStep;
    if (step > avail)
    {
        return 0;
    }
    Out->Type = type;
    Out->DataLength = dataLen;
    Out->Data = Cursor + 4;
    Out->StepBytes = step;
    return 1;
}

static inline int EpiAcpiReadInteger(const EPI_ACPI_ARG_VIEW* Arg, unsigned long long* OutVal)
{
    if (Arg == NULL || OutVal == NULL || Arg->Type != EPI_ACPI_ARG_INTEGER)
    {
        return 0;
    }
    if (Arg->DataLength == 8u)
    {
        *OutVal = EpiReadLe64(Arg->Data);
        return 1;
    }
    if (Arg->DataLength == 4u)
    {
        *OutVal = (unsigned long long)EpiReadLe32(Arg->Data);
        return 1;
    }
    if (Arg->DataLength == 2u)
    {
        *OutVal = (unsigned long long)EpiReadLe16(Arg->Data);
        return 1;
    }
    if (Arg->DataLength == 1u)
    {
        *OutVal = (unsigned long long)Arg->Data[0];
        return 1;
    }
    return 0;
}

static inline int EpiIsDevicePropertiesUuid(const EPI_ACPI_ARG_VIEW* Arg)
{
    // Standard ACPI 6.x _DSD Device Properties UUID:
    //   daffd814-6eba-4d8c-8a91-bc9bbf4aa301
    static const unsigned char kDevPropsUuid[16] = {
        0x14u, 0xD8u, 0xFFu, 0xDAu,
        0xBAu, 0x6Eu,
        0x8Cu, 0x4Du,
        0x8Au, 0x91u, 0xBCu, 0x9Bu, 0xBFu, 0x4Au, 0xA3u, 0x01u,
    };
    if (Arg == NULL || Arg->Type != EPI_ACPI_ARG_BUFFER || Arg->DataLength != 16u)
    {
        return 0;
    }
    for (unsigned int i = 0u; i < 16u; ++i)
    {
        if (Arg->Data[i] != kDevPropsUuid[i])
        {
            return 0;
        }
    }
    return 1;
}

static inline int EpiParseDsdPropertyPackage(const unsigned char* PkgBegin,
                                             const unsigned char* PkgEnd,
                                             EPI_DSD_PROPERTIES*  OutProps)
{
    const unsigned char* cur = PkgBegin;
    unsigned int propCount = 0u;
    while (cur < PkgEnd)
    {
        if (++propCount > 256u)
        {
            return 0;
        }
        EPI_ACPI_ARG_VIEW pairArg = {};
        if (!EpiAcpiReadArg(cur, PkgEnd, &pairArg))
        {
            return 0;
        }
        cur += pairArg.StepBytes;

        if (pairArg.Type != EPI_ACPI_ARG_PACKAGE)
        {
            return 0;
        }

        const unsigned char* innerCur = pairArg.Data;
        const unsigned char* innerEnd = pairArg.Data + pairArg.DataLength;
        EPI_ACPI_ARG_VIEW keyArg = {};
        EPI_ACPI_ARG_VIEW valArg = {};
        if (!EpiAcpiReadArg(innerCur, innerEnd, &keyArg))
        {
            return 0;
        }
        innerCur += keyArg.StepBytes;
        if (!EpiAcpiReadArg(innerCur, innerEnd, &valArg))
        {
            return 0;
        }
        if (keyArg.Type != EPI_ACPI_ARG_STRING || keyArg.DataLength == 0u)
        {
            continue;
        }

        if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,soc-name"))
        {
            if (valArg.Type == EPI_ACPI_ARG_STRING && valArg.DataLength > 0u)
            {
                EpiCopyBoundedAscii(OutProps->SocName, sizeof(OutProps->SocName),
                                    (const char*)valArg.Data, valArg.DataLength);
                if (OutProps->SocName[0] != '\0')
                {
                    OutProps->PresentMask |= EPI_DSD_PROP_SOC_NAME;
                }
            }
        }
        else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,panel-name"))
        {
            if (valArg.Type == EPI_ACPI_ARG_STRING && valArg.DataLength > 0u)
            {
                EpiCopyBoundedAscii(OutProps->PanelName, sizeof(OutProps->PanelName),
                                    (const char*)valArg.Data, valArg.DataLength);
                if (OutProps->PanelName[0] != '\0')
                {
                    OutProps->PresentMask |= EPI_DSD_PROP_PANEL_NAME;
                }
            }
        }
        else
        {
            unsigned long long u64 = 0ULL;
            if (!EpiAcpiReadInteger(&valArg, &u64))
            {
                continue;
            }
            if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,chip-id"))
            {
                if (u64 <= 0xFFFFFFFFULL)
                {
                    OutProps->ChipId = (unsigned int)u64;
                    OutProps->PresentMask |= EPI_DSD_PROP_CHIP_ID;
                }
            }
            else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,gpu-id"))
            {
                if (u64 <= 0xFFFFFFFFULL)
                {
                    OutProps->GpuId = (unsigned int)u64;
                    OutProps->PresentMask |= EPI_DSD_PROP_GPU_ID;
                }
            }
            else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,gmem-bytes"))
            {
                if (u64 <= 0xFFFFFFFFULL)
                {
                    OutProps->GmemBytes = (unsigned int)u64;
                    OutProps->PresentMask |= EPI_DSD_PROP_GMEM_BYTES;
                }
            }
            else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,va-bits"))
            {
                if (u64 <= 0xFFFFFFFFULL)
                {
                    OutProps->VaBits = (unsigned int)u64;
                    OutProps->PresentMask |= EPI_DSD_PROP_VA_BITS;
                }
            }
            else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,max-freq-hz"))
            {
                if (u64 <= 0xFFFFFFFFULL)
                {
                    OutProps->MaxFreqHz = (unsigned int)u64;
                    OutProps->PresentMask |= EPI_DSD_PROP_MAX_FREQ_HZ;
                }
            }
            else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,gpu-base"))
            {
                OutProps->GpuBase = u64;
                OutProps->PresentMask |= EPI_DSD_PROP_GPU_BASE;
            }
            else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,gmu-base"))
            {
                OutProps->GmuBase = u64;
                OutProps->PresentMask |= EPI_DSD_PROP_GMU_BASE;
            }
            else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,gpu-cc-base"))
            {
                OutProps->GpuCcBase = u64;
                OutProps->PresentMask |= EPI_DSD_PROP_GPU_CC_BASE;
            }
            else if (EpiAcpiStrEqNoCase(keyArg.Data, keyArg.DataLength, "epinephrine,smmu-base"))
            {
                OutProps->SmmuBase = u64;
                OutProps->PresentMask |= EPI_DSD_PROP_SMMU_BASE;
            }
        }
    }
    return 1;
}

// Parses a Windows ACPI_EVAL_OUTPUT_BUFFER_V1 returned by evaluating `_DSD`.
// Handles both standard flat top-level packages (Argument[2k]=UUID, Argument[2k+1]=Package)
// and single-outer-PACKAGE-wrapped buffers. Fail-closed: clears OutProps and returns 0 on any
// truncation, out-of-bounds length, bad signature, or missing Device Properties UUID section.
static inline int EpiParseAcpiDsdProperties(const void*         AcpiEvalOutputBuf,
                                            size_t              BufSize,
                                            EPI_DSD_PROPERTIES* OutProps)
{
    if (OutProps == NULL)
    {
        return 0;
    }
    EpiZeroMem(OutProps, sizeof(*OutProps));

    if (AcpiEvalOutputBuf == NULL || BufSize < 12u)
    {
        return 0;
    }

    const unsigned char* base = (const unsigned char*)AcpiEvalOutputBuf;
    const unsigned int sig = EpiReadLe32(base + 0);
    const unsigned int totalLen = EpiReadLe32(base + 4);
    const unsigned int topCount = EpiReadLe32(base + 8);
    if (sig != EPI_ACPI_EVAL_OUT_SIG || totalLen < 12u || (size_t)totalLen > BufSize)
    {
        return 0;
    }
    const size_t bodyBytes = (size_t)totalLen - 12u;
    if (topCount == 0u || topCount > 256u || topCount > (bodyBytes / 8u))
    {
        return 0;
    }

    const unsigned char* listBegin = base + 12;
    const unsigned char* listEnd = base + totalLen;

    // Optional single-level unwrap when _DSD package is nested inside one top-level PACKAGE argument.
    if (topCount == 1u)
    {
        EPI_ACPI_ARG_VIEW outer = {};
        if (!EpiAcpiReadArg(listBegin, listEnd, &outer) || outer.Type != EPI_ACPI_ARG_PACKAGE)
        {
            return 0;
        }
        listBegin = outer.Data;
        listEnd = outer.Data + outer.DataLength;
    }

    const unsigned char* cur = listBegin;
    int foundUuidSection = 0;
    unsigned int pairCount = 0u;
    while (cur < listEnd)
    {
        if (++pairCount > 128u)
        {
            EpiZeroMem(OutProps, sizeof(*OutProps));
            return 0;
        }
        EPI_ACPI_ARG_VIEW uuidArg = {};
        EPI_ACPI_ARG_VIEW dataArg = {};
        if (!EpiAcpiReadArg(cur, listEnd, &uuidArg))
        {
            EpiZeroMem(OutProps, sizeof(*OutProps));
            return 0;
        }
        cur += uuidArg.StepBytes;
        if (!EpiAcpiReadArg(cur, listEnd, &dataArg))
        {
            EpiZeroMem(OutProps, sizeof(*OutProps));
            return 0;
        }
        cur += dataArg.StepBytes;

        if (EpiIsDevicePropertiesUuid(&uuidArg))
        {
            if (dataArg.Type != EPI_ACPI_ARG_PACKAGE)
            {
                EpiZeroMem(OutProps, sizeof(*OutProps));
                return 0;
            }
            if (!EpiParseDsdPropertyPackage(dataArg.Data, dataArg.Data + dataArg.DataLength, OutProps))
            {
                EpiZeroMem(OutProps, sizeof(*OutProps));
                return 0;
            }
            foundUuidSection = 1;
        }
    }

    if (!foundUuidSection)
    {
        EpiZeroMem(OutProps, sizeof(*OutProps));
        return 0;
    }
    return 1;
}

// ---- Runtime Profile Resolution (Registry > ACPI _DSD > PnP HWID > Default) ----

static inline unsigned int EpiClampDsdGmemBytes(unsigned int RawBytes)
{
    unsigned int v = RawBytes;
    if (v < EPI_DSD_GMEM_MIN_BYTES)
    {
        return EPI_DSD_GMEM_MIN_BYTES;
    }
    if (v > EPI_DSD_GMEM_MAX_BYTES)
    {
        v = EPI_DSD_GMEM_MAX_BYTES;
    }
    v &= ~(EPI_DSD_GMEM_ALIGN_BYTES - 1u);
    if (v < EPI_DSD_GMEM_MIN_BYTES)
    {
        v = EPI_DSD_GMEM_MIN_BYTES;
    }
    return v;
}

static inline unsigned int EpiClampU32(unsigned int Val, unsigned int Lo, unsigned int Hi)
{
    if (Val < Lo) { return Lo; }
    if (Val > Hi) { return Hi; }
    return Val;
}

static inline void EpiResolveRuntimeProfiles(const char*                 HardwareId,
                                             const EPI_DSD_PROPERTIES*   DsdProps,
                                             const EPI_PROFILE_OVERRIDE* RegOverride,
                                             EPI_ACTIVE_PROFILES*        Out)
{
    if (Out == NULL)
    {
        return;
    }
    EpiZeroMem(Out, sizeof(*Out));

    // 1. Base selection from PnP Hardware ID.
    //    Empty/NULL HWID keeps 100% spacewar default parity (SM7325 + SpacewarRm692e5).
    //    Known HWID selects matched SoC + safe panel (SpacewarRm692e5 ONLY on AKAT0001/IDP07325;
    //    GenericGop on all other HWIDs). Unknown non-empty HWID safely selects GenericGop.
    if (HardwareId == NULL || HardwareId[0] == '\0')
    {
        Out->Soc = *EpiDefaultSocProfile();
        Out->Panel = *EpiDefaultPanelProfile();
        Out->SocSource = (unsigned int)EPI_PROFILE_SRC_DEFAULT;
        Out->PanelSource = (unsigned int)EPI_PROFILE_SRC_DEFAULT;
    }
    else
    {
        EpiCopyBoundedAscii(Out->HardwareId, sizeof(Out->HardwareId), HardwareId, EPI_PROFILE_HWID_MAX_LEN - 1u);
        const EPI_SOC_PROFILE* hwSoc = EpiFindSocProfileByHwid(HardwareId);
        if (hwSoc != NULL)
        {
            Out->Soc = *hwSoc;
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_HARDWARE_ID;
        }
        else
        {
            Out->Soc = *EpiDefaultSocProfile();
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_DEFAULT;
        }
        const EPI_PANEL_PROFILE* hwPanel = EpiSelectPanelProfileForHwid(HardwareId);
        Out->Panel = *hwPanel;
        Out->PanelSource = (hwSoc != NULL || hwPanel->PanelId == (unsigned int)EPI_PANEL_SPACEWAR_RM692E5)
                               ? (unsigned int)EPI_PROFILE_SRC_HARDWARE_ID
                               : (unsigned int)EPI_PROFILE_SRC_DEFAULT;
    }

    // 2. Optional ACPI _DSD property overrides (strictly clamped).
    if (DsdProps != NULL && DsdProps->PresentMask != 0u)
    {
        const unsigned int m = DsdProps->PresentMask;
        if ((m & EPI_DSD_PROP_SOC_NAME) != 0u)
        {
            const EPI_SOC_PROFILE* dsdSoc = EpiFindSocProfileByName(DsdProps->SocName);
            if (dsdSoc != NULL)
            {
                Out->Soc = *dsdSoc;
                Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
                Out->DsdAppliedMask |= EPI_DSD_PROP_SOC_NAME;
            }
        }
        if ((m & EPI_DSD_PROP_CHIP_ID) != 0u && DsdProps->ChipId != 0u)
        {
            Out->Soc.ChipId = DsdProps->ChipId;
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_CHIP_ID;
        }
        if ((m & EPI_DSD_PROP_GPU_ID) != 0u && DsdProps->GpuId >= 600u && DsdProps->GpuId <= 999u)
        {
            Out->Soc.GpuId = DsdProps->GpuId;
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_GPU_ID;
        }
        if ((m & EPI_DSD_PROP_GMEM_BYTES) != 0u && DsdProps->GmemBytes != 0u)
        {
            Out->Soc.GmemSizeBytes = EpiClampDsdGmemBytes(DsdProps->GmemBytes);
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_GMEM_BYTES;
        }
        if ((m & EPI_DSD_PROP_VA_BITS) != 0u && DsdProps->VaBits != 0u)
        {
            Out->Soc.VaBits = EpiClampU32(DsdProps->VaBits, EPI_DSD_VA_BITS_MIN, EPI_DSD_VA_BITS_MAX);
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_VA_BITS;
        }
        if ((m & EPI_DSD_PROP_MAX_FREQ_HZ) != 0u && DsdProps->MaxFreqHz != 0u)
        {
            Out->Soc.MaxFreqHz = EpiClampU32(DsdProps->MaxFreqHz, EPI_DSD_FREQ_MIN_HZ, EPI_DSD_FREQ_MAX_HZ);
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_MAX_FREQ_HZ;
        }
        if ((m & EPI_DSD_PROP_GPU_BASE) != 0u && EpiIsValidMmioBase(DsdProps->GpuBase))
        {
            Out->Soc.GpuBase = DsdProps->GpuBase;
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_GPU_BASE;
        }
        if ((m & EPI_DSD_PROP_GMU_BASE) != 0u && EpiIsValidMmioBase(DsdProps->GmuBase))
        {
            Out->Soc.GmuBase = DsdProps->GmuBase;
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_GMU_BASE;
        }
        if ((m & EPI_DSD_PROP_GPU_CC_BASE) != 0u && EpiIsValidMmioBase(DsdProps->GpuCcBase))
        {
            Out->Soc.GpuCcBase = DsdProps->GpuCcBase;
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_GPU_CC_BASE;
        }
        if ((m & EPI_DSD_PROP_SMMU_BASE) != 0u && EpiIsValidMmioBase(DsdProps->SmmuBase))
        {
            Out->Soc.GpuSmmuBase = DsdProps->SmmuBase;
            Out->SocSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
            Out->DsdAppliedMask |= EPI_DSD_PROP_SMMU_BASE;
        }
        if ((m & EPI_DSD_PROP_PANEL_NAME) != 0u)
        {
            const EPI_PANEL_PROFILE* dsdPanel = EpiFindPanelProfileByName(DsdProps->PanelName);
            if (dsdPanel != NULL)
            {
                Out->Panel = *dsdPanel;
                Out->PanelSource = (unsigned int)EPI_PROFILE_SRC_ACPI_DSD;
                Out->DsdAppliedMask |= EPI_DSD_PROP_PANEL_NAME;
            }
        }
    }

    // 3. Optional Registry override (highest precedence: Registry > _DSD > HWID > Default).
    if (RegOverride != NULL)
    {
        if (RegOverride->SocOverride != NULL && RegOverride->SocOverride[0] != '\0')
        {
            const EPI_SOC_PROFILE* regSoc = EpiFindSocProfileByName(RegOverride->SocOverride);
            if (regSoc != NULL)
            {
                Out->Soc = *regSoc;
                Out->SocSource = (unsigned int)EPI_PROFILE_SRC_REGISTRY_OVERRIDE;
            }
        }
        if (RegOverride->PanelOverride != NULL && RegOverride->PanelOverride[0] != '\0')
        {
            const EPI_PANEL_PROFILE* regPanel = EpiFindPanelProfileByName(RegOverride->PanelOverride);
            if (regPanel != NULL)
            {
                Out->Panel = *regPanel;
                Out->PanelSource = (unsigned int)EPI_PROFILE_SRC_REGISTRY_OVERRIDE;
            }
        }
    }

    // 4. Final runtime validation (fail-closed back to safe default if corrupted).
    (void)EpiValidateAndRepairProfiles(Out);
    Out->Initialized = 1u;
}

static inline const EPI_SOC_PROFILE* EpiActiveSocProfile(const EPI_ACTIVE_PROFILES* Active)
{
    return (Active != NULL && Active->Initialized != 0u) ? &Active->Soc : EpiDefaultSocProfile();
}

static inline const EPI_PANEL_PROFILE* EpiActivePanelProfile(const EPI_ACTIVE_PROFILES* Active)
{
    return (Active != NULL && Active->Initialized != 0u) ? &Active->Panel : EpiDefaultPanelProfile();
}

// ---- Kernel-Mode ACPI _DSD + PnP HWID + Registry Resolver ----
#ifdef _KERNEL_MODE
#include <acpiioct.h>

#ifdef __cplusplus
static_assert(EPI_ACPI_EVAL_OUT_SIG == ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE,
              "EPI_ACPI_EVAL_OUT_SIG must match WDK ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE");
static_assert(EPI_ACPI_ARG_INTEGER == ACPI_METHOD_ARGUMENT_INTEGER &&
              EPI_ACPI_ARG_STRING == ACPI_METHOD_ARGUMENT_STRING &&
              EPI_ACPI_ARG_BUFFER == ACPI_METHOD_ARGUMENT_BUFFER &&
              EPI_ACPI_ARG_PACKAGE == ACPI_METHOD_ARGUMENT_PACKAGE,
              "EPI_ACPI_ARG_* must match WDK ACPI_METHOD_ARGUMENT_*");
#endif

#define EPI_PROFILE_POOL_TAG 'fPpE'
#define EPI_ACPI_DSD_BUF_MAX 4096u
#define EPI_REG_VAL_BUF_MAX  256u

struct EPI_KERNEL_PROFILE_SCRATCH
{
    WCHAR              HwidWide[256];
    char               HwidAscii[EPI_PROFILE_HWID_MAX_LEN];
    char               RegSocAscii[EPI_DSD_SOC_NAME_MAX];
    char               RegPanelAscii[EPI_DSD_PANEL_NAME_MAX];
    UCHAR              RegValBuf[EPI_REG_VAL_BUF_MAX];
    EPI_DSD_PROPERTIES DsdProps;
    UCHAR              AcpiOutBuf[EPI_ACPI_DSD_BUF_MAX];
};

static inline void EpiWideMultiSzToAscii(_In_reads_bytes_(ByteLen) const WCHAR* Wide,
                                         _In_ ULONG ByteLen,
                                         _Out_writes_(OutCap) char* OutAscii,
                                         _In_ size_t OutCap)
{
    if (OutAscii == NULL || OutCap == 0u)
    {
        return;
    }
    OutAscii[0] = '\0';
    if (Wide == NULL || ByteLen < sizeof(WCHAR))
    {
        return;
    }
    const ULONG wcharCount = ByteLen / (ULONG)sizeof(WCHAR);
    size_t pos = 0u;
    BOOLEAN prevWasSep = TRUE;
    for (ULONG i = 0u; i < wcharCount && pos + 1u < OutCap; ++i)
    {
        const WCHAR ch = Wide[i];
        if (ch == L'\0')
        {
            if (prevWasSep)
            {
                break; // double-NUL terminates REG_MULTI_SZ
            }
            OutAscii[pos++] = ';';
            prevWasSep = TRUE;
        }
        else if (ch >= 0x20 && ch <= 0x7E)
        {
            OutAscii[pos++] = (char)ch;
            prevWasSep = FALSE;
        }
    }
    while (pos > 0u && OutAscii[pos - 1u] == ';')
    {
        --pos;
    }
    OutAscii[pos] = '\0';
}

static inline void EpiQueryRegAsciiOverride(_In_ HANDLE hDevKey,
                                            _In_z_ PCWSTR ValueName,
                                            _Out_writes_bytes_(TempSize) UCHAR* TempBuf,
                                            _In_ ULONG TempSize,
                                            _Out_writes_(OutCap) char* OutAscii,
                                            _In_ size_t OutCap)
{
    if (OutAscii == NULL || OutCap == 0u)
    {
        return;
    }
    OutAscii[0] = '\0';
    if (hDevKey == NULL || ValueName == NULL || TempBuf == NULL ||
        TempSize <= sizeof(KEY_VALUE_PARTIAL_INFORMATION))
    {
        return;
    }
    UNICODE_STRING uName;
    RtlInitUnicodeString(&uName, ValueName);
    ULONG resultLen = 0u;
    const NTSTATUS st = ZwQueryValueKey(hDevKey, &uName, KeyValuePartialInformation,
                                        TempBuf, TempSize, &resultLen);
    if (!NT_SUCCESS(st))
    {
        return;
    }
    const KEY_VALUE_PARTIAL_INFORMATION* info =
        reinterpret_cast<const KEY_VALUE_PARTIAL_INFORMATION*>(TempBuf);
    if (info->Type != REG_SZ || info->DataLength < sizeof(WCHAR))
    {
        return;
    }
    const WCHAR* ws = reinterpret_cast<const WCHAR*>(info->Data);
    const ULONG wchars = info->DataLength / (ULONG)sizeof(WCHAR);
    size_t pos = 0u;
    for (ULONG i = 0u; i < wchars && pos + 1u < OutCap; ++i)
    {
        if (ws[i] == L'\0')
        {
            break;
        }
        if (ws[i] >= 0x20 && ws[i] <= 0x7E)
        {
            OutAscii[pos++] = (char)ws[i];
        }
    }
    OutAscii[pos] = '\0';
}

// PASSIVE_LEVEL kernel helper: queries PDO Hardware ID via IoGetDeviceProperty, evaluates ACPI _DSD
// via synchronous IOCTL_ACPI_EVAL_METHOD, reads optional Device Parameters\EpiSocOverride &
// EpiPanelOverride if not explicitly supplied, and resolves OutProfiles with safe fail-closed fallback.
// Single paged-pool scratch allocation keeps kernel stack usage minimal (< 128 B).
static inline NTSTATUS EpiQueryAcpiDsdAndResolve(_In_opt_ PDEVICE_OBJECT       Pdo,
                                                 _In_opt_ const char*          RegSocOverride,
                                                 _In_opt_ const char*          RegPanelOverride,
                                                 _Out_    EPI_ACTIVE_PROFILES* OutProfiles)
{
    if (OutProfiles == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    EPI_PROFILE_OVERRIDE regOv = { RegSocOverride, RegPanelOverride };
    if (Pdo == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        EpiResolveRuntimeProfiles(NULL, NULL, &regOv, OutProfiles);
        return STATUS_SUCCESS;
    }

    EPI_KERNEL_PROFILE_SCRATCH* scratch = static_cast<EPI_KERNEL_PROFILE_SCRATCH*>(
        ExAllocatePool2(POOL_FLAG_PAGED, sizeof(EPI_KERNEL_PROFILE_SCRATCH), EPI_PROFILE_POOL_TAG));
    if (scratch == NULL)
    {
        EpiResolveRuntimeProfiles(NULL, NULL, &regOv, OutProfiles);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // 1. PnP Hardware ID (REG_MULTI_SZ -> ';'-delimited ASCII).
    ULONG hwidBytes = 0u;
    const NTSTATUS hwSt = IoGetDeviceProperty(Pdo, DevicePropertyHardwareID,
                                              sizeof(scratch->HwidWide), scratch->HwidWide, &hwidBytes);
    if (NT_SUCCESS(hwSt) && hwidBytes > 0u)
    {
        if (hwidBytes > sizeof(scratch->HwidWide))
        {
            hwidBytes = sizeof(scratch->HwidWide);
        }
        EpiWideMultiSzToAscii(scratch->HwidWide, hwidBytes,
                              scratch->HwidAscii, sizeof(scratch->HwidAscii));
    }

    // 2. ACPI _DSD synchronous evaluation on PDO via IOCTL_ACPI_EVAL_METHOD.
    BOOLEAN haveDsd = FALSE;
    ACPI_EVAL_INPUT_BUFFER acpiIn = {};
    acpiIn.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    acpiIn.MethodName[0] = '_';
    acpiIn.MethodName[1] = 'D';
    acpiIn.MethodName[2] = 'S';
    acpiIn.MethodName[3] = 'D';

    KEVENT evt;
    KeInitializeEvent(&evt, NotificationEvent, FALSE);
    IO_STATUS_BLOCK iosb = {};
    PIRP irp = IoBuildDeviceIoControlRequest(IOCTL_ACPI_EVAL_METHOD,
                                             Pdo,
                                             &acpiIn,
                                             sizeof(acpiIn),
                                             scratch->AcpiOutBuf,
                                             sizeof(scratch->AcpiOutBuf),
                                             FALSE,
                                             &evt,
                                             &iosb);
    if (irp != NULL)
    {
        NTSTATUS acpiSt = IoCallDriver(Pdo, irp);
        if (acpiSt == STATUS_PENDING)
        {
            KeWaitForSingleObject(&evt, Executive, KernelMode, FALSE, NULL);
            acpiSt = iosb.Status;
        }
        if (NT_SUCCESS(acpiSt) && iosb.Information >= 12u)
        {
            size_t outLen = (size_t)iosb.Information;
            if (outLen > sizeof(scratch->AcpiOutBuf))
            {
                outLen = sizeof(scratch->AcpiOutBuf);
            }
            if (EpiParseAcpiDsdProperties(scratch->AcpiOutBuf, outLen, &scratch->DsdProps))
            {
                haveDsd = TRUE;
            }
        }
    }

    // 3. Optional Device Parameters Registry overrides when caller passed NULL.
    if (regOv.SocOverride == NULL || regOv.PanelOverride == NULL)
    {
        HANDLE hDevKey = NULL;
        if (NT_SUCCESS(IoOpenDeviceRegistryKey(Pdo, PLUGPLAY_REGKEY_DEVICE, KEY_READ, &hDevKey)) &&
            hDevKey != NULL)
        {
            if (regOv.SocOverride == NULL)
            {
                EpiQueryRegAsciiOverride(hDevKey, L"EpiSocOverride",
                                         scratch->RegValBuf, sizeof(scratch->RegValBuf),
                                         scratch->RegSocAscii, sizeof(scratch->RegSocAscii));
                if (scratch->RegSocAscii[0] != '\0')
                {
                    regOv.SocOverride = scratch->RegSocAscii;
                }
            }
            if (regOv.PanelOverride == NULL)
            {
                EpiQueryRegAsciiOverride(hDevKey, L"EpiPanelOverride",
                                         scratch->RegValBuf, sizeof(scratch->RegValBuf),
                                         scratch->RegPanelAscii, sizeof(scratch->RegPanelAscii));
                if (scratch->RegPanelAscii[0] != '\0')
                {
                    regOv.PanelOverride = scratch->RegPanelAscii;
                }
            }
            ZwClose(hDevKey);
        }
    }

    EpiResolveRuntimeProfiles(scratch->HwidAscii[0] != '\0' ? scratch->HwidAscii : NULL,
                              haveDsd ? &scratch->DsdProps : NULL,
                              &regOv,
                              OutProfiles);

    ExFreePoolWithTag(scratch, EPI_PROFILE_POOL_TAG);
    return STATUS_SUCCESS;
}
#endif /* _KERNEL_MODE */
