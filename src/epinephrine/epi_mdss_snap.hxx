// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Milestone C (W-7b-2): Golden MDSS / DPU 7.2 / DSC 1.2 / DSI0 PHY+PLL Snapshot
// and Atomic MDSS Power Guard.
//
// Kernel-safe, zero-FP, zero-CRT header: identical capture, replay, and power-guard logic compiles into
// Epinephrine.sys (ARM64 WDK) and host unit tests (tools/edid_test/mdss_cold_test.cxx) via injectable MMIO callbacks.
//
// Hardware register offsets verified against SM7325 (spacewar) ground truth:
//   - spacewar.dts (qcom,mdss_mdp@ae00000, clock-controller@af00000)
//   - live Nothing Phone (1) MdssSnap_chk1.txt
//   - dispcc-sc7280.c, dsi_phy_hw_v4_0.c, dsi_pll_5nm.c, dsi_ctrl_reg.h, sde_hw_*.c
//   - epi_dsi_regs.hxx, epi_w4b.hxx, epi_refresh.hxx
#pragma once

#include "epi_dsi_regs.hxx"
#include "epi_refresh.hxx"

#if defined(_MSC_VER)
#include <intrin.h>
#endif

// ---- Status / Error Codes (zero WDK dependency) ----
#define EPI_MDSS_OK                     0u
#define EPI_MDSS_ERR_INVALID_ARG        1u
#define EPI_MDSS_ERR_GDSC_OFF           2u
#define EPI_MDSS_ERR_GDSC_TIMEOUT       3u
#define EPI_MDSS_ERR_SNAP_INVALID       4u
#define EPI_MDSS_ERR_PLL_TIMEOUT        5u
#define EPI_MDSS_ERR_LP11_TIMEOUT       6u
#define EPI_MDSS_ERR_IDLE_TIMEOUT       7u
#define EPI_MDSS_ERR_RCG_TIMEOUT        8u

// ---- SM7325 TLMM Panel Reset GPIO Constants (qcom,yupik-pinctrl) ----
// Parent pinctrl@f000000; live-proven SM7325 pin tile starts at 0x0F100000 (spacewar-woa/docs/specs/README.md):
//   GPIO n CTL = 0x0F100000 + n * 0x1000 (+0x00), IN_OUT = +0x04.
//   RM692E5 Reset GPIO = 44 (0x2C) -> 0x0F12C000.
#define EPI_TLMM_TILE_PA_BASE           0x0F100000ULL
#define EPI_TLMM_PIN_STRIDE             0x1000ULL
#define EPI_TLMM_GPIO_MAX               200u
#define EPI_TLMM_GPIO_CTL               0x00u   // [1:0]=pull, [5:2]=func_sel(0=GPIO), [8:6]=drv, [9]=OE(0x200)
#define EPI_TLMM_GPIO_IN_OUT            0x04u   // [0]=IN, [1]=OUT(0x2)
#define EPI_TLMM_CTL_FUNC_MASK          0x0000003Cu
#define EPI_TLMM_CTL_OE                 0x00000200u
#define EPI_TLMM_IO_OUT                 0x00000002u
#define EPI_PANEL_RESET_GPIO_SPACEWAR   44u

// RM692E5 hardware reset timings (dtb_rm692e5_node.txt:25 <1 10, 0 1, 1 32>; PCFG 2 ms low pulse)
#define EPI_PANEL_T6_RESET_LOW_MS       2u
#define EPI_PANEL_R4_HIGH1_MS           10u
#define EPI_PANEL_R4_LOW_MS             2u
#define EPI_PANEL_R4_HIGH2_MS           32u

inline unsigned long long EpiTlmmPinPhysAddr(unsigned int Gpio)
{
    return (Gpio < EPI_TLMM_GPIO_MAX)
        ? (EPI_TLMM_TILE_PA_BASE + static_cast<unsigned long long>(Gpio) * EPI_TLMM_PIN_STRIDE)
        : 0ULL;
}

typedef void (*EpiGpioSetFn)(void* Ctx, unsigned int Gpio, unsigned int High);
typedef void (*EpiDelayMsFn)(void* Ctx, unsigned int Ms);

// Step T6: Assert panel reset GPIO LOW before GDSC collapse to prevent back-powering via LDO12_C/LDO13_C.
inline bool EpiPanelAssertResetLow(unsigned int Gpio, EpiGpioSetFn SetFn, EpiDelayMsFn DelayMsFn, void* Ctx)
{
    if (Gpio >= EPI_TLMM_GPIO_MAX || SetFn == nullptr) { return false; }
    SetFn(Ctx, Gpio, 0u);
    if (DelayMsFn != nullptr) { DelayMsFn(Ctx, EPI_PANEL_T6_RESET_LOW_MS); }
    return true;
}

// Step R4: RM692E5 hardware reset pulse sequence: HIGH 10 ms -> LOW 2 ms -> HIGH 32 ms.
inline bool EpiPanelRunResetSequence(unsigned int Gpio, EpiGpioSetFn SetFn, EpiDelayMsFn DelayMsFn, void* Ctx)
{
    if (Gpio >= EPI_TLMM_GPIO_MAX || SetFn == nullptr) { return false; }
    SetFn(Ctx, Gpio, 1u);
    if (DelayMsFn != nullptr) { DelayMsFn(Ctx, EPI_PANEL_R4_HIGH1_MS); }
    SetFn(Ctx, Gpio, 0u);
    if (DelayMsFn != nullptr) { DelayMsFn(Ctx, EPI_PANEL_R4_LOW_MS); }
    SetFn(Ctx, Gpio, 1u);
    if (DelayMsFn != nullptr) { DelayMsFn(Ctx, EPI_PANEL_R4_HIGH2_MS); }
    return true;
}

// ---- Physical Bases & Block IDs (SM7325 / spacewar) ----
#define EPI_MDSS_PA_BASE                0x0AE00000ULL
#define EPI_MDSS_DISPCC_PA_BASE         0x0AF00000ULL

#define EPI_MDSS_BLK_WRAP               0u   // 0x0AE00000 (MDSS wrapper)
#define EPI_MDSS_BLK_MDP_TOP            1u   // 0x0AE01000 (DPU 7.2 MDP top, spacewar.dts qcom,sde-off = 0x1000)
#define EPI_MDSS_BLK_VIG0               2u   // 0x0AE05000 (SSPP VIG0, epi_w4b.hxx + spacewar.dts)
#define EPI_MDSS_BLK_CTL0               3u   // 0x0AE16000 (CTL0, epi_w4b.hxx + spacewar.dts)
#define EPI_MDSS_BLK_INTF1              4u   // 0x0AE36000 (INTF1 DSI cmd, epi_dsi_regs.hxx + spacewar.dts)
#define EPI_MDSS_BLK_LM0                5u   // 0x0AE45000 (LM0, spacewar.dts qcom,sde-mixer-off = 0x45000)
#define EPI_MDSS_BLK_PP0                6u   // 0x0AE6A000 (PINGPONG0, spacewar.dts qcom,sde-pp-off = 0x6A000)
#define EPI_MDSS_BLK_DSC0               7u   // 0x0AE81000 (DSC0 DPU 7.2 / DSC 1.2: enc +0x100, ctl +0xF00)
#define EPI_MDSS_BLK_DSI0_CTRL          8u   // 0x0AE94000 (DSI0 controller 6G v2.5)
#define EPI_MDSS_BLK_DSI0_PHY           9u   // 0x0AE94400 (DSI0 PHY v4.1)
#define EPI_MDSS_BLK_DSI0_PLL           10u  // 0x0AE94900 (DSI0 5 nm PLL)
#define EPI_MDSS_BLK_DISP_CC            11u  // 0x0AF00000 (DISP_CC sc7280/yupik)
#define EPI_MDSS_BLK_COUNT              12u

inline unsigned long long EpiMdssBlockPhysAddr(unsigned int Block)
{
    static const unsigned long long kBases[EPI_MDSS_BLK_COUNT] =
    {
        0x0AE00000ULL, // WRAP
        0x0AE01000ULL, // MDP_TOP
        0x0AE05000ULL, // VIG0
        0x0AE16000ULL, // CTL0
        0x0AE36000ULL, // INTF1
        0x0AE45000ULL, // LM0
        0x0AE6A000ULL, // PP0
        0x0AE81000ULL, // DSC0
        0x0AE94000ULL, // DSI0_CTRL
        0x0AE94400ULL, // DSI0_PHY
        0x0AE94900ULL, // DSI0_PLL
        0x0AF00000ULL, // DISP_CC
    };
    return (Block < EPI_MDSS_BLK_COUNT) ? kBases[Block] : 0ULL;
}

// ---- Additional Hardware Register Offsets (supplementing epi_dsi_regs.hxx) ----

// DISP_CC (0x0AF00000, dispcc-sc7280.c)
#define EPI_DISPCC_MDSS_CORE_GDSCR      0x1004u
#define EPI_DISPCC_GDSCR_PWR_ON         0x80000000u
#define EPI_DISPCC_PCLK0_CMD            0x1078u
#define EPI_DISPCC_PCLK0_CFG            0x107Cu
#define EPI_DISPCC_PCLK0_M              0x1080u
#define EPI_DISPCC_PCLK0_N              0x1084u
#define EPI_DISPCC_PCLK0_D              0x1088u
#define EPI_DISPCC_MDP_CMD              0x1090u
#define EPI_DISPCC_BYTE0_CMD            0x10D8u
#define EPI_DISPCC_BYTE0_CFG            0x10DCu
#define EPI_DISPCC_ESC0_CMD             0x10F4u
#define EPI_DISPCC_ESC0_CFG             0x10F8u

// DSI0 Controller extra offsets (0x0AE94000, dsi_ctrl_reg.h)
#define EPI_DSI_CMD_MODE_DMA_CTRL       0x03Cu
#define EPI_DSI_CMD_MODE_MDP_CTRL       0x040u
#define EPI_DSI_CMD_MODE_DCS_CTRL       0x044u
#define EPI_DSI_LANE_SWAP_CTRL          0x0B0u
#define EPI_DSI_LP_TIMER_CTRL           0x0B8u
#define EPI_DSI_HS_TIMER_CTRL           0x0BCu
#define EPI_DSI_EOT_PACKET              0x0C8u
#define EPI_DSI_EOT_PACKET_CTRL         0x0CCu
#define EPI_DSI_ERR_INT_MASK0           0x10Cu
#define EPI_DSI_CMD_MODE_MDP_CTRL2      0x1B8u
#define EPI_DSI_CMD_COMP_CTRL           0x2A8u
#define EPI_DSI_CMD_COMP_CTRL2          0x2ACu
#define EPI_DSI_CMD_COMP_CTRL3          0x2B0u

// DSI0 PHY v4.1 extra offsets (0x0AE94400, dsi_phy_hw_v4_0.c)
#define EPI_PHY_GLBL_CTRL               0x018u
#define EPI_PHY_CTRL1                   0x028u
#define EPI_PHY_CTRL2                   0x02Cu
#define EPI_PHY_LANE_CFG0               0x034u
#define EPI_PHY_LANE_CFG1               0x038u
#define EPI_PHY_DPHY_SOT                0x040u
#define EPI_PHY_LANE_CTRL1              0x0A4u
#define EPI_PHY_LANE_CTRL2              0x0A8u
#define EPI_PHY_LANE_CTRL3              0x0ACu
#define EPI_PHY_LANE_CTRL4              0x0B0u
#define EPI_PHY_HSTX_STR_CTRL0          0x0ECu
#define EPI_PHY_HSTX_STR_CTRL1          0x0F0u
#define EPI_PHY_RESCODE_TOP             0x0F4u
#define EPI_PHY_RESCODE_BOT             0x0F8u
#define EPI_PHY_RESCODE_MID             0x0FCu
#define EPI_PHY_LPTX_STR_CTRL           0x100u
#define EPI_PHY_PEMPH_CTRL0             0x104u
#define EPI_PHY_PEMPH_CTRL1             0x108u
#define EPI_PHY_STR_SWI_CAL_SEL         0x10Cu
#define EPI_PHY_VREG_CTRL1              0x110u
#define EPI_PHY_CTRL4                   0x114u

// DPU 7.2 VIG0 / CTL0 / INTF1 key offsets
#define EPI_VIG0_SRC0_ADDR              0x014u
#define EPI_VIG0_BOOT_FB_PA             0xE1000000u
#define EPI_CTL0_FLUSH                  0x018u
#define EPI_CTL0_DSC_ACTIVE             0x0E8u
#define EPI_CTL0_INTF_ACTIVE            0x0F4u
#define EPI_CTL0_DSC_FLUSH              0x104u
#define EPI_CTL0_INTF_FLUSH             0x110u
#define EPI_CTL0_FLUSH_VIG0             (1u << 0)
#define EPI_CTL0_FLUSH_LM0              (1u << 6)
#define EPI_CTL0_FLUSH_CTL              (1u << 17)
#define EPI_CTL0_FLUSH_INTF1            (1u << 30)
#define EPI_CTL0_FLUSH_PIPELINE         (EPI_CTL0_FLUSH_VIG0 | EPI_CTL0_FLUSH_LM0 | EPI_CTL0_FLUSH_CTL | EPI_CTL0_FLUSH_INTF1)
#define EPI_INTF1_INTR_EN               0x1C0u
#define EPI_PP0_SYNC_CONFIG_VSYNC       0x004u

// ---- Register Offset Tables (Config Registers Only; Skips RO Status & W1C/SW_RESET) ----

// DSI0 PHY v4.1 common config registers (37 regs)
static const unsigned short g_EpiSnapPhyCmnOffs[] =
{
    0x010u, // CLK_CFG0
    0x014u, // CLK_CFG1 (written gated until PLL locks)
    0x018u, // GLBL_CTRL
    0x01Cu, // RBUF_CTRL (toggled 0->1 after PLL lock)
    0x020u, // VREG_CTRL_0
    0x024u, // CMN_CTRL_0
    0x028u, // CMN_CTRL_1
    0x02Cu, // CMN_CTRL_2
    0x030u, // CMN_CTRL_3
    0x034u, // LANE_CFG0
    0x038u, // LANE_CFG1
    0x03Cu, // PLL_CNTRL (written 1 after PLL config)
    0x040u, // DPHY_SOT
    0x0A0u, 0x0A4u, 0x0A8u, 0x0ACu, 0x0B0u, // LANE_CTRL0..4
    0x0B4u, 0x0B8u, 0x0BCu, 0x0C0u, 0x0C4u, 0x0C8u, 0x0CCu, // TIMING_CTRL_0..6
    0x0D0u, 0x0D4u, 0x0D8u, 0x0DCu, 0x0E0u, 0x0E4u, 0x0E8u, // TIMING_CTRL_7..13
    0x0ECu, 0x0F0u, // HSTX_STR_CTRL_0..1
    0x0F4u, 0x0F8u, 0x0FCu, // RESCODE_OFFSET_{TOP,BOT,MID}
    0x100u, 0x104u, 0x108u, 0x10Cu, // LPTX_STR, PEMPH_0..1, STR_SWI_CAL_SEL
    0x110u, // VREG_CTRL_1
    0x114u, // CMN_CTRL_4
};
#define EPI_SNAP_PHY_CMN_COUNT ((unsigned int)(sizeof(g_EpiSnapPhyCmnOffs) / sizeof(g_EpiSnapPhyCmnOffs[0])))

// DSI0 PHY v4.1 per-lane registers: 5 lanes (0..3 data + 4 clock) x 7 regs = 35 regs
static const unsigned short g_EpiSnapPhyLaneOffs[] =
{
    0x200u, 0x204u, 0x208u, 0x20Cu, 0x210u, 0x214u, 0x218u, // Lane 0
    0x280u, 0x284u, 0x288u, 0x28Cu, 0x290u, 0x294u, 0x298u, // Lane 1
    0x300u, 0x304u, 0x308u, 0x30Cu, 0x310u, 0x314u, 0x318u, // Lane 2
    0x380u, 0x384u, 0x388u, 0x38Cu, 0x390u, 0x394u, 0x398u, // Lane 3
    0x400u, 0x404u, 0x408u, 0x40Cu, 0x410u, 0x414u, 0x418u, // Clock Lane (4)
};
#define EPI_SNAP_PHY_LANE_COUNT ((unsigned int)(sizeof(g_EpiSnapPhyLaneOffs) / sizeof(g_EpiSnapPhyLaneOffs[0])))

// DSI0 5 nm PLL config registers (0x0AE94900, dsi_pll_5nm.c)
static const unsigned short g_EpiSnapPllOffs[] =
{
    0x000u, 0x004u, 0x008u, 0x00Cu, 0x010u, 0x014u, 0x018u, 0x01Cu, // ANALOG_CONTROLS_1..5 & INT_LOOP
    0x020u, 0x024u, 0x028u, 0x02Cu, 0x030u, // DSM_DIV, FEEDBACK_DIV, SYSTEM_MUXES(SYSCLK_EN_SEL), FREQ_UPD_OVR, CMODE
    0x034u, 0x038u, 0x03Cu, 0x040u, 0x044u, // PSM, RSM, VCO_TUNE_MAP(KVCO), PLL_CNTRL, CALIBRATION
    0x048u, 0x04Cu, 0x050u, 0x054u, 0x058u, 0x05Cu, 0x060u, // BAND_SEL timers/min/max/pfilt/ifilt
    0x064u, 0x068u, 0x06Cu, 0x070u, 0x074u, // BAND_SEL settings 2..4, icode high/low
    0x078u, 0x07Cu, 0x080u, 0x084u, 0x088u, 0x08Cu, // FREQ_DETECT
    0x090u, 0x094u, 0x098u, 0x09Cu, 0x0A0u, 0x0A4u, 0x0A8u, 0x0ACu, // PFILT, IFILT, GAIN(CP_CTRL), ICODE, LOCKDET, OUTDIV, FASTLOCK
    0x0B8u, 0x0BCu, 0x0C4u, 0x0C8u, // CORE_OVR, CORE_IN_OVR, DIGITAL_TIMERS 1..2
    0x0CCu, 0x0D0u, 0x0D4u, 0x0D8u, 0x0DCu, // DEC/FRAC_START_0 + MUXES
    0x0E0u, 0x0E4u, 0x0E8u, 0x0ECu, // DEC_START_1, FRAC_START_{LOW,MID,HIGH}_1
    0x0F0u, 0x0F4u, 0x0F8u, 0x0FCu, // DEC_START_2, FRAC_START_{LOW,MID,HIGH}_2
    0x100u, 0x104u, 0x108u, 0x10Cu, 0x110u, 0x114u, 0x118u, 0x11Cu, // MASH & SSC_0
    0x120u, 0x124u, 0x128u, 0x12Cu, 0x130u, 0x134u, // SSC_1
    0x138u, 0x13Cu, 0x140u, 0x144u, 0x148u, 0x14Cu, 0x150u, // SSC_2 & SSC_CONTROL
    0x154u, 0x158u, 0x15Cu, 0x160u, 0x164u, 0x168u, 0x16Cu, // OUTDIV_RATE, LOCKDET_RATE, PROP_GAIN_RATE, BAND_SEL_RATE
    0x170u, 0x174u, 0x178u, 0x17Cu, 0x180u, // INT_GAIN_IFILT, FL_INT_GAIN_PFILT, FASTLOCK_EN_BAND
    0x190u, 0x194u, 0x198u, 0x19Cu, 0x1A0u, 0x1A4u, 0x1A8u, // LOCK_OVR/DELAY/MIN, CLOCK_INVERTERS, SPARE, BIAS_1..2
    0x1D0u, 0x214u, // MISC_CONFIG, VCO_CONFIG
};
#define EPI_SNAP_PLL_COUNT ((unsigned int)(sizeof(g_EpiSnapPllOffs) / sizeof(g_EpiSnapPllOffs[0])))

// DSI0 Controller config registers (0x0AE94000, dsi_ctrl_reg.h)
static const unsigned short g_EpiSnapDsiCtrlOffs[] =
{
    0x004u, // DSI_CTRL (written last, after soft-reset)
    0x03Cu, // COMMAND_MODE_DMA_CTRL
    0x040u, // COMMAND_MODE_MDP_CTRL
    0x044u, // COMMAND_MODE_MDP_DCS_CMD_CTRL
    0x058u, // STREAM0_CTRL
    0x05Cu, // STREAM0_TOTAL
    0x084u, // TRIG_CTRL
    0x0ACu, // LANE_CTRL
    0x0B0u, // LANE_SWAP_CTRL
    0x0B8u, // LP_TIMER_CTRL
    0x0BCu, // HS_TIMER_CTRL
    0x0C4u, // CLKOUT_TIMING_CTRL
    0x0C8u, // EOT_PACKET
    0x0CCu, // EOT_PACKET_CTRL
    0x10Cu, // ERR_INT_MASK0
    0x11Cu, // CLK_CTRL
    0x1B8u, // COMMAND_MODE_MDP_CTRL2
    0x2A8u, // COMMAND_COMPRESSION_MODE_CTRL
    0x2ACu, // COMMAND_COMPRESSION_MODE_CTRL2
    0x2B0u, // COMMAND_COMPRESSION_MODE_CTRL3
};
#define EPI_SNAP_DSI_CTRL_COUNT ((unsigned int)(sizeof(g_EpiSnapDsiCtrlOffs) / sizeof(g_EpiSnapDsiCtrlOffs[0])))

// MDP_TOP (0x0AE01000, spacewar.dts + MdssSnap_chk1.txt)
static const unsigned short g_EpiSnapMdpTopOffs[] =
{
    0x144u, // UBWC_STATIC
    0x150u, // UBWC_CTRL_2
    0x154u, // UBWC_PREDICTION_MODE
    0x2ACu, 0x2B4u, 0x2BCu, 0x2C4u, // CLK_CTRL1..4
    0x3A8u, 0x3B0u, 0x3B8u, 0x3D0u, 0x3E0u, 0x3E4u, // CLK_CTRL5..10
    0x450u, // DCE_SEL
};
#define EPI_SNAP_MDP_TOP_COUNT ((unsigned int)(sizeof(g_EpiSnapMdpTopOffs) / sizeof(g_EpiSnapMdpTopOffs[0])))

// VIG0 (0x0AE05000, sde_hw_sspp.c)
static const unsigned short g_EpiSnapVig0Offs[] =
{
    0x000u, // SRC_SIZE
    0x008u, // SRC_XY
    0x00Cu, // OUT_SIZE
    0x010u, // OUT_XY
    0x014u, // SRC0_ADDR (patched on restore to live primary PA!)
    0x018u, 0x01Cu, 0x020u, // SRC1..3_ADDR
    0x024u, 0x028u, // YSTRIDE0..1
    0x030u, // SRC_FORMAT
    0x034u, // SRC_UNPACK_PATTERN
    0x038u, // SRC_OP_MODE
    0x03Cu, // SRC_CONSTANT_COLOR
    0x044u, // UBWC_STATIC_CTRL
    0x048u, // FETCH_CONFIG
    0x060u, 0x064u, 0x068u, 0x06Cu, // DANGER_LUT, SAFE_LUT, CREQ_LUT, QOS_CTRL
    0x074u, 0x078u, // CREQ_LUT_0..1
    0x100u, 0x104u, 0x108u, // SW_PIX_EXT_C0
    0x110u, 0x114u, 0x118u, // SW_PIX_EXT_C1C2
    0x120u, 0x124u, 0x128u, // SW_PIX_EXT_C3
    0x134u, // CDP_CNTL
};
#define EPI_SNAP_VIG0_COUNT ((unsigned int)(sizeof(g_EpiSnapVig0Offs) / sizeof(g_EpiSnapVig0Offs[0])))

// LM0 (0x0AE45000, sde_hw_lm.c)
static const unsigned short g_EpiSnapLm0Offs[] =
{
    0x000u, // LM_OP_MODE
    0x004u, // LM_OUT_SIZE
    0x008u, // LM_BORDER_COLOR_0
    0x010u, // LM_BORDER_COLOR_1
    0x020u, // LM_BLEND0_OP
    0x024u, // LM_BLEND0_CONST_ALPHA
    0x028u, // LM_BLEND0_BG_ALPHA
};
#define EPI_SNAP_LM0_COUNT ((unsigned int)(sizeof(g_EpiSnapLm0Offs) / sizeof(g_EpiSnapLm0Offs[0])))

// PINGPONG0 (0x0AE6A000, sde_hw_pingpong.c)
static const unsigned short g_EpiSnapPp0Offs[] =
{
    0x000u, // PP_TEAR_CHECK_EN
    0x004u, // PP_SYNC_CONFIG_VSYNC
    0x0A0u, // PP_DSC_MODE
    0x0ACu, // PP_DCE_DATA_IN_SWAP
    0x0C8u, // PP_DCE_DATA_OUT_SWAP
    0x0E0u, // PP_DITHER
};
#define EPI_SNAP_PP0_COUNT ((unsigned int)(sizeof(g_EpiSnapPp0Offs) / sizeof(g_EpiSnapPp0Offs[0])))

// DSC0 (0x0AE81000, DPU 7.2 / DSC 1.2: common +0x000, enc +0x100 incl. all 15 RC tables, ctl +0xF00)
static const unsigned short g_EpiSnapDsc0Offs[] =
{
    0x000u, // DSC_CMN_MAIN_CNF
    0x100u, // ENC_DF_CTRL
    0x130u, // DSC_MAIN_CONF
    0x134u, // DSC_PICTURE_SIZE
    0x138u, // DSC_SLICE_SIZE
    0x13Cu, // DSC_MISC_SIZE
    0x140u, // DSC_HRD_DELAYS
    0x144u, // DSC_RC_SCALE
    0x148u, // DSC_RC_SCALE_INC_DEC
    0x14Cu, 0x150u, 0x154u, 0x158u, // DSC_RC_OFFSETS_1..4
    0x15Cu, // DSC_FLATNESS_QP
    0x160u, // DSC_RC_MODEL_SIZE
    0x164u, // DSC_RC_CONFIG
    0x168u, 0x16Cu, 0x170u, 0x174u, // DSC_RC_BUF_THRESH_0..3 (14 thresholds)
    0x178u, 0x17Cu, 0x180u, // DSC_RC_MIN_QP_0..2 (all 15 ranges)
    0x184u, 0x188u, 0x18Cu, // DSC_RC_MAX_QP_0..2 (all 15 ranges)
    0x190u, 0x194u, 0x198u, // DSC_RC_RANGE_BPG_OFFSETS_0..2 (all 15 ranges)
    0xF00u, // DSC_CTL
    0xF04u, // DSC_CFG
    0xF08u, // DSC_DATA_IN_SWAP
    0xF0Cu, // DSC_CLK_CTRL
};
#define EPI_SNAP_DSC0_COUNT ((unsigned int)(sizeof(g_EpiSnapDsc0Offs) / sizeof(g_EpiSnapDsc0Offs[0])))

// CTL0 (0x0AE16000, sde_hw_ctl.c)
static const unsigned short g_EpiSnapCtl0Offs[] =
{
    0x000u, // CTL_LAYER0
    0x014u, // CTL_TOP
    0x040u, // CTL_LAYER_EXT0
    0x0E4u, // CTL_MERGE_3D_ACTIVE
    0x0E8u, // CTL_DSC_ACTIVE
    0x0F4u, // CTL_INTF_ACTIVE
    0x0FCu, // CTL_FETCH_PIPE_ACTIVE
    0x134u, // CTL_INTF_MASTER
};
#define EPI_SNAP_CTL0_COUNT ((unsigned int)(sizeof(g_EpiSnapCtl0Offs) / sizeof(g_EpiSnapCtl0Offs[0])))

// INTF1 (0x0AE36000, sde_hw_intf.c)
static const unsigned short g_EpiSnapIntf1Offs[] =
{
    0x004u, // INTF_CONFIG
    0x060u, // INTF_CONFIG2
    0x090u, // INTF_PANEL_FORMAT
    0x0A8u, // INTF_FRAME_LINE_COUNT_EN
    0x1C0u, // INTF_INTR_EN (captured for reference; left masked until VSync re-arm)
    0x25Cu, // INTF_MUX
    0x280u, // INTF_TEAR_MDP_VSYNC_SEL
    0x284u, // INTF_TEAR_TEAR_CHECK_EN
    0x288u, // INTF_TEAR_SYNC_CONFIG_VSYNC (patched on restore for ActiveRefreshHz!)
    0x28Cu, // INTF_TEAR_SYNC_CONFIG_HEIGHT
    0x290u, // INTF_TEAR_SYNC_WRCOUNT
    0x294u, // INTF_TEAR_VSYNC_INIT_VAL
    0x298u, // INTF_TEAR_INT_COUNT_VAL
    0x29Cu, // INTF_TEAR_SYNC_THRESH
    0x2A0u, // INTF_TEAR_START_POS
    0x2A4u, // INTF_TEAR_RD_PTR_IRQ
    0x2A8u, // INTF_TEAR_WR_PTR_IRQ
    0x2B4u, // INTF_TEAR_AUTOREFRESH_CONFIG (written last in INTF1!)
};
#define EPI_SNAP_INTF1_COUNT ((unsigned int)(sizeof(g_EpiSnapIntf1Offs) / sizeof(g_EpiSnapIntf1Offs[0])))

// DISP_CC verification snapshot (0x0AF00000, dispcc-sc7280.c)
static const unsigned short g_EpiSnapDispCcOffs[] =
{
    0x1004u, // MDSS_CORE_GDSCR
    0x0000u, // PLL0_MODE
    0x0004u, // PLL0_L
    0x0040u, // PLL0_ALPHA
    0x1094u, // MDP_CFG
    0x10DCu, // BYTE0_CFG
    0x107Cu, // PCLK0_CFG
    0x1080u, // PCLK0_M
    0x1084u, // PCLK0_N
    0x1088u, // PCLK0_D
    0x10F8u, // ESC0_CFG
};
#define EPI_SNAP_DISPCC_COUNT ((unsigned int)(sizeof(g_EpiSnapDispCcOffs) / sizeof(g_EpiSnapDispCcOffs[0])))

// ---- Injectable MMIO Callbacks ----
typedef unsigned int (*EpiMmioRead32Fn)(void* Ctx, unsigned int Block, unsigned int Offset);
typedef void         (*EpiMmioWrite32Fn)(void* Ctx, unsigned int Block, unsigned int Offset, unsigned int Value);
typedef void         (*EpiDelayUsFn)(void* Ctx, unsigned int Microseconds);

struct EPI_MDSS_MMIO_OPS
{
    void*            Ctx;
    EpiMmioRead32Fn  Read32;
    EpiMmioWrite32Fn Write32;
    EpiDelayUsFn     DelayUs;
};

// ---- Golden MDSS Register Snapshot ----
#define EPI_MDSS_SNAPSHOT_VERSION 1u

struct EPI_MDSS_SNAPSHOT
{
    unsigned int Version;
    unsigned int Valid;
    unsigned int Lines;       // Active lines from DSI_STREAM0_TOTAL >> 16 (e.g. 2400)
    unsigned int WrapIntrEn;  // MDSS wrapper +0x10 snapshot (diagnostic)
    unsigned int PhyCmn[EPI_SNAP_PHY_CMN_COUNT];
    unsigned int PhyLane[EPI_SNAP_PHY_LANE_COUNT];
    unsigned int Pll[EPI_SNAP_PLL_COUNT];
    unsigned int DsiCtrl[EPI_SNAP_DSI_CTRL_COUNT];
    unsigned int MdpTop[EPI_SNAP_MDP_TOP_COUNT];
    unsigned int Vig0[EPI_SNAP_VIG0_COUNT];
    unsigned int Lm0[EPI_SNAP_LM0_COUNT];
    unsigned int Pp0[EPI_SNAP_PP0_COUNT];
    unsigned int Dsc0[EPI_SNAP_DSC0_COUNT];
    unsigned int Ctl0[EPI_SNAP_CTL0_COUNT];
    unsigned int Intf1[EPI_SNAP_INTF1_COUNT];
    unsigned int DispCc[EPI_SNAP_DISPCC_COUNT];
};

// ---- Internal Table Lookup Helper ----
inline unsigned int EpiSnapFindValue(const unsigned short* Offs, const unsigned int* Vals, unsigned int Count,
                                     unsigned int TargetOff, unsigned int Fallback)
{
    for (unsigned int i = 0; i < Count; ++i)
    {
        if (Offs[i] == TargetOff) { return Vals[i]; }
    }
    return Fallback;
}

inline void EpiSnapDelay(const EPI_MDSS_MMIO_OPS* Ops, unsigned int Us)
{
    if (Ops != nullptr && Ops->DelayUs != nullptr) { Ops->DelayUs(Ops->Ctx, Us); }
}

// ---- GDSC Power-On Verification ----
// Polls DISP_CC + 0x1004 (disp_cc_mdss_core_gdsc) bit 31 (PWR_ON == 1). Fail-closed on timeout.
inline unsigned int EpiMdssVerifyGdscOn(const EPI_MDSS_MMIO_OPS* Ops, unsigned int TimeoutUs)
{
    if (Ops == nullptr || Ops->Read32 == nullptr) { return EPI_MDSS_ERR_INVALID_ARG; }
    for (unsigned int us = 0; ; us += 50u)
    {
        if ((Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_MDSS_CORE_GDSCR) & EPI_DISPCC_GDSCR_PWR_ON) != 0u)
        {
            return EPI_MDSS_OK;
        }
        if (us >= TimeoutUs) { return EPI_MDSS_ERR_GDSC_TIMEOUT; }
        EpiSnapDelay(Ops, 50u);
    }
}

// ---- Capture Golden Snapshot (StartDevice, after DSI boost, before first flip) ----
inline unsigned int EpiMdssCaptureSnapshot(const EPI_MDSS_MMIO_OPS* Ops, EPI_MDSS_SNAPSHOT* OutSnap)
{
    if (Ops == nullptr || Ops->Read32 == nullptr || OutSnap == nullptr) { return EPI_MDSS_ERR_INVALID_ARG; }

    // Zero output struct without CRT memset.
    unsigned char* raw = reinterpret_cast<unsigned char*>(OutSnap);
    for (unsigned int i = 0; i < (unsigned int)sizeof(*OutSnap); ++i) { raw[i] = 0; }

    // Fail-closed: never touch 0x0AE00000..0x0AEFFFFF if MDSS core GDSC is OFF!
    if ((Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_MDSS_CORE_GDSCR) & EPI_DISPCC_GDSCR_PWR_ON) == 0u)
    {
        return EPI_MDSS_ERR_GDSC_OFF;
    }

    for (unsigned int i = 0; i < EPI_SNAP_DISPCC_COUNT; ++i)
        OutSnap->DispCc[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, g_EpiSnapDispCcOffs[i]);

    OutSnap->WrapIntrEn = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_WRAP, 0x010u);

    for (unsigned int i = 0; i < EPI_SNAP_PHY_CMN_COUNT; ++i)
        OutSnap->PhyCmn[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, g_EpiSnapPhyCmnOffs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_PHY_LANE_COUNT; ++i)
        OutSnap->PhyLane[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, g_EpiSnapPhyLaneOffs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_PLL_COUNT; ++i)
        OutSnap->Pll[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PLL, g_EpiSnapPllOffs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_DSI_CTRL_COUNT; ++i)
        OutSnap->DsiCtrl[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, g_EpiSnapDsiCtrlOffs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_MDP_TOP_COUNT; ++i)
        OutSnap->MdpTop[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_MDP_TOP, g_EpiSnapMdpTopOffs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_VIG0_COUNT; ++i)
        OutSnap->Vig0[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_VIG0, g_EpiSnapVig0Offs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_LM0_COUNT; ++i)
        OutSnap->Lm0[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_LM0, g_EpiSnapLm0Offs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_PP0_COUNT; ++i)
        OutSnap->Pp0[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_PP0, g_EpiSnapPp0Offs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_DSC0_COUNT; ++i)
        OutSnap->Dsc0[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSC0, g_EpiSnapDsc0Offs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_CTL0_COUNT; ++i)
        OutSnap->Ctl0[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_CTL0, g_EpiSnapCtl0Offs[i]);
    for (unsigned int i = 0; i < EPI_SNAP_INTF1_COUNT; ++i)
        OutSnap->Intf1[i] = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_INTF1, g_EpiSnapIntf1Offs[i]);

    const unsigned int streamTotal = EpiSnapFindValue(g_EpiSnapDsiCtrlOffs, OutSnap->DsiCtrl,
                                                      EPI_SNAP_DSI_CTRL_COUNT, DSI_STREAM0_TOTAL, 0u);
    OutSnap->Lines = streamTotal >> 16;
    OutSnap->Version = EPI_MDSS_SNAPSHOT_VERSION;
    OutSnap->Valid = 1u;
    return EPI_MDSS_OK;
}

// Alias matching tier8 spec naming.
inline unsigned int EpiMdssSnapshotCapture(const EPI_MDSS_MMIO_OPS* Ops, EPI_MDSS_SNAPSHOT* OutSnap)
{
    return EpiMdssCaptureSnapshot(Ops, OutSnap);
}

// ---- T4 + T5: Quiesce MDP/INTF1 & DSI0, then Disable DSI0 Controller & PHY/PLL ----
// Fail-closed: if INTF1/DSI0 does not become idle within IdleTimeoutUs, returns EPI_MDSS_ERR_IDLE_TIMEOUT
// without shutting down PHY/PLL while an HS transfer may still be active.
inline unsigned int EpiMdssTeardownDsiAndPhy(const EPI_MDSS_MMIO_OPS* Ops, unsigned int Lines,
                                             unsigned int IdleTimeoutUs)
{
    if (Ops == nullptr || Ops->Read32 == nullptr || Ops->Write32 == nullptr)
    {
        return EPI_MDSS_ERR_INVALID_ARG;
    }

    // T4: Disconnect external TE and stop autorefresh so no new command-mode frame begins.
    const unsigned int teCfg = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_INTF1, INTF_TE_CONFIG);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_INTF1, INTF_TE_CONFIG, teCfg & ~INTF_TE_EXTERNAL);
    const unsigned int autoRef = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_INTF1, INTF_AUTOREFRESH);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_INTF1, INTF_AUTOREFRESH, autoRef & ~INTF_AUTOREFRESH_ON);
    EpiSnapDelay(Ops, 2000u);

    // Wait for 5 consecutive idle samples (0.5 ms stable idle, matching EpiDsiStopFrames).
    unsigned int idleStreak = 0u;
    for (unsigned int us = 0u; us < IdleTimeoutUs && idleStreak < 5u; us += 100u)
    {
        const unsigned int wrLine = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_INTF1, INTF_WR_LINE) & 0xFFFFu;
        const unsigned int status0 = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_STATUS0);
        const unsigned int laneSt = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_LANE_STATUS);
        const bool lineIdle = (Lines == 0u) || (wrLine == 0u) || (wrLine >= Lines);
        const bool dsiIdle = ((status0 & DSI_STATUS0_ANY_BUSY) == 0u) &&
                             ((laneSt & DSI_LANES_STOPPED) == DSI_LANES_STOPPED);
        idleStreak = (lineIdle && dsiIdle) ? (idleStreak + 1u) : 0u;
        EpiSnapDelay(Ops, 100u);
    }
    if (idleStreak < 5u) { return EPI_MDSS_ERR_IDLE_TIMEOUT; }

    // T5: Disable DSI0 controller modes, gate PHY clocks, stop PLL, disable RBUF, power down PHY analog.
    const unsigned int dsiCtrl = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL, dsiCtrl & ~DSI_CTRL_MODES);
    const unsigned int clkCfg1 = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG1);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG1, clkCfg1 & ~DSI_PHY_CLKS_ON);
    EpiSnapDelay(Ops, 10u);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_PLL_CNTRL, 0u);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_RBUF_CTRL, 0u);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CTRL0, 0u);
    EpiSnapDelay(Ops, 10u);
    return EPI_MDSS_OK;
}

// ---- R2b: Verify / Restore DISP_CC BYTE0 / PCLK0 / ESC0 RCG Muxes After PLL Lock ----
// Performs ZERO writes to DISP_CC if PEP0 F0 exit already preserved the golden RCG mux values.
inline unsigned int EpiMdssRestoreDispCcMuxes(const EPI_MDSS_MMIO_OPS* Ops, const EPI_MDSS_SNAPSHOT* Snap,
                                              unsigned int UpdateTimeoutUs)
{
    if (Ops == nullptr || Ops->Read32 == nullptr || Ops->Write32 == nullptr || Snap == nullptr)
    {
        return EPI_MDSS_ERR_INVALID_ARG;
    }
    if (Snap->Valid == 0u || Snap->Version != EPI_MDSS_SNAPSHOT_VERSION) { return EPI_MDSS_ERR_SNAP_INVALID; }

    auto updateRcg = [&](unsigned int cmdOff, unsigned int cfgOff, bool hasMnd) -> unsigned int {
        const unsigned int wantCfg = EpiSnapFindValue(g_EpiSnapDispCcOffs, Snap->DispCc, EPI_SNAP_DISPCC_COUNT, cfgOff, 0u);
        if (wantCfg == 0u) { return EPI_MDSS_OK; }
        bool dirty = (Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, cfgOff) != wantCfg);
        if (hasMnd)
        {
            const unsigned int wantM = EpiSnapFindValue(g_EpiSnapDispCcOffs, Snap->DispCc, EPI_SNAP_DISPCC_COUNT, EPI_DISPCC_PCLK0_M, 0u);
            const unsigned int wantN = EpiSnapFindValue(g_EpiSnapDispCcOffs, Snap->DispCc, EPI_SNAP_DISPCC_COUNT, EPI_DISPCC_PCLK0_N, 0u);
            const unsigned int wantD = EpiSnapFindValue(g_EpiSnapDispCcOffs, Snap->DispCc, EPI_SNAP_DISPCC_COUNT, EPI_DISPCC_PCLK0_D, 0u);
            if (Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_M) != wantM ||
                Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_N) != wantN ||
                Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_D) != wantD)
            {
                Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_M, wantM);
                Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_N, wantN);
                Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_D, wantD);
                dirty = true;
            }
        }
        if (!dirty) { return EPI_MDSS_OK; }
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, cfgOff, wantCfg);
        const unsigned int cmd = Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, cmdOff);
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, cmdOff, cmd | 1u);
        for (unsigned int us = 0u; ; us += 10u)
        {
            if ((Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DISP_CC, cmdOff) & 1u) == 0u) { return EPI_MDSS_OK; }
            if (us >= UpdateTimeoutUs) { return EPI_MDSS_ERR_RCG_TIMEOUT; }
            EpiSnapDelay(Ops, 10u);
        }
    };

    unsigned int rc = updateRcg(EPI_DISPCC_BYTE0_CMD, EPI_DISPCC_BYTE0_CFG, false);
    if (rc != EPI_MDSS_OK) { return rc; }
    rc = updateRcg(EPI_DISPCC_PCLK0_CMD, EPI_DISPCC_PCLK0_CFG, true);
    if (rc != EPI_MDSS_OK) { return rc; }
    rc = updateRcg(EPI_DISPCC_ESC0_CMD, EPI_DISPCC_ESC0_CFG, false);
    return rc;
}

// ---- R2: Restore DSI0 PHY v4.1 + 5 nm PLL and Wait for PLL Lock ----
inline unsigned int EpiMdssRestorePhyPll(const EPI_MDSS_MMIO_OPS* Ops, const EPI_MDSS_SNAPSHOT* Snap,
                                         unsigned int PllTimeoutUs)
{
    if (Ops == nullptr || Ops->Read32 == nullptr || Ops->Write32 == nullptr || Snap == nullptr)
    {
        return EPI_MDSS_ERR_INVALID_ARG;
    }
    if (Snap->Valid == 0u || Snap->Version != EPI_MDSS_SNAPSHOT_VERSION) { return EPI_MDSS_ERR_SNAP_INVALID; }

    const unsigned int clkCfg1 = EpiSnapFindValue(g_EpiSnapPhyCmnOffs, Snap->PhyCmn,
                                                  EPI_SNAP_PHY_CMN_COUNT, DSI_PHY_CLK_CFG1, 0x31u);
    const unsigned int rbufCtrl = EpiSnapFindValue(g_EpiSnapPhyCmnOffs, Snap->PhyCmn,
                                                   EPI_SNAP_PHY_CMN_COUNT, DSI_PHY_RBUF_CTRL, 1u);
    const unsigned int pllCntrl = EpiSnapFindValue(g_EpiSnapPhyCmnOffs, Snap->PhyCmn,
                                                   EPI_SNAP_PHY_CMN_COUNT, DSI_PHY_PLL_CNTRL, 1u);

    // 1. Gate PHY clocks, stop PLL, disable resync FIFO before programming.
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG1, clkCfg1 & ~DSI_PHY_CLKS_ON);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_PLL_CNTRL, 0u);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_RBUF_CTRL, 0u);
    EpiSnapDelay(Ops, 10u);

    // 2. Restore PHY common registers (keeping CLK_CFG1 clocks gated, PLL_CNTRL=0, RBUF_CTRL=0).
    for (unsigned int i = 0; i < EPI_SNAP_PHY_CMN_COUNT; ++i)
    {
        const unsigned int off = g_EpiSnapPhyCmnOffs[i];
        if (off == DSI_PHY_CLK_CFG1 || off == DSI_PHY_PLL_CNTRL || off == DSI_PHY_RBUF_CTRL) { continue; }
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, off, Snap->PhyCmn[i]);
    }

    // 3. Restore all 5 PHY lane blocks (data lanes 0..3 + clock lane 4).
    for (unsigned int i = 0; i < EPI_SNAP_PHY_LANE_COUNT; ++i)
    {
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, g_EpiSnapPhyLaneOffs[i], Snap->PhyLane[i]);
    }

    // 4. Restore 5 nm DSI PLL configuration registers.
    for (unsigned int i = 0; i < EPI_SNAP_PLL_COUNT; ++i)
    {
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PLL, g_EpiSnapPllOffs[i], Snap->Pll[i]);
    }
    EpiSnapDelay(Ops, 10u);

    // 5. Start PLL and wait for lock (minimum 400 us guard against stale lock bit, matching epi_dsi_boost.inc).
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_PLL_CNTRL, pllCntrl | 1u);
    unsigned int locked = 0u;
    for (unsigned int us = 0; us < PllTimeoutUs && locked == 0u; us += 100u)
    {
        EpiSnapDelay(Ops, 100u);
        if (us >= 400u && (Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_STATUS) & DSI_PLL_LOCKED) != 0u)
        {
            locked = 1u;
        }
    }
    if (locked == 0u) { return EPI_MDSS_ERR_PLL_TIMEOUT; }

    // 6. Enable PHY output clocks to DISP_CC and pulse resync FIFO 0 -> 1.
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG1, clkCfg1);
    EpiSnapDelay(Ops, 10u);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_RBUF_CTRL, 0u);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_RBUF_CTRL, rbufCtrl | 1u);
    EpiSnapDelay(Ops, 10u);
    return EPI_MDSS_OK;
}

// ---- R3: Restore DSI0 Controller into LP11 Command Mode ----
inline unsigned int EpiMdssRestoreDsiCtrl(const EPI_MDSS_MMIO_OPS* Ops, const EPI_MDSS_SNAPSHOT* Snap,
                                          unsigned int Lp11TimeoutUs)
{
    if (Ops == nullptr || Ops->Read32 == nullptr || Ops->Write32 == nullptr || Snap == nullptr)
    {
        return EPI_MDSS_ERR_INVALID_ARG;
    }
    if (Snap->Valid == 0u || Snap->Version != EPI_MDSS_SNAPSHOT_VERSION) { return EPI_MDSS_ERR_SNAP_INVALID; }

    const unsigned int dsiCtrl = EpiSnapFindValue(g_EpiSnapDsiCtrlOffs, Snap->DsiCtrl,
                                                  EPI_SNAP_DSI_CTRL_COUNT, DSI_CTRL, 0x1F5u);
    const unsigned int clkCtrl = EpiSnapFindValue(g_EpiSnapDsiCtrlOffs, Snap->DsiCtrl,
                                                  EPI_SNAP_DSI_CTRL_COUNT, DSI_CLK_CTRL, 0x23Fu);

    // 1. Keep controller modes disabled while restoring config registers.
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL, dsiCtrl & ~DSI_CTRL_MODES);
    for (unsigned int i = 0; i < EPI_SNAP_DSI_CTRL_COUNT; ++i)
    {
        const unsigned int off = g_EpiSnapDsiCtrlOffs[i];
        if (off == DSI_CTRL) { continue; }
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, off, Snap->DsiCtrl[i]);
    }

    // 2. Controller soft-reset (matches EpiDsiSoftReset in epi_dsi_boost.inc).
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_CLK_CTRL, clkCtrl | DSI_CLK_FORCE_ON);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_SOFT_RESET, 1u);
    EpiSnapDelay(Ops, 1u);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_SOFT_RESET, 0u);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_CLK_CTRL, clkCtrl);

    // 3. Clear stale FIFO / PLL-unlock status bits, then enable controller in command mode.
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_FIFO_STATUS, DSI_FIFO_ERRORS);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_CLK_STATUS, DSI_CLK_PLL_UNLOCKED);
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL, dsiCtrl);

    // 4. Verify all 4 data lanes + clock lane reach LP11 stop state.
    for (unsigned int us = 0; ; us += 50u)
    {
        if ((Ops->Read32(Ops->Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_LANE_STATUS) & DSI_LANES_STOPPED) == DSI_LANES_STOPPED)
        {
            return EPI_MDSS_OK;
        }
        if (us >= Lp11TimeoutUs) { return EPI_MDSS_ERR_LP11_TIMEOUT; }
        EpiSnapDelay(Ops, 50u);
    }
}

// ---- R6: Restore MDP / DPU 7.2 Pipeline (preserving live SRC0_ADDR & ActiveRefreshHz TE_CONFIG) ----
inline unsigned int EpiMdssRestoreMdpPipeline(const EPI_MDSS_MMIO_OPS* Ops, const EPI_MDSS_SNAPSHOT* Snap,
                                              unsigned int LiveSrc0Addr, unsigned int ActiveRefreshHz)
{
    if (Ops == nullptr || Ops->Read32 == nullptr || Ops->Write32 == nullptr || Snap == nullptr)
    {
        return EPI_MDSS_ERR_INVALID_ARG;
    }
    if (Snap->Valid == 0u || Snap->Version != EPI_MDSS_SNAPSHOT_VERSION) { return EPI_MDSS_ERR_SNAP_INVALID; }

    // 1. MDP_TOP
    for (unsigned int i = 0; i < EPI_SNAP_MDP_TOP_COUNT; ++i)
    {
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_MDP_TOP, g_EpiSnapMdpTopOffs[i], Snap->MdpTop[i]);
    }

    // 2. VIG0 (override SRC0_ADDR with LiveSrc0Addr if non-zero; fallback to snapshot or boot FB 0xE1000000)
    for (unsigned int i = 0; i < EPI_SNAP_VIG0_COUNT; ++i)
    {
        const unsigned int off = g_EpiSnapVig0Offs[i];
        unsigned int val = Snap->Vig0[i];
        if (off == EPI_VIG0_SRC0_ADDR)
        {
            val = (LiveSrc0Addr != 0u) ? LiveSrc0Addr : (val != 0u ? val : EPI_VIG0_BOOT_FB_PA);
        }
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_VIG0, off, val);
    }

    // 3. LM0
    for (unsigned int i = 0; i < EPI_SNAP_LM0_COUNT; ++i)
    {
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_LM0, g_EpiSnapLm0Offs[i], Snap->Lm0[i]);
    }

    // 4. PINGPONG0
    for (unsigned int i = 0; i < EPI_SNAP_PP0_COUNT; ++i)
    {
        const unsigned int off = g_EpiSnapPp0Offs[i];
        unsigned int val = Snap->Pp0[i];
        if (off == EPI_PP0_SYNC_CONFIG_VSYNC && ActiveRefreshHz != 0u && Snap->Lines != 0u &&
            (val & EPI_TE_ENABLED) == EPI_TE_ENABLED)
        {
            val = EpiRefreshTeConfig(val, Snap->Lines, ActiveRefreshHz);
        }
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_PP0, off, val);
    }

    // 5. DSC0 (common + encoder + all 15 RC tables + DSC0_CTL)
    for (unsigned int i = 0; i < EPI_SNAP_DSC0_COUNT; ++i)
    {
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_DSC0, g_EpiSnapDsc0Offs[i], Snap->Dsc0[i]);
    }

    // 6. CTL0
    for (unsigned int i = 0; i < EPI_SNAP_CTL0_COUNT; ++i)
    {
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_CTL0, g_EpiSnapCtl0Offs[i], Snap->Ctl0[i]);
    }

    // 7. INTF1 (keep INTF_INTR_EN masked until VSync re-arm; patch TE_CONFIG for ActiveRefreshHz; write AUTOREFRESH last)
    unsigned int autoRefresh = 0u;
    unsigned int hasAutoRefresh = 0u;
    for (unsigned int i = 0; i < EPI_SNAP_INTF1_COUNT; ++i)
    {
        const unsigned int off = g_EpiSnapIntf1Offs[i];
        unsigned int val = Snap->Intf1[i];
        if (off == EPI_INTF1_INTR_EN)
        {
            Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_INTF1, off, 0u);
            continue;
        }
        if (off == INTF_AUTOREFRESH)
        {
            autoRefresh = val;
            hasAutoRefresh = 1u;
            continue;
        }
        if (off == INTF_TE_CONFIG && ActiveRefreshHz != 0u && Snap->Lines != 0u &&
            (val & EPI_TE_ENABLED) == EPI_TE_ENABLED)
        {
            val = EpiRefreshTeConfig(val, Snap->Lines, ActiveRefreshHz);
        }
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_INTF1, off, val);
    }
    if (hasAutoRefresh != 0u)
    {
        Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_INTF1, INTF_AUTOREFRESH, autoRefresh);
    }

    // 8. Issue CTL0 active-config sub-flushes + top-level CTL0_FLUSH
    const unsigned int dscActive = EpiSnapFindValue(g_EpiSnapCtl0Offs, Snap->Ctl0,
                                                    EPI_SNAP_CTL0_COUNT, EPI_CTL0_DSC_ACTIVE, 1u);
    const unsigned int intfActive = EpiSnapFindValue(g_EpiSnapCtl0Offs, Snap->Ctl0,
                                                     EPI_SNAP_CTL0_COUNT, EPI_CTL0_INTF_ACTIVE, 2u);
    if (dscActive != 0u) { Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_CTL0, EPI_CTL0_DSC_FLUSH, dscActive); }
    if (intfActive != 0u) { Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_CTL0, EPI_CTL0_INTF_FLUSH, intfActive); }
    Ops->Write32(Ops->Ctx, EPI_MDSS_BLK_CTL0, EPI_CTL0_FLUSH, EPI_CTL0_FLUSH_PIPELINE);

    return EPI_MDSS_OK;
}

// ---- Atomic MDSS Power Guard (Prevents SError / BugCheck 0x124 when GDSC is OFF) ----
//
// Linearizable race-free reader/writer gate:
//   - TryEnterMmio(): checks MdssPowered -> InterlockedIncrement(&ActiveReaders) -> re-checks MdssPowered
//     (if 0, decrements ActiveReaders and returns false).
//   - BeginPowerCollapse(): InterlockedExchange(&MdssPowered, 0) -> waits until ActiveReaders == 0.
// Because both InterlockedIncrement and InterlockedExchange are full sequentially-consistent memory barriers,
// zero readers can access 0x0AE00000..0x0AEFFFFF after BeginPowerCollapse() returns true.

#if defined(_MSC_VER)
#define EPI_ATOMIC_XCHG(ptr, val)     _InterlockedExchange((ptr), (val))
#define EPI_ATOMIC_INC(ptr)           _InterlockedIncrement((ptr))
#define EPI_ATOMIC_DEC(ptr)           _InterlockedDecrement((ptr))
#define EPI_ATOMIC_LOAD_ACQ(ptr)      _InterlockedCompareExchange((ptr), 0L, 0L)
#define EPI_GUARD_INLINE              __forceinline
#else
#define EPI_ATOMIC_XCHG(ptr, val)     __atomic_exchange_n((ptr), (val), __ATOMIC_SEQ_CST)
#define EPI_ATOMIC_INC(ptr)           __atomic_add_fetch((ptr), 1L, __ATOMIC_SEQ_CST)
#define EPI_ATOMIC_DEC(ptr)           __atomic_sub_fetch((ptr), 1L, __ATOMIC_SEQ_CST)
#define EPI_ATOMIC_LOAD_ACQ(ptr)      __atomic_load_n((ptr), __ATOMIC_SEQ_CST)
#define EPI_GUARD_INLINE              inline
#endif

// Resident non-paged code placement for DIRQL/DISPATCH_LEVEL callers (InterruptRoutine, EpiVsyncIsr,
// EpiVsyncTimer, GetScanLine) even when included in a TU with #pragma code_seg("PAGE").
#ifdef _KERNEL_MODE
#pragma code_seg(push)
#pragma code_seg()
#endif

struct EPI_MDSS_POWER_GUARD
{
    volatile long MdssPowered;     // 1 = GDSC ON & MMIO allowed, 0 = collapsing or OFF
    volatile long ActiveReaders;   // count of threads/ISRs currently inside MMIO window
    volatile long RejectedEnters;  // diagnostic: TryEnterMmio() calls refused while unpowered
    volatile long CollapseCount;   // diagnostic: completed power-collapse transitions
    volatile long RestoreCount;    // diagnostic: completed power-restore transitions

    EPI_GUARD_INLINE void Init(bool InitiallyPowered = true)
    {
        EPI_ATOMIC_XCHG(&MdssPowered, InitiallyPowered ? 1L : 0L);
        EPI_ATOMIC_XCHG(&ActiveReaders, 0L);
        EPI_ATOMIC_XCHG(&RejectedEnters, 0L);
        EPI_ATOMIC_XCHG(&CollapseCount, 0L);
        EPI_ATOMIC_XCHG(&RestoreCount, 0L);
    }

    // Returns true iff MDSS is powered and caller now holds a reader lease (MUST call LeaveMmio()).
    EPI_GUARD_INLINE bool TryEnterMmio()
    {
        if (EPI_ATOMIC_LOAD_ACQ(&MdssPowered) == 0L)
        {
            EPI_ATOMIC_INC(&RejectedEnters);
            return false;
        }
        EPI_ATOMIC_INC(&ActiveReaders);
        if (EPI_ATOMIC_LOAD_ACQ(&MdssPowered) == 0L)
        {
            EPI_ATOMIC_DEC(&ActiveReaders);
            EPI_ATOMIC_INC(&RejectedEnters);
            return false;
        }
        return true;
    }

    EPI_GUARD_INLINE void LeaveMmio()
    {
        EPI_ATOMIC_DEC(&ActiveReaders);
    }

    // Blocks new MMIO entries immediately and waits up to TimeoutUs for all in-flight readers to drain.
    // Returns true iff ActiveReaders reached 0 (safe to collapse GDSC).
    EPI_GUARD_INLINE bool BeginPowerCollapse(EpiDelayUsFn DelayUs = nullptr, void* DelayCtx = nullptr,
                                             unsigned int TimeoutUs = 50000u)
    {
        EPI_ATOMIC_XCHG(&MdssPowered, 0L);
        for (unsigned int us = 0; ; us += 10u)
        {
            if (EPI_ATOMIC_LOAD_ACQ(&ActiveReaders) == 0L)
            {
                EPI_ATOMIC_INC(&CollapseCount);
                return true;
            }
            if (us >= TimeoutUs) { return false; }
            if (DelayUs != nullptr) { DelayUs(DelayCtx, 10u); }
        }
    }

    // Re-enables MMIO entries after GDSC is verified ON and pipeline restore is complete.
    EPI_GUARD_INLINE void EndPowerRestore()
    {
        EPI_ATOMIC_XCHG(&MdssPowered, 1L);
        EPI_ATOMIC_INC(&RestoreCount);
    }

    EPI_GUARD_INLINE bool IsPowered() const
    {
        return EPI_ATOMIC_LOAD_ACQ(const_cast<volatile long*>(&MdssPowered)) != 0L;
    }

    EPI_GUARD_INLINE long GetActiveReaders() const
    {
        return EPI_ATOMIC_LOAD_ACQ(const_cast<volatile long*>(&ActiveReaders));
    }
};

// Free C++ wrappers & RAII lease helper (callable at any IRQL up to DIRQL).
EPI_GUARD_INLINE bool EpiMdssGuardIsPowered(const EPI_MDSS_POWER_GUARD* Guard)
{
    return (Guard != nullptr) && Guard->IsPowered();
}

EPI_GUARD_INLINE bool EpiMdssGuardTryEnter(EPI_MDSS_POWER_GUARD* Guard)
{
    return (Guard != nullptr) && Guard->TryEnterMmio();
}

EPI_GUARD_INLINE void EpiMdssGuardLeave(EPI_MDSS_POWER_GUARD* Guard)
{
    if (Guard != nullptr) { Guard->LeaveMmio(); }
}

EPI_GUARD_INLINE bool EpiMdssGuardBeginCollapse(EPI_MDSS_POWER_GUARD* Guard, EpiDelayUsFn DelayUs = nullptr,
                                                void* DelayCtx = nullptr, unsigned int TimeoutUs = 50000u)
{
    return (Guard != nullptr) && Guard->BeginPowerCollapse(DelayUs, DelayCtx, TimeoutUs);
}

EPI_GUARD_INLINE void EpiMdssGuardEndRestore(EPI_MDSS_POWER_GUARD* Guard)
{
    if (Guard != nullptr) { Guard->EndPowerRestore(); }
}

struct EPI_MDSS_MMIO_LEASE
{
    EPI_MDSS_POWER_GUARD* Guard;
    bool                  Held;

    EPI_GUARD_INLINE explicit EPI_MDSS_MMIO_LEASE(EPI_MDSS_POWER_GUARD* G)
        : Guard(G), Held(EpiMdssGuardTryEnter(G)) {}
    EPI_GUARD_INLINE ~EPI_MDSS_MMIO_LEASE()
    {
        if (Held) { EpiMdssGuardLeave(Guard); }
    }
    EPI_GUARD_INLINE bool Acquired() const { return Held; }
    EPI_GUARD_INLINE explicit operator bool() const { return Held; }

    EPI_MDSS_MMIO_LEASE(const EPI_MDSS_MMIO_LEASE&) = delete;
    EPI_MDSS_MMIO_LEASE& operator=(const EPI_MDSS_MMIO_LEASE&) = delete;
};

#ifdef _KERNEL_MODE
#pragma code_seg(pop)
#endif
