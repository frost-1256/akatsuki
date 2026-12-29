// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Declarative Panel / Display profile table (Milestone E / M6).
// Pure C/C++ POD/inline header: no kernel or WDK headers, zero floating-point, host-test-safe.
//
// Separates the board-specific Visionox RM692E5 command-mode AMOLED profile (spacewar) from a
// safe day-1 generic UEFI GOP fallback profile so new WoA devices boot accelerated WDDM 2.x
// without risking board-specific DSI PHY/PLL/DCS register writes.
#pragma once
#include <stddef.h>

// Panel identifiers exported via EPI_ESCAPE_GPU_INFO.PanelId.
enum EPI_PANEL_ID
{
    EPI_PANEL_GENERIC_GOP      = 0u,   // Safe day-1 UEFI GOP (+ optional MDP VIG0 scanout) fallback
    EPI_PANEL_SPACEWAR_RM692E5 = 1u,   // Nothing Phone (1) "spacewar" Visionox RM692E5 1080x2400 AMOLED
};

enum EPI_PANEL_MODE
{
    EPI_PANEL_MODE_GOP_ONLY  = 0u,
    EPI_PANEL_MODE_DSI_CMD   = 1u,
    EPI_PANEL_MODE_DSI_VIDEO = 2u,
};

#define EPI_PANEL_GPIO_NONE 0xFFFFFFFFu

struct EPI_PANEL_PROFILE
{
    unsigned int  PanelId;                  // EPI_PANEL_ID
    const char*   Name;                     // Short panel identifier
    unsigned int  Width;                    // Native active width in pixels (0 = use UEFI GOP)
    unsigned int  Height;                   // Native active height in pixels (0 = use UEFI GOP)
    unsigned int  DefaultRefreshHz;         // Boot refresh rate in Hz
    unsigned int  RefreshMask;              // Bitmask: bit0=60Hz, bit1=90Hz, bit2=120Hz (EPI_REFRESH_*)
    unsigned int  PanelMode;                // EPI_PANEL_MODE_*
    unsigned int  DscVersionMajor;          // DSC major version (1 = DSC 1.x, 0 = none/unknown)
    unsigned int  DscVersionMinor;          // DSC minor version (1 = DSC x.1)
    unsigned int  DsiLanes;                 // Active DSI data lanes (0 if GOP-only)
    unsigned int  DsiBaseLinkKhz;           // UEFI boot DSI bit clock per lane in kHz
    unsigned int  DsiBoostLinkKhz;          // Boosted DSI bit clock per lane in kHz
    unsigned int  ResetGpio;                // Board TLMM panel reset GPIO (EPI_PANEL_GPIO_NONE if unused)
    unsigned int  BacklightMinLevel;        // Minimum non-blanking DCS 0x51 brightness level
    unsigned int  BacklightMaxLevel;        // Maximum DCS 0x51 brightness level
    unsigned int  BacklightDefaultLevel;    // Default DCS 0x51 brightness level

    // Capability / safety gates (0 = disabled, 1 = supported)
    unsigned char SupportsDcs;              // DSI0 command DMA DCS writes allowed
    unsigned char SupportsBrightness;       // DCS 0x51 brightness control allowed
    unsigned char SupportsPanelPower;       // DCS 0x28/0x10 off and 0x11/0x29 wake allowed
    unsigned char SupportsDynamicRefresh;   // DCS dynamic refresh switching allowed
    unsigned char SupportsDsiBoost;         // DSI PHY/PLL link-rate boost allowed
    unsigned char SupportsMdpVig0Scanout;   // Optional zero-copy MDP VIG0 scanout allowed
    unsigned char UseUefiGopFallback;       // UEFI GOP framebuffer scanout baseline available
};

// ---- Nothing Phone (1) "spacewar" - Visionox RM692E5 AMOLED (LIVE-PROVEN) ----
// Matches epi_dsi.hxx, epi_refresh.hxx, and epi_dsi_boost.hxx:
//   1080x2400, 60/90/120 Hz (RefreshMask = 7), DSC 1.1 command-mode, 4-lane DSI0,
//   343.5 -> 687 Mbps/lane boost, 12-bit DCS 0x51 brightness (16..4095, default 2048),
//   DCS DISPLAY_OFF/SLEEP_IN power control, TLMM reset GPIO 44.
static const EPI_PANEL_PROFILE g_EpiPanelSpacewarRm692e5 = {
    EPI_PANEL_SPACEWAR_RM692E5,
    "spacewar-rm692e5",
    1080u,
    2400u,
    60u,
    7u,     /* EPI_REFRESH_60 | EPI_REFRESH_90 | EPI_REFRESH_120 */
    EPI_PANEL_MODE_DSI_CMD,
    1u,
    1u,     /* DSC 1.1 */
    4u,
    343500u,
    687000u,
    44u,    /* RM692E5 reset GPIO 44 */
    16u,    /* EPI_BL_MIN_LEVEL */
    4095u,  /* EPI_BL_MAX_LEVEL */
    2048u,  /* EPI_BL_DEFAULT */

    1u,     /* SupportsDcs */
    1u,     /* SupportsBrightness */
    1u,     /* SupportsPanelPower */
    1u,     /* SupportsDynamicRefresh */
    1u,     /* SupportsDsiBoost */
    1u,     /* SupportsMdpVig0Scanout */
    1u,     /* UseUefiGopFallback */
};

// ---- Generic UEFI GOP Fallback Profile (Safe day-1 bring-up for new WoA devices) ----
// Never issues board-specific DSI/DCS/PLL/GPIO writes; relies on UEFI GOP framebuffer
// acquisition (with optional MDP VIG0 scanout when opted in).
static const EPI_PANEL_PROFILE g_EpiPanelGenericGop = {
    EPI_PANEL_GENERIC_GOP,
    "generic-uefi-gop",
    0u,     /* Dynamically inherited from UEFI GOP POST display info */
    0u,
    60u,
    1u,     /* 60 Hz only */
    EPI_PANEL_MODE_GOP_ONLY,
    0u,
    0u,
    0u,
    0u,
    0u,
    EPI_PANEL_GPIO_NONE,
    0u,
    0u,
    0u,

    0u,     /* SupportsDcs = FALSE */
    0u,     /* SupportsBrightness = FALSE */
    0u,     /* SupportsPanelPower = FALSE */
    0u,     /* SupportsDynamicRefresh = FALSE */
    0u,     /* SupportsDsiBoost = FALSE */
    1u,     /* SupportsMdpVig0Scanout = TRUE (optional) */
    1u,     /* UseUefiGopFallback = TRUE */
};

#define EPI_PANEL_PROFILE_COUNT 2u

static const EPI_PANEL_PROFILE* const g_EpiPanelProfiles[EPI_PANEL_PROFILE_COUNT] = {
    &g_EpiPanelGenericGop,
    &g_EpiPanelSpacewarRm692e5,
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

static inline const EPI_PANEL_PROFILE* EpiFindPanelProfile(enum EPI_PANEL_ID PanelId)
{
    for (unsigned int i = 0u; i < EPI_PANEL_PROFILE_COUNT; ++i)
    {
        if (g_EpiPanelProfiles[i]->PanelId == (unsigned int)PanelId)
        {
            return g_EpiPanelProfiles[i];
        }
    }
    return NULL;
}

static inline const EPI_PANEL_PROFILE* EpiFindPanelProfileByName(const char* Name)
{
    if (Name == NULL || Name[0] == '\0')
    {
        return NULL;
    }
    for (unsigned int i = 0u; i < EPI_PANEL_PROFILE_COUNT; ++i)
    {
        if (EpiAsciiEqNoCase(g_EpiPanelProfiles[i]->Name, Name))
        {
            return g_EpiPanelProfiles[i];
        }
    }
    if (EpiAsciiEqNoCase(Name, "spacewar") || EpiAsciiEqNoCase(Name, "rm692e5"))
    {
        return &g_EpiPanelSpacewarRm692e5;
    }
    if (EpiAsciiEqNoCase(Name, "generic") || EpiAsciiEqNoCase(Name, "gop") ||
        EpiAsciiEqNoCase(Name, "generic-gop"))
    {
        return &g_EpiPanelGenericGop;
    }
    return NULL;
}

// Selects the safe panel profile for a PnP / ACPI Hardware ID.
// Returns g_EpiPanelSpacewarRm692e5 ONLY for Nothing Phone (1) "spacewar" (AKAT0001 / IDP07325).
// Every other HWID safely receives g_EpiPanelGenericGop (UEFI GOP + optional MDP VIG0, zero
// board-specific DSI/DCS/PLL/GPIO writes) so any new WoA device boots safely on Day 1.
static inline const EPI_PANEL_PROFILE* EpiSelectPanelProfileForHwid(const char* Hwid)
{
    if (Hwid != NULL && Hwid[0] != '\0')
    {
        if (EpiAsciiContainsNoCase(Hwid, "AKAT0001") ||
            EpiAsciiContainsNoCase(Hwid, "VEN_AKAT&DEV_0001") ||
            EpiAsciiContainsNoCase(Hwid, "IDP07325"))
        {
            return &g_EpiPanelSpacewarRm692e5;
        }
    }
    return &g_EpiPanelGenericGop;
}

static inline const EPI_PANEL_PROFILE* EpiDefaultPanelProfile(void)
{
    return &g_EpiPanelSpacewarRm692e5;
}
