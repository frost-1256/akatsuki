// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - DSI0 DCS brightness (WP2b-5). New file, not derived from KMDOD.
#pragma once
// Include after BDD.hxx and epi_hw.hxx.
#include "epi_refresh.hxx"
#include "epi_mdss_snap.hxx"
#include "epi_dsi_cold.hxx"
#include "epi_pofx.hxx"

#ifdef _KERNEL_MODE
// Non-paged atomic MDSS power guard (defined in epi_vsync.cxx).
// Anti-SError invariant: while MdssPowered == 0 (GDSC collapsed), ZERO code paths may touch 0x0AE00000..0x0AEFFFFF.
extern EPI_MDSS_POWER_GUARD g_EpiMdssGuard;
#endif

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
    KMUTEX          Lock;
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
    EPI_FOD_HBM_STATE  FodHbm;
    // Milestone C (W-7b-2): Golden MDSS snapshot (non-paged heap, NEVER on stack) & PoFx deep-standby state
    ULONGLONG          MdpBasePa;       // Cached MDP_REGS physical base (0x0AE00000)
    ULONG              MdpLength;       // Cached MDP_REGS length (0x200000)
    EPI_MDSS_SNAPSHOT* MdssSnap;        // Non-paged pool allocation captured in StartDevice after DSI boost
    ULONG              MdssSnapStatus;  // EPI_MDSS_* status from last golden snapshot capture
    BOOLEAN            ColdWakeOwner;   // TRUE only under Lock during R5 cold panel init after R1 verified GDSC ON
    BOOLEAN            VsyncWasEnabled; // Saved at T2 so R7 re-arms VSync cleanly
    EPI_POFX_STATE     Pofx;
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
// Diagnostic snapshot of DSI_CTRL (0 if unmapped or MDSS unpowered).
_IRQL_requires_(PASSIVE_LEVEL) ULONG EpiDsiReadCtrl(_In_ const EPI_DSI* pDsi);
// 0..100 % -> EPI_BL_MIN_LEVEL..EPI_BL_MAX_LEVEL
ULONG EpiDsiPercentToLevel(UCHAR Percent);

#ifdef _KERNEL_MODE
// Milestone C (W-7b-2): Capture golden MDSS/DPU/DSC/DSI0/PHY/PLL snapshot into non-paged pDsi->MdssSnap.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiCaptureGoldenSnapshot(_Inout_ EPI_DSI* pDsi,
                                                                    _In_ const EPI_HW_RESOURCES* pRes,
                                                                    _In_opt_ HANDLE hDiag);
// Persists Mode/Strikes/InProgress to Device Parameters (and telemetry to EpiDiag if open).
_IRQL_requires_(PASSIVE_LEVEL) BOOLEAN EpiDsiPersistDeepStandby(_In_opt_ PVOID Pdo, _In_ const EPI_POFX_STATE* pPofx);
// Executes T3-T6 teardown + boot-strike persistence + atomic MdssPowered=0 barrier + ISR sync.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiEnterDeepStandby(_Inout_ EPI_DSI* pDsi,
                                                               _In_opt_ const DXGKRNL_INTERFACE* pDxgk,
                                                               _In_opt_ PVOID Pdo);
// Executes R1-R7 cold re-init (GDSC poll, PHY/PLL, DSI LP11, GPIO 44 reset, 106 DCS cmds, MDP replay, >=2 frames, MdssPowered=1).
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiExitDeepStandby(_Inout_ EPI_DSI* pDsi, _In_opt_ PVOID Pdo,
                                                              ULONG LiveSrc0Addr);
// PoFx DxgkDdiSetPowerComponentFState dispatcher wired to Enter/Exit/Persist callbacks.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiDsiHandlePofxFState(_Inout_ EPI_DSI* pDsi,
                                                               _In_opt_ const DXGKRNL_INTERFACE* pDxgk,
                                                               _In_opt_ PVOID Pdo,
                                                               ULONG ComponentIndex, ULONG FState);
#endif

// DxgkDdiQueryInterface for GUID_DEVINTERFACE_BRIGHTNESS (v1) and GUID_DEVINTERFACE_BRIGHTNESS_2 (v2).
// Context is the BASIC_DISPLAY_DRIVER; callbacks go through BASIC_DISPLAY_DRIVER::EpiBrightnessSet/Get.
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS EpiBrightnessQueryInterface(_In_ PVOID Context, _Inout_ PQUERY_INTERFACE pQi);
