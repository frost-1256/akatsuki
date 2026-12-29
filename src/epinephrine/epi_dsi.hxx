// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - DSI0 DCS brightness (WP2b-5). New file, not derived from KMDOD.
#pragma once
// Include after BDD.hxx and epi_hw.hxx.
#include "epi_refresh.hxx"
#include "epi_dsi_cold.hxx"

// Brightness is DCS 0x51 (set_display_brightness, 12-bit big-endian; PCFG BacklightType 3 / BacklightBitWidth 12)
// sent on DSI0 with the command DMA, in the state UEFI left the controller (command mode, SW DMA trigger,
// low-power DMA). The MDP stream is allowed to go idle before each trigger; CMD_DMA_DONE is polled (no interrupt).
#define EPI_BL_MAX_LEVEL   4095
#define EPI_BL_MIN_LEVEL   16          // 0 % on the slider; level 0 would blank an AMOLED panel completely
#define EPI_BL_DEFAULT     2048        // PCFG BacklightDefault

typedef struct _EPI_DSI
{
    volatile ULONG* Regs;              // DSI0 (read-write), NULL when not started
    UCHAR*          Buf;               // one page, non-cached, below 4 GB (DMA_BASE is 32-bit)
    ULONG           BufPa;
    FAST_MUTEX      Lock;
    BOOLEAN         Ready;             // controller in the expected state and no DMA timeout so far
    BOOLEAN         DmaTimedOut;       // the engine may still own Buf: never free it
    BOOLEAN         Enabled;           // brightness interface offered this start (Device Parameters\EpiBrightness)
    BOOLEAN         PanelPowerEnabled; // W-7b-1: DCS DISPLAY_OFF/SLEEP_IN on Monitor D3 (Device Parameters\EpiPanelPower, default 1)
    BOOLEAN         PanelOff;          // TRUE while panel is in DISPLAY_OFF / SLEEP_IN
    UCHAR           Percent;           // last value set through the interface
    ULONG           Level;             // last level sent (or cached while PanelOff)
    ULONG           Sends;
    ULONG           Fails;
    ULONG           PowerOffs;
    ULONG           PowerOns;
    ULONG           PowerFails;
    ULONG           LastCtrlOnWake;    // DSI_CTRL snapshot on Monitor/Adapter D0 wake
    // Refresh rate (epi_dsi_refresh.inc). RefreshMode is Device Parameters\EpiDynamicRefresh; 0 also when not started.
    ULONG           RefreshMode;       // 0 = 60 Hz only, 1 = the rates the link can carry, 2 = all rates (this start only)
    ULONG           RefreshMask;       // EPI_REFRESH_* offered to Windows
    ULONG           ActiveRefreshHz;   // rate Windows uses (sent by the wake sequence while PanelOff)
    ULONG           PanelRefreshHz;    // rate last sent to the panel, 0 = unknown (timeout)
    ULONG           RefreshSwitches;
    ULONG           RefreshFails;
    BOOLEAN         PageDirty;         // panel may still be on register page 0x40
    ULONG           LinkKhz;           // DSI bit clock per lane, 0 = not readable
    ULONG           TransferUs;        // time to send one frame at LinkKhz
    ULONG           LinkMask;          // EPI_REFRESH_* that fit into the TE period
    ULONG           Lines;
    // Link speed-up (epi_dsi_boost.hxx)
    ULONG           BoostStatus;       // EPI_BOOST_*
    ULONG           BoostStep;
    ULONG           BoostDetail;
    ULONG           MdpKhz;            // MDP core clock, 0 = unknown
    ULONG           PllOutDiv;
    ULONG           PeriodUs;          // measured at start: frame period,
    ULONG           MeasuredUs;        // and time to send one frame
    volatile ULONG* Tear;              // INTF1 SYNC_CONFIG_VSYNC (read-write)
    ULONG           TeConfig;          // its last value
    ULONG           TeWrites;
    ULONG           LastIdleUs;
    ULONG           LastDoneUs;
    NTSTATUS        LastStatus;
    // Milestone C0: FOD Global HBM (0x51 0x0F 0xFE) brightness preservation & 10 s safety watchdog
    EPI_FOD_HBM_STATE FodHbm;
} EPI_DSI;

// StartDevice: maps DSI0 and allocates the DMA page; checks the controller state (Ready). StopDevice: EpiDsiStop.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiStart(_Out_ EPI_DSI* pDsi, _In_ const EPI_HW_RESOURCES* pRes);
// Puts the panel back to 60 Hz. A boosted link stays at 687 Mbit/s, which carries 60 Hz as well.
_IRQL_requires_(PASSIVE_LEVEL) VOID EpiDsiStop(_Inout_ EPI_DSI* pDsi);
// Sends one brightness command (serialized). Cached if PanelOff and replayed on wake.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiSendBrightness(_Inout_ EPI_DSI* pDsi, ULONG Level);
// Milestone C0: FOD Global HBM (DCS 0x51 0x0F 0xFE) with saved user brightness and 10 s safety watchdog.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiSetFodHbm(_Inout_ EPI_DSI* pDsi, BOOLEAN Enable);
// Polls the C0 FOD HBM 10 s OLED burn-in safety watchdog and restores saved user brightness if expired.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiCheckFodHbmWatchdog(_Inout_ EPI_DSI* pDsi);
// W-7b-1: Visionox RM692E5 panel power control via DSI0 DCS short writes (0x28/0x10 off, 0x11/0x51/0x29 on).
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiSetPanelPower(_Inout_ EPI_DSI* pDsi, BOOLEAN On);
// After EpiDsiStart returned success and before the first flip: reads and measures the link (LinkKhz, TransferUs, LinkMask,
// MdpKhz). Also carries out a request in Device Parameters\EpiDsiBoost (0 = none, 1 = once, 2 = every start)
// to double the link rate; without a request nothing is written to the hardware. Takes about 0.1 s, a boost about 0.5 s.
_IRQL_requires_(PASSIVE_LEVEL) VOID EpiDsiAuditLink(_Inout_ EPI_DSI* pDsi, _In_ const EPI_HW_RESOURCES* pRes,
                                                    _In_ HANDLE hParams, _In_ HANDLE hDiag);
// After EpiDsiAuditLink. Mode: see RefreshMode. Sets RefreshMask.
_IRQL_requires_(PASSIVE_LEVEL) VOID EpiDsiStartRefresh(_Inout_ EPI_DSI* pDsi, _In_ const EPI_HW_RESOURCES* pRes, ULONG Mode);
// Panel refresh rate, 60 / 90 / 120 (DCS FE 40, BD xx, FE 00). NOT_SUPPORTED when the rate is not in RefreshMask.
// While PanelOff only the value is kept. Blocks for up to about 100 ms.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiSetRefreshRate(_Inout_ EPI_DSI* pDsi, ULONG Hz);
// Diagnostic snapshot of DSI_CTRL (0 if unmapped).
_IRQL_requires_(PASSIVE_LEVEL) ULONG EpiDsiReadCtrl(_In_ const EPI_DSI* pDsi);
// 0..100 % -> EPI_BL_MIN_LEVEL..EPI_BL_MAX_LEVEL
ULONG EpiDsiPercentToLevel(UCHAR Percent);

// DxgkDdiQueryInterface for GUID_DEVINTERFACE_BRIGHTNESS (v1) and GUID_DEVINTERFACE_BRIGHTNESS_2 (v2).
// Context is the BASIC_DISPLAY_DRIVER; callbacks go through BASIC_DISPLAY_DRIVER::EpiBrightnessSet/Get.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiBrightnessQueryInterface(_In_ PVOID Context, _Inout_ PQUERY_INTERFACE pQi);
