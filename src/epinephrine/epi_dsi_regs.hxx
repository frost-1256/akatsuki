// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - DSI0, DSI0 PHY / PLL, INTF1 tear check and DISP_CC registers used by epi_dsi.cxx.
// No WDK headers: also used by the host tests (tools/edid_test).
#pragma once

// DSI0 controller, offsets from MDP_REGS (6G layout, already shifted by 4).
#define EPI_DSI0_OFF            0x94000
#define EPI_DSI0_SIZE           0x400
#define DSI_CTRL                0x004
#define DSI_STATUS0             0x008
#define DSI_FIFO_STATUS         0x00C
#define DSI_DMA_BASE            0x048
#define DSI_DMA_LEN             0x04C
#define DSI_STREAM0_CTRL        0x058
#define DSI_STREAM0_TOTAL       0x05C
#define DSI_TRIG_CTRL           0x084
#define DSI_TRIG_DMA            0x090
#define DSI_LANE_STATUS         0x0A8
#define DSI_LANE_CTRL           0x0AC
#define DSI_CLKOUT_TIMING       0x0C4
#define DSI_INTR_CTRL           0x110
#define DSI_SOFT_RESET          0x118
#define DSI_CLK_CTRL            0x11C
#define DSI_CLK_STATUS          0x120

#define DSI_CTRL_ENABLE         0x00000001u
#define DSI_CTRL_CMD_MODE_EN    0x00000004u
#define DSI_CTRL_MODES          0x00000007u     // DSI, video mode and command mode enable
#define DSI_STATUS0_ENGINE_BUSY 0x00000001u
#define DSI_STATUS0_DMA_BUSY    0x00000002u
#define DSI_STATUS0_MDP_BUSY    0x00000004u
#define DSI_STATUS0_ANY_BUSY    0x00000007u
#define DSI_FIFO_ERRORS         0xCCCC4489u     // every overflow and underflow bit
#define DSI_LANES_STOPPED       0x0000001Fu     // 4 data lanes and the clock lane in stop state
#define DSI_CLK_FORCE_ON        0x00200B3Fu
#define DSI_CLK_PLL_UNLOCKED    0x00010000u     // write 1 to clear
#define DSI_IRQ_CMD_DMA_DONE    0x00000001u
#define DSI_IRQ_MASK_BITS       0x02220202u     // MASK_* bits (read-write); the even status bits are write-1-to-clear
#define DSI_TRIG_DMA_MASK       0x7u
#define DSI_TRIGGER_SW          4u

// DSI0 PHY (DSI0 + 0x400, version 4.1) and its 5 nm PLL (DSI0 + 0x900).
#define EPI_DSI0_PHY_OFF        0x94400
#define EPI_DSI0_PHY_SIZE       0x780
#define EPI_DSI0_PLL_REL        0x500           // PLL - PHY
#define DSI_PHY_CLK_CFG0        0x010           // 3:0 bit clock divider, 7:4 pixel clock divider
#define DSI_PHY_CLK_CFG1        0x014           // 1:0 pixel clock source, bit 4 clk_en_sel, bit 5 clocks to DISP_CC on
#define DSI_PHY_RBUF_CTRL       0x01C           // bit 0 resync FIFO on
#define DSI_PHY_VREG_CTRL0      0x020
#define DSI_PHY_CTRL0           0x024
#define DSI_PHY_CTRL3           0x030
#define DSI_PHY_PLL_CNTRL       0x03C           // bit 0 PLL start
#define DSI_PHY_LANE_CTRL0      0x0A0
#define DSI_PHY_TIMING0         0x0B4           // TIMING_CTRL_0..13; 12 = T_CLK_PRE, 13 = T_CLK_POST
#define DSI_PHY_TIMINGS         14
#define DSI_PHY_CLKS_ON         0x20u
#define DSI_PLL_DEC             0x0E0
#define DSI_PLL_FRAC_LOW        0x0E4
#define DSI_PLL_FRAC_MID        0x0E8
#define DSI_PLL_FRAC_HIGH       0x0EC
#define DSI_PLL_OUTDIV          0x154           // 1:0, divides the VCO by 2^n
#define DSI_PLL_STATUS          0x1B0
#define DSI_PLL_LOCKED          0x1u

// INTF1 (command mode)
#define EPI_INTF1_REG_OFF       0x36000
#define EPI_INTF1_REG_SIZE      0x300
#define INTF_FRAMES             0x0AC
#define INTF_TE_CONFIG          0x288           // SYNC_CONFIG_VSYNC
#define INTF_TE_EXTERNAL        0x00100000u     // bit 20: the panel's TE pin restarts the read pointer
#define INTF_WR_LINE            0x2B0           // lines of the frame sent, 15:0
#define INTF_AUTOREFRESH        0x2B4
#define INTF_AUTOREFRESH_ON     0x80000000u

// DISP_CC (not in the resources of GPU0; clock-controller@af00000)
#define EPI_DISPCC_PA           0x0AF00000ULL
#define EPI_DISPCC_SIZE         0x2000
#define DISPCC_PLL0_MODE        0x0000          // bit 31 lock detect
#define DISPCC_PLL0_L           0x0004
#define DISPCC_PLL0_ALPHA       0x0040
#define DISPCC_MDP_CFG          0x1094          // 10:8 source, 4:0 divider
