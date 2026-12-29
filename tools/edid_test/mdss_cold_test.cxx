// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Exhaustive Host Unit Test Suite for Milestone C:
//   - epi_mdss_snap.hxx: Golden MDSS/DPU 7.2/DSC 1.2/DSI0 PHY+PLL Snapshot, T4/T5 Teardown, DISP_CC RCG & Atomic Power Guard
//   - epi_dsi_cold.hxx:  RM692E5 <DSIInitSequence> LP DMA Chunker, EpiDeepStandby 0/1/2/3 Strike Machine, C0 FOD HBM Watchdog
//   - epi_pofx.hxx:      PEP0-aligned 6-Component PoFx Table, Stage C1/C2/C3 Guards, GPIO 44 Reset & Full T3-T7 / R1-R7 Cycle
//
// Zero-FP kernel headers verified on x64 host with MSVC /W4 /WX, clang-cl /W4 /WX, and ARM64 EWDK /kernel.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../../src/epinephrine/epi_mdss_snap.hxx"
#include "../../src/epinephrine/epi_dsi_cold.hxx"
#include "../../src/epinephrine/epi_dsi_boost.hxx"
#include "../../src/epinephrine/epi_pofx.hxx"

static int g_Pass = 0;
static int g_Fail = 0;
static const char* g_Suite = "";

#define CHECK(cond) do { \
    if (cond) { ++g_Pass; } \
    else { std::printf("FAIL [%s] line %d: %s\n", g_Suite, __LINE__, #cond); ++g_Fail; } \
} while (0)

// ============================================================================
// Mock SM7325 MDSS / DISP_CC Hardware Model
// ============================================================================

struct MockMdssHw
{
    std::map<uint64_t, uint32_t> Regs;
    std::vector<uint64_t> WriteLog;
    uint64_t NowUs = 0;
    uint64_t GdscReadyAtUs = 0;
    uint64_t PllLockAtUs = 0;
    uint64_t Lp11ReadyAtUs = 0;
    bool GdscPowered = true;
    bool FailGdsc = false;
    bool FailPllLock = false;
    bool FailLp11 = false;
    bool FailRcgUpdate = false;
    bool EnforceNoMdssWhenGdscOff = true;
    bool EnforcePhyClockOrder = false;
    uint32_t IllegalMdssAccesses = 0;
    uint32_t OrderViolations = 0;
    uint32_t SoftResetPulses = 0;
    uint32_t RbufPulses = 0;
    uint32_t LastRbuf = 0;
    uint32_t DispCcWrites = 0;
    uint32_t RcgUpdatePulses = 0;
    bool SawTeConfigWrite = false;
    bool SawAutoRefreshAfterTe = false;

    static uint64_t Key(uint32_t block, uint32_t off)
    {
        return (static_cast<uint64_t>(block) << 32) | off;
    }

    uint32_t& Reg(uint32_t block, uint32_t off)
    {
        return Regs[Key(block, off)];
    }

    void PopulateGoldenSpacewar()
    {
        Regs.clear();
        WriteLog.clear();
        NowUs = 0;
        GdscPowered = true;
        FailGdsc = false;
        FailPllLock = false;
        FailLp11 = false;
        IllegalMdssAccesses = 0;
        OrderViolations = 0;
        SoftResetPulses = 0;
        RbufPulses = 0;
        LastRbuf = 0;
        SawTeConfigWrite = false;
        SawAutoRefreshAfterTe = false;

        // Deterministic unique pattern for every snapshotted register, overlaid with real spacewar values.
        auto seedBlock = [&](uint32_t blk, const unsigned short* offs, uint32_t count, uint32_t tag) {
            for (uint32_t i = 0; i < count; ++i)
            {
                Reg(blk, offs[i]) = 0xA0000000u | (tag << 16) | offs[i];
            }
        };

        seedBlock(EPI_MDSS_BLK_DISP_CC, g_EpiSnapDispCcOffs, EPI_SNAP_DISPCC_COUNT, 0x0Bu);
        seedBlock(EPI_MDSS_BLK_DSI0_PHY, g_EpiSnapPhyCmnOffs, EPI_SNAP_PHY_CMN_COUNT, 0x09u);
        seedBlock(EPI_MDSS_BLK_DSI0_PHY, g_EpiSnapPhyLaneOffs, EPI_SNAP_PHY_LANE_COUNT, 0x19u);
        seedBlock(EPI_MDSS_BLK_DSI0_PLL, g_EpiSnapPllOffs, EPI_SNAP_PLL_COUNT, 0x0Au);
        seedBlock(EPI_MDSS_BLK_DSI0_CTRL, g_EpiSnapDsiCtrlOffs, EPI_SNAP_DSI_CTRL_COUNT, 0x08u);
        seedBlock(EPI_MDSS_BLK_MDP_TOP, g_EpiSnapMdpTopOffs, EPI_SNAP_MDP_TOP_COUNT, 0x01u);
        seedBlock(EPI_MDSS_BLK_VIG0, g_EpiSnapVig0Offs, EPI_SNAP_VIG0_COUNT, 0x02u);
        seedBlock(EPI_MDSS_BLK_LM0, g_EpiSnapLm0Offs, EPI_SNAP_LM0_COUNT, 0x05u);
        seedBlock(EPI_MDSS_BLK_PP0, g_EpiSnapPp0Offs, EPI_SNAP_PP0_COUNT, 0x06u);
        seedBlock(EPI_MDSS_BLK_DSC0, g_EpiSnapDsc0Offs, EPI_SNAP_DSC0_COUNT, 0x07u);
        seedBlock(EPI_MDSS_BLK_CTL0, g_EpiSnapCtl0Offs, EPI_SNAP_CTL0_COUNT, 0x03u);
        seedBlock(EPI_MDSS_BLK_INTF1, g_EpiSnapIntf1Offs, EPI_SNAP_INTF1_COUNT, 0x04u);

        // Overlay real Nothing Phone (1) spacewar / MdssSnap_chk1.txt + 687 Mbps boosted values
        Reg(EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_MDSS_CORE_GDSCR) = EPI_DISPCC_GDSCR_PWR_ON | 0x00000222u;
        Reg(EPI_MDSS_BLK_DISP_CC, DISPCC_PLL0_MODE) = 0x80000007u;
        Reg(EPI_MDSS_BLK_DISP_CC, DISPCC_PLL0_L) = 0x4Fu;
        Reg(EPI_MDSS_BLK_DISP_CC, DISPCC_PLL0_ALPHA) = 0x2AAAu;
        Reg(EPI_MDSS_BLK_DISP_CC, DISPCC_MDP_CFG) = 0x00000107u;

        Reg(EPI_MDSS_BLK_WRAP, 0x010u) = 0x00000001u;

        // Boosted 687 Mbps DSI0 PHY v4.1 + 5 nm PLL
        Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG0) = 0x31u;
        Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG1) = 0x31u;
        Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_RBUF_CTRL) = 0x01u;
        Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_VREG_CTRL0) = 0x53u;
        Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CTRL0) = 0x7Fu;
        Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CTRL3) = 0x04u;
        Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_PLL_CNTRL) = 0x01u;
        Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_LANE_CTRL0) = 0x1Fu;
        for (uint32_t i = 0; i < DSI_PHY_TIMINGS; ++i)
        {
            Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_TIMING0 + 4u * i) = g_EpiPhyTiming687[i];
        }
        Reg(EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_DEC) = 0x11u;
        Reg(EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_FRAC_LOW) = 0x07u;
        Reg(EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_FRAC_MID) = 0x90u;
        Reg(EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_FRAC_HIGH) = 0x03u;
        Reg(EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_OUTDIV) = 0x00u; // 687 Mbps/lane
        Reg(EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_STATUS) = 0x51u;

        // DSI0 Controller
        Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL) = 0x000001F5u;
        Reg(EPI_MDSS_BLK_DSI0_CTRL, EPI_DSI_CMD_MODE_DMA_CTRL) = 0x14000000u;
        Reg(EPI_MDSS_BLK_DSI0_CTRL, EPI_DSI_CMD_MODE_MDP_CTRL) = 0x00100008u;
        Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_STREAM0_CTRL) = 0x04390039u;
        Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_STREAM0_TOTAL) = 0x096000B4u; // 2400 lines
        Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_TRIG_CTRL) = 0x00000004u;
        Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_CLK_CTRL) = 0x0000023Fu;
        Reg(EPI_MDSS_BLK_DSI0_CTRL, EPI_DSI_CMD_COMP_CTRL) = 0x00003901u;
        Reg(EPI_MDSS_BLK_DSI0_CTRL, EPI_DSI_CMD_COMP_CTRL2) = 0x0000021Cu;
        Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_LANE_STATUS) = 0x00001F1Fu;

        // VIG0 / CTL0 / INTF1 / DSC0 real MdssSnap_chk1.txt values
        Reg(EPI_MDSS_BLK_VIG0, 0x000u) = 0x09600438u; // 2400x1080
        Reg(EPI_MDSS_BLK_VIG0, EPI_VIG0_SRC0_ADDR) = EPI_VIG0_BOOT_FB_PA;
        Reg(EPI_MDSS_BLK_VIG0, 0x024u) = 4320u;

        // Real DSC0 15-range RC tables from MdssSnap_chk1.txt
        Reg(EPI_MDSS_BLK_DSC0, 0x130u) = 0x101202DAu;
        Reg(EPI_MDSS_BLK_DSC0, 0x134u) = 0x09600438u;
        Reg(EPI_MDSS_BLK_DSC0, 0x138u) = 0x0014021Cu;
        Reg(EPI_MDSS_BLK_DSC0, 0x168u) = 0x382A1C0Eu;
        Reg(EPI_MDSS_BLK_DSC0, 0x16Cu) = 0x69625446u;
        Reg(EPI_MDSS_BLK_DSC0, 0x170u) = 0x7B797770u;
        Reg(EPI_MDSS_BLK_DSC0, 0x174u) = 0x00007E7Du;
        Reg(EPI_MDSS_BLK_DSC0, 0x178u) = 0x00729480u;
        Reg(EPI_MDSS_BLK_DSC0, 0x17Cu) = 0x00739CE7u;
        Reg(EPI_MDSS_BLK_DSC0, 0x180u) = 0x0115A529u;
        Reg(EPI_MDSS_BLK_DSC0, 0x184u) = 0x00B52504u;
        Reg(EPI_MDSS_BLK_DSC0, 0x188u) = 0x00E6B16Bu;
        Reg(EPI_MDSS_BLK_DSC0, 0x18Cu) = 0x0138C60Fu;
        Reg(EPI_MDSS_BLK_DSC0, 0x190u) = 0x3CF80002u;
        Reg(EPI_MDSS_BLK_DSC0, 0x194u) = 0x36E38E3Au;
        Reg(EPI_MDSS_BLK_DSC0, 0x198u) = 0x34D34D36u;
        Reg(EPI_MDSS_BLK_DSC0, 0xF04u) = 0x00020001u;

        Reg(EPI_MDSS_BLK_CTL0, 0x000u) = 0x01000005u;
        Reg(EPI_MDSS_BLK_CTL0, 0x014u) = 0xF0020000u;
        Reg(EPI_MDSS_BLK_CTL0, EPI_CTL0_DSC_ACTIVE) = 0x00000001u;
        Reg(EPI_MDSS_BLK_CTL0, EPI_CTL0_INTF_ACTIVE) = 0x00000002u;
        Reg(EPI_MDSS_BLK_CTL0, 0x0FCu) = 0x00010000u;

        Reg(EPI_MDSS_BLK_PP0, EPI_PP0_SYNC_CONFIG_VSYNC) = 0x00180085u;
        Reg(EPI_MDSS_BLK_INTF1, EPI_INTF1_INTR_EN) = 0x00000800u; // armed at capture, must be masked on restore
        Reg(EPI_MDSS_BLK_INTF1, INTF_TE_CONFIG) = 0x00180085u;
        Reg(EPI_MDSS_BLK_INTF1, INTF_AUTOREFRESH) = 0x80000001u;
    }

    // Zero all MDSS registers (0x0AE00000..0x0AEFFFFF), simulating full GDSC power collapse loss of state.
    void WipeMdssBlocks()
    {
        for (auto& kv : Regs)
        {
            const uint32_t blk = static_cast<uint32_t>(kv.first >> 32);
            if (blk != EPI_MDSS_BLK_DISP_CC) { kv.second = 0u; }
        }
        WriteLog.clear();
        SoftResetPulses = 0;
        RbufPulses = 0;
        LastRbuf = 0;
        SawTeConfigWrite = false;
        SawAutoRefreshAfterTe = false;
        OrderViolations = 0;
    }

    static unsigned int Read32(void* Ctx, unsigned int Block, unsigned int Offset)
    {
        MockMdssHw* hw = static_cast<MockMdssHw*>(Ctx);
        if (Block == EPI_MDSS_BLK_DISP_CC && Offset == EPI_DISPCC_MDSS_CORE_GDSCR)
        {
            if (!hw->FailGdsc && hw->GdscReadyAtUs != 0 && hw->NowUs >= hw->GdscReadyAtUs)
            {
                hw->GdscPowered = true;
                hw->Reg(Block, Offset) |= EPI_DISPCC_GDSCR_PWR_ON;
            }
            return hw->GdscPowered ? hw->Reg(Block, Offset) : (hw->Reg(Block, Offset) & ~EPI_DISPCC_GDSCR_PWR_ON);
        }
        if (Block != EPI_MDSS_BLK_DISP_CC && !hw->GdscPowered && hw->EnforceNoMdssWhenGdscOff)
        {
            ++hw->IllegalMdssAccesses;
            return 0xDEAD0124u;
        }
        if (Block == EPI_MDSS_BLK_DSI0_PLL && Offset == DSI_PLL_STATUS)
        {
            if (!hw->FailPllLock && hw->PllLockAtUs != 0 && hw->NowUs >= hw->PllLockAtUs)
            {
                hw->Reg(Block, Offset) |= DSI_PLL_LOCKED;
            }
            return hw->Reg(Block, Offset);
        }
        if (Block == EPI_MDSS_BLK_DSI0_CTRL && Offset == DSI_LANE_STATUS)
        {
            if (!hw->FailLp11 && hw->Lp11ReadyAtUs != 0 && hw->NowUs >= hw->Lp11ReadyAtUs)
            {
                hw->Reg(Block, Offset) |= DSI_LANES_STOPPED;
            }
            return hw->Reg(Block, Offset);
        }
        if (Block == EPI_MDSS_BLK_DISP_CC &&
            (Offset == EPI_DISPCC_BYTE0_CMD || Offset == EPI_DISPCC_PCLK0_CMD || Offset == EPI_DISPCC_ESC0_CMD))
        {
            return hw->FailRcgUpdate ? (hw->Reg(Block, Offset) | 1u) : (hw->Reg(Block, Offset) & ~1u);
        }
        return hw->Reg(Block, Offset);
    }

    static void Write32(void* Ctx, unsigned int Block, unsigned int Offset, unsigned int Value)
    {
        MockMdssHw* hw = static_cast<MockMdssHw*>(Ctx);
        if (Block != EPI_MDSS_BLK_DISP_CC && !hw->GdscPowered && hw->EnforceNoMdssWhenGdscOff)
        {
            ++hw->IllegalMdssAccesses;
            return;
        }
        if (Block == EPI_MDSS_BLK_DISP_CC)
        {
            ++hw->DispCcWrites;
            if ((Offset == EPI_DISPCC_BYTE0_CMD || Offset == EPI_DISPCC_PCLK0_CMD || Offset == EPI_DISPCC_ESC0_CMD) &&
                (Value & 1u) != 0u)
            {
                ++hw->RcgUpdatePulses;
            }
        }
        hw->WriteLog.push_back(Key(Block, Offset));

        if (hw->EnforcePhyClockOrder)
        {
            const uint32_t clkCfg1 = hw->Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG1);
            const uint32_t pllCtrl = hw->Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_PLL_CNTRL);
            const uint32_t pllStat = hw->Reg(EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_STATUS);
            // Timing & PLL config must be written with clocks gated and PLL stopped
            if (Block == EPI_MDSS_BLK_DSI0_PLL ||
                (Block == EPI_MDSS_BLK_DSI0_PHY && Offset >= DSI_PHY_TIMING0 && Offset < DSI_PHY_TIMING0 + 56u))
            {
                if ((clkCfg1 & DSI_PHY_CLKS_ON) != 0u || (pllCtrl & 1u) != 0u) { ++hw->OrderViolations; }
            }
            // PHY clocks may only be turned ON after PLL lock bit is set
            if (Block == EPI_MDSS_BLK_DSI0_PHY && Offset == DSI_PHY_CLK_CFG1 && (Value & DSI_PHY_CLKS_ON) != 0u)
            {
                if ((pllStat & DSI_PLL_LOCKED) == 0u) { ++hw->OrderViolations; }
            }
        }

        if (Block == EPI_MDSS_BLK_DSI0_PHY && Offset == DSI_PHY_PLL_CNTRL)
        {
            if ((Value & 1u) != 0u)
            {
                // Keep lock bit initially 1 to verify >=400 us stale-bit guard, or lock at +300 us
                hw->PllLockAtUs = hw->FailPllLock ? 0ULL : (hw->NowUs + 300ULL);
            }
            else
            {
                hw->Reg(EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_STATUS) &= ~DSI_PLL_LOCKED;
                hw->PllLockAtUs = 0ULL;
            }
        }
        if (Block == EPI_MDSS_BLK_DSI0_PHY && Offset == DSI_PHY_RBUF_CTRL)
        {
            if (hw->LastRbuf == 0u && (Value & 1u) != 0u) { ++hw->RbufPulses; }
            hw->LastRbuf = Value;
        }
        if (Block == EPI_MDSS_BLK_DSI0_CTRL && Offset == DSI_SOFT_RESET && Value == 1u)
        {
            if ((hw->Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL) & DSI_CTRL_MODES) != 0u) { ++hw->OrderViolations; }
            ++hw->SoftResetPulses;
        }
        if (Block == EPI_MDSS_BLK_DSI0_CTRL && Offset == DSI_CTRL && (Value & DSI_CTRL_ENABLE) != 0u)
        {
            hw->Lp11ReadyAtUs = hw->FailLp11 ? 0ULL : (hw->NowUs + 150ULL);
        }
        if (Block == EPI_MDSS_BLK_INTF1 && Offset == INTF_TE_CONFIG)
        {
            hw->SawTeConfigWrite = true;
        }
        if (Block == EPI_MDSS_BLK_INTF1 && Offset == INTF_AUTOREFRESH && hw->SawTeConfigWrite)
        {
            hw->SawAutoRefreshAfterTe = true;
        }
        hw->Reg(Block, Offset) = Value;
    }

    static void DelayUs(void* Ctx, unsigned int Us)
    {
        static_cast<MockMdssHw*>(Ctx)->NowUs += Us;
    }

    EPI_MDSS_MMIO_OPS Ops()
    {
        EPI_MDSS_MMIO_OPS ops = { this, Read32, Write32, DelayUs };
        return ops;
    }
};

// ============================================================================
// Suite 1: Golden MDSS Snapshot Capture / Wipe / Restore / Overrides / Fail-Closed
// ============================================================================

static void TestMdssSnapshot()
{
    g_Suite = "MDSS_SNAP";

    // Verify physical block map against SM7325 spacewar.dts
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_WRAP)      == 0x0AE00000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_MDP_TOP)   == 0x0AE01000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_VIG0)      == 0x0AE05000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_CTL0)      == 0x0AE16000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_INTF1)     == 0x0AE36000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_LM0)       == 0x0AE45000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_PP0)       == 0x0AE6A000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_DSC0)      == 0x0AE81000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_DSI0_CTRL) == 0x0AE94000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_DSI0_PHY)  == 0x0AE94400ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_DSI0_PLL)  == 0x0AE94900ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_DISP_CC)   == 0x0AF00000ULL);
    CHECK(EpiMdssBlockPhysAddr(EPI_MDSS_BLK_COUNT)     == 0ULL);

    MockMdssHw hw;
    hw.PopulateGoldenSpacewar();
    EPI_MDSS_MMIO_OPS ops = hw.Ops();
    EPI_MDSS_SNAPSHOT snap = {};

    // Fail-closed capture when GDSC is OFF -> zero 0x0AE* accesses!
    hw.GdscPowered = false;
    CHECK(EpiMdssCaptureSnapshot(&ops, &snap) == EPI_MDSS_ERR_GDSC_OFF);
    CHECK(snap.Valid == 0u);
    CHECK(hw.IllegalMdssAccesses == 0u);

    // Invalid arg checks
    CHECK(EpiMdssCaptureSnapshot(nullptr, &snap) == EPI_MDSS_ERR_INVALID_ARG);
    CHECK(EpiMdssCaptureSnapshot(&ops, nullptr) == EPI_MDSS_ERR_INVALID_ARG);
    CHECK(EpiMdssRestorePhyPll(&ops, &snap, 5000u) == EPI_MDSS_ERR_SNAP_INVALID);
    CHECK(EpiMdssRestoreDsiCtrl(&ops, &snap, 2000u) == EPI_MDSS_ERR_SNAP_INVALID);
    CHECK(EpiMdssRestoreMdpPipeline(&ops, &snap, 0u, 60u) == EPI_MDSS_ERR_SNAP_INVALID);

    // Capture golden snapshot with GDSC ON
    hw.GdscPowered = true;
    CHECK(EpiMdssCaptureSnapshot(&ops, &snap) == EPI_MDSS_OK);
    CHECK(snap.Valid == 1u);
    CHECK(snap.Version == EPI_MDSS_SNAPSHOT_VERSION);
    CHECK(snap.Lines == 2400u);
    CHECK(hw.IllegalMdssAccesses == 0u);

    // Save golden map copy for bit-exact comparison later
    const auto goldenRegs = hw.Regs;

    // Test GDSC verification: delayed power-on succeeds, stuck GDSC fails closed
    hw.GdscPowered = false;
    hw.NowUs = 0;
    hw.GdscReadyAtUs = 300;
    CHECK(EpiMdssVerifyGdscOn(&ops, 5000u) == EPI_MDSS_OK);
    CHECK(hw.NowUs == 300u);

    hw.GdscPowered = false;
    hw.FailGdsc = true;
    hw.GdscReadyAtUs = 0;
    CHECK(EpiMdssVerifyGdscOn(&ops, 500u) == EPI_MDSS_ERR_GDSC_TIMEOUT);

    // Simulate full GDSC collapse (zero ALL MDSS registers) then power GDSC back ON
    hw.FailGdsc = false;
    hw.GdscPowered = true;
    hw.WipeMdssBlocks();
    hw.EnforcePhyClockOrder = true;

    // R2: Restore DSI0 PHY v4.1 + 5 nm PLL
    CHECK(EpiMdssRestorePhyPll(&ops, &snap, 5000u) == EPI_MDSS_OK);
    CHECK(hw.OrderViolations == 0u);
    CHECK(hw.RbufPulses == 1u);
    for (uint32_t i = 0; i < EPI_SNAP_PHY_CMN_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapPhyCmnOffs[i];
        CHECK(hw.Reg(EPI_MDSS_BLK_DSI0_PHY, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_DSI0_PHY, off)));
    }
    for (uint32_t i = 0; i < EPI_SNAP_PHY_LANE_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapPhyLaneOffs[i];
        CHECK(hw.Reg(EPI_MDSS_BLK_DSI0_PHY, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_DSI0_PHY, off)));
    }
    for (uint32_t i = 0; i < EPI_SNAP_PLL_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapPllOffs[i];
        CHECK(hw.Reg(EPI_MDSS_BLK_DSI0_PLL, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_DSI0_PLL, off)));
    }

    // R3: Restore DSI0 Controller into LP11 Command Mode
    CHECK(EpiMdssRestoreDsiCtrl(&ops, &snap, 2000u) == EPI_MDSS_OK);
    CHECK(hw.OrderViolations == 0u);
    CHECK(hw.SoftResetPulses == 1u);
    for (uint32_t i = 0; i < EPI_SNAP_DSI_CTRL_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapDsiCtrlOffs[i];
        CHECK(hw.Reg(EPI_MDSS_BLK_DSI0_CTRL, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_DSI0_CTRL, off)));
    }

    // R6: Restore MDP / DPU 7.2 Pipeline with live W-4b SRC0_ADDR + 120 Hz TE_CONFIG override
    const uint32_t kLivePrimaryPa = 0x9C400000u;
    CHECK(EpiMdssRestoreMdpPipeline(&ops, &snap, kLivePrimaryPa, 120u) == EPI_MDSS_OK);
    CHECK(hw.SawAutoRefreshAfterTe);
    CHECK(hw.Reg(EPI_MDSS_BLK_VIG0, EPI_VIG0_SRC0_ADDR) == kLivePrimaryPa);
    CHECK(hw.Reg(EPI_MDSS_BLK_INTF1, INTF_TE_CONFIG) == 0x00180042u); // 120 Hz TE
    CHECK(hw.Reg(EPI_MDSS_BLK_PP0, EPI_PP0_SYNC_CONFIG_VSYNC) == 0x00180042u);
    CHECK(hw.Reg(EPI_MDSS_BLK_INTF1, EPI_INTF1_INTR_EN) == 0u);       // stays masked until R7 VSync re-arm
    CHECK(hw.Reg(EPI_MDSS_BLK_INTF1, INTF_AUTOREFRESH) == 0x80000001u);
    CHECK(hw.Reg(EPI_MDSS_BLK_CTL0, EPI_CTL0_DSC_FLUSH) == 0x1u);
    CHECK(hw.Reg(EPI_MDSS_BLK_CTL0, EPI_CTL0_INTF_FLUSH) == 0x2u);
    CHECK(hw.Reg(EPI_MDSS_BLK_CTL0, EPI_CTL0_FLUSH) == EPI_CTL0_FLUSH_PIPELINE);

    // Bit-exact check across MDP_TOP, VIG0 (except overridden SRC0_ADDR), LM0, DSC0 (incl. all 15 RC tables), CTL0
    for (uint32_t i = 0; i < EPI_SNAP_MDP_TOP_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapMdpTopOffs[i];
        CHECK(hw.Reg(EPI_MDSS_BLK_MDP_TOP, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_MDP_TOP, off)));
    }
    for (uint32_t i = 0; i < EPI_SNAP_VIG0_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapVig0Offs[i];
        if (off == EPI_VIG0_SRC0_ADDR) { continue; }
        CHECK(hw.Reg(EPI_MDSS_BLK_VIG0, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_VIG0, off)));
    }
    for (uint32_t i = 0; i < EPI_SNAP_LM0_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapLm0Offs[i];
        CHECK(hw.Reg(EPI_MDSS_BLK_LM0, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_LM0, off)));
    }
    for (uint32_t i = 0; i < EPI_SNAP_DSC0_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapDsc0Offs[i];
        CHECK(hw.Reg(EPI_MDSS_BLK_DSC0, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_DSC0, off)));
    }
    for (uint32_t i = 0; i < EPI_SNAP_CTL0_COUNT; ++i)
    {
        const uint32_t off = g_EpiSnapCtl0Offs[i];
        CHECK(hw.Reg(EPI_MDSS_BLK_CTL0, off) == goldenRegs.at(MockMdssHw::Key(EPI_MDSS_BLK_CTL0, off)));
    }

    // Verify 90 Hz and 60 Hz TE overrides + default boot FB fallback when LiveSrc0Addr == 0
    CHECK(EpiMdssRestoreMdpPipeline(&ops, &snap, 0u, 90u) == EPI_MDSS_OK);
    CHECK(hw.Reg(EPI_MDSS_BLK_VIG0, EPI_VIG0_SRC0_ADDR) == EPI_VIG0_BOOT_FB_PA);
    CHECK(hw.Reg(EPI_MDSS_BLK_INTF1, INTF_TE_CONFIG) == 0x00180058u);
    CHECK(EpiMdssRestoreMdpPipeline(&ops, &snap, 0u, 60u) == EPI_MDSS_OK);
    CHECK(hw.Reg(EPI_MDSS_BLK_INTF1, INTF_TE_CONFIG) == 0x00180085u);

    // Fail-closed PLL timeout (must leave PHY clocks OFF!)
    hw.WipeMdssBlocks();
    hw.FailPllLock = true;
    CHECK(EpiMdssRestorePhyPll(&ops, &snap, 1000u) == EPI_MDSS_ERR_PLL_TIMEOUT);
    CHECK((hw.Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG1) & DSI_PHY_CLKS_ON) == 0u);
    CHECK(hw.OrderViolations == 0u);

    // Fail-closed LP11 timeout
    hw.FailPllLock = false;
    hw.FailLp11 = true;
    CHECK(EpiMdssRestoreDsiCtrl(&ops, &snap, 500u) == EPI_MDSS_ERR_LP11_TIMEOUT);
    CHECK(hw.IllegalMdssAccesses == 0u);

    // Alias EpiMdssSnapshotCapture & DISP_CC RCG mux restore (no-op when preserved, updates when reset)
    hw.PopulateGoldenSpacewar();
    EPI_MDSS_SNAPSHOT snap2 = {};
    CHECK(EpiMdssSnapshotCapture(&ops, &snap2) == EPI_MDSS_OK);
    CHECK(snap2.Valid == 1u && snap2.Lines == 2400u);
    hw.DispCcWrites = 0;
    hw.RcgUpdatePulses = 0;
    CHECK(EpiMdssRestoreDispCcMuxes(&ops, &snap2, 500u) == EPI_MDSS_OK);
    CHECK(hw.DispCcWrites == 0u && hw.RcgUpdatePulses == 0u); // zero writes when PEP0 preserved RCGs!

    // Simulate PEP0 resetting BYTE0_CFG and PCLK0_CFG to XO (0)
    hw.Reg(EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_BYTE0_CFG) = 0u;
    hw.Reg(EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_CFG) = 0u;
    CHECK(EpiMdssRestoreDispCcMuxes(&ops, &snap2, 500u) == EPI_MDSS_OK);
    CHECK(hw.RcgUpdatePulses == 2u);
    CHECK(hw.Reg(EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_BYTE0_CFG) ==
          EpiSnapFindValue(g_EpiSnapDispCcOffs, snap2.DispCc, EPI_SNAP_DISPCC_COUNT, EPI_DISPCC_BYTE0_CFG, 0u));
    CHECK(hw.Reg(EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_CFG) ==
          EpiSnapFindValue(g_EpiSnapDispCcOffs, snap2.DispCc, EPI_SNAP_DISPCC_COUNT, EPI_DISPCC_PCLK0_CFG, 0u));

    // Stuck RCG update bit fails closed
    hw.Reg(EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_BYTE0_CFG) = 0u;
    hw.FailRcgUpdate = true;
    CHECK(EpiMdssRestoreDispCcMuxes(&ops, &snap2, 100u) == EPI_MDSS_ERR_RCG_TIMEOUT);
    hw.FailRcgUpdate = false;

    // T4 + T5 teardown helper: quiesces INTF1 & DSI0, disables DSI_CTRL/PHY/PLL/RBUF/CTRL0
    hw.PopulateGoldenSpacewar();
    hw.Reg(EPI_MDSS_BLK_INTF1, INTF_WR_LINE) = 0u;
    hw.Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_STATUS0) = 0u;
    hw.Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_LANE_STATUS) = DSI_LANES_STOPPED;
    CHECK(EpiMdssTeardownDsiAndPhy(&ops, 2400u, 10000u) == EPI_MDSS_OK);
    CHECK((hw.Reg(EPI_MDSS_BLK_INTF1, INTF_TE_CONFIG) & INTF_TE_EXTERNAL) == 0u);
    CHECK((hw.Reg(EPI_MDSS_BLK_INTF1, INTF_AUTOREFRESH) & INTF_AUTOREFRESH_ON) == 0u);
    CHECK((hw.Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL) & DSI_CTRL_MODES) == 0u);
    CHECK((hw.Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CLK_CFG1) & DSI_PHY_CLKS_ON) == 0u);
    CHECK(hw.Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_PLL_CNTRL) == 0u);
    CHECK(hw.Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_RBUF_CTRL) == 0u);
    CHECK(hw.Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_CTRL0) == 0u);

    // T4 fail-closed when DSI0 stays busy (must NOT disable PHY/PLL mid-transfer!)
    hw.PopulateGoldenSpacewar();
    hw.Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_STATUS0) = DSI_STATUS0_MDP_BUSY;
    CHECK(EpiMdssTeardownDsiAndPhy(&ops, 2400u, 1000u) == EPI_MDSS_ERR_IDLE_TIMEOUT);
    CHECK((hw.Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL) & DSI_CTRL_ENABLE) != 0u);
    CHECK(hw.Reg(EPI_MDSS_BLK_DSI0_PHY, DSI_PHY_PLL_CNTRL) == 1u);
}

// ============================================================================
// Suite 2: Atomic EPI_MDSS_POWER_GUARD (Zero MMIO When GDSC OFF)
// ============================================================================

static void TestPowerGuard()
{
    g_Suite = "POWER_GUARD";

    EPI_MDSS_POWER_GUARD guard;
    guard.Init(true);
    CHECK(guard.IsPowered());
    CHECK(guard.GetActiveReaders() == 0);

    // Nested readers drain cleanly
    CHECK(guard.TryEnterMmio());
    CHECK(guard.TryEnterMmio());
    CHECK(guard.GetActiveReaders() == 2);

    // Cannot complete collapse while readers are active (fails closed on timeout!)
    uint32_t delayCalls = 0;
    auto countDelay = [](void* ctx, unsigned int) { ++(*static_cast<uint32_t*>(ctx)); };
    CHECK(!guard.BeginPowerCollapse(countDelay, &delayCalls, 100u));
    CHECK(!guard.IsPowered());       // new entries are immediately refused!
    CHECK(!guard.TryEnterMmio());    // rejected while collapsing
    CHECK(guard.GetActiveReaders() == 2);
    CHECK(guard.RejectedEnters == 1);

    // Drain active readers -> collapse now succeeds cleanly
    guard.LeaveMmio();
    guard.LeaveMmio();
    CHECK(guard.GetActiveReaders() == 0);
    CHECK(guard.BeginPowerCollapse(countDelay, &delayCalls, 100u));
    CHECK(guard.CollapseCount == 1);
    CHECK(!guard.TryEnterMmio());
    CHECK(guard.RejectedEnters == 2);

    // EndPowerRestore re-enables MMIO
    guard.EndPowerRestore();
    CHECK(guard.IsPowered());
    CHECK(guard.RestoreCount == 1);
    CHECK(guard.TryEnterMmio());
    guard.LeaveMmio();

    // Free C++ wrappers & RAII EPI_MDSS_MMIO_LEASE
    CHECK(EpiMdssGuardIsPowered(&guard));
    CHECK(!EpiMdssGuardIsPowered(nullptr));
    CHECK(!EpiMdssGuardTryEnter(nullptr));
    {
        EPI_MDSS_MMIO_LEASE lease(&guard);
        CHECK(lease.Acquired() && static_cast<bool>(lease));
        CHECK(guard.GetActiveReaders() == 1);
    }
    CHECK(guard.GetActiveReaders() == 0);
    CHECK(EpiMdssGuardBeginCollapse(&guard, countDelay, &delayCalls, 100u));
    CHECK(!EpiMdssGuardIsPowered(&guard));
    {
        EPI_MDSS_MMIO_LEASE lease(&guard);
        CHECK(!lease.Acquired() && !static_cast<bool>(lease));
        CHECK(guard.GetActiveReaders() == 0);
    }
    EpiMdssGuardEndRestore(&guard);
    CHECK(EpiMdssGuardIsPowered(&guard));

    // Multi-threaded stress test: 4 readers vs 1 power-collapse/restore thread.
    // Assert ZERO reader MMIO accesses occur while gdscOn == false!
    guard.Init(true);
    std::atomic<int> readyReaders{ 0 };
    std::atomic<bool> stop{ false };
    std::atomic<bool> gdscOn{ true };
    std::atomic<uint64_t> totalReads{ 0 };
    std::atomic<uint64_t> badReads{ 0 };

    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t)
    {
        readers.emplace_back([&]() {
            readyReaders.fetch_add(1, std::memory_order_release);
            while (!stop.load(std::memory_order_relaxed))
            {
                if (guard.TryEnterMmio())
                {
                    if (!gdscOn.load(std::memory_order_seq_cst))
                    {
                        badReads.fetch_add(1, std::memory_order_relaxed);
                    }
                    totalReads.fetch_add(1, std::memory_order_relaxed);
                    guard.LeaveMmio();
                }
            }
        });
    }

    // Wait until all 4 reader threads have launched and completed at least one read.
    while (readyReaders.load(std::memory_order_acquire) < 4 || totalReads.load(std::memory_order_relaxed) == 0ULL)
    {
        std::this_thread::yield();
    }

    auto yieldDelay = [](void*, unsigned int) { std::this_thread::yield(); };
    for (int cycle = 0; cycle < 200; ++cycle)
    {
        const bool drained = guard.BeginPowerCollapse(yieldDelay, nullptr, 5000000u);
        CHECK(drained);
        gdscOn.store(false, std::memory_order_seq_cst);
        std::this_thread::yield();
        CHECK(guard.GetActiveReaders() == 0);
        gdscOn.store(true, std::memory_order_seq_cst);
        guard.EndPowerRestore();
        std::this_thread::yield();
    }

    stop.store(true, std::memory_order_relaxed);
    for (auto& th : readers) { th.join(); }

    CHECK(badReads.load() == 0ULL);
    CHECK(totalReads.load() > 0ULL);
    CHECK(guard.GetActiveReaders() == 0);
    CHECK(guard.CollapseCount == 200);
    CHECK(guard.RestoreCount == 200);
}

// ============================================================================
// Suite 3: RM692E5 <DSIInitSequence> & LP CMD DMA Chunker
// ============================================================================

struct DecodedDmaPkt
{
    uint8_t DsiType;
    uint8_t Flags;
    std::vector<uint8_t> Data;
};

static bool DecodeDmaChunk(const uint8_t* buf, uint32_t bytes, std::vector<DecodedDmaPkt>& out)
{
    if (bytes == 0u || (bytes & 3u) != 0u || bytes > EPI_DSI_DMA_MAX_BYTES) { return false; }
    uint32_t off = 0u;
    while (off < bytes)
    {
        if (off + 4u > bytes) { return false; }
        const uint8_t b0 = buf[off + 0u];
        const uint8_t b1 = buf[off + 1u];
        const uint8_t dt = buf[off + 2u];
        const uint8_t fl = buf[off + 3u];
        DecodedDmaPkt p = {};
        p.DsiType = dt;
        p.Flags = fl;
        uint32_t pktLen = 0u;
        if (dt == EPI_DCS_TYPE_SHORT_0)
        {
            if ((fl & EPI_DSI_DMA_FLAG_LONG) != 0u || b1 != 0u) { return false; }
            p.Data.push_back(b0);
            pktLen = 4u;
        }
        else if (dt == EPI_DCS_TYPE_SHORT_1)
        {
            if ((fl & EPI_DSI_DMA_FLAG_LONG) != 0u) { return false; }
            p.Data.push_back(b0);
            p.Data.push_back(b1);
            pktLen = 4u;
        }
        else if (dt == EPI_DCS_TYPE_LONG)
        {
            if ((fl & EPI_DSI_DMA_FLAG_LONG) == 0u) { return false; }
            const uint32_t wc = static_cast<uint32_t>(b0) | (static_cast<uint32_t>(b1) << 8);
            const uint32_t padded = (wc + 3u) & ~3u;
            pktLen = 4u + padded;
            if (wc == 0u || off + pktLen > bytes) { return false; }
            for (uint32_t i = 0; i < wc; ++i) { p.Data.push_back(buf[off + 4u + i]); }
            for (uint32_t i = wc; i < padded; ++i)
            {
                if (buf[off + 4u + i] != EPI_DSI_DMA_PAD_BYTE) { return false; }
            }
        }
        else
        {
            return false;
        }
        const bool isFinal = (off + pktLen == bytes);
        const bool hasLast = (fl & EPI_DSI_DMA_FLAG_LAST) != 0u;
        if (isFinal != hasLast) { return false; }
        out.push_back(p);
        off += pktLen;
    }
    return true;
}

static void VerifyAgainstXmlFile(const char* xmlPath)
{
    std::ifstream f(xmlPath);
    CHECK(f.is_open());
    if (!f.is_open()) { return; }

    bool inInit = false;
    std::vector<std::vector<uint8_t>> xmlCmds;
    std::vector<uint32_t> xmlWaits;
    std::string line;
    while (std::getline(f, line))
    {
        if (line.find("<DSIInitSequence>") != std::string::npos) { inInit = true; continue; }
        if (line.find("</DSIInitSequence>") != std::string::npos) { break; }
        if (!inInit) { continue; }
        std::istringstream iss(line);
        std::string tok;
        std::vector<uint8_t> bytes;
        while (iss >> tok)
        {
            bytes.push_back(static_cast<uint8_t>(std::strtoul(tok.c_str(), nullptr, 16)));
        }
        if (bytes.empty()) { continue; }
        if (bytes[0] == 0xFFu && bytes.size() == 2u)
        {
            xmlWaits.push_back(bytes[1]);
        }
        else
        {
            xmlCmds.push_back(bytes);
        }
    }

    CHECK(xmlCmds.size() == EPI_RM692E5_INIT_CMD_COUNT);
    CHECK(xmlWaits.size() == 2u && xmlWaits[0] == 0x32u && xmlWaits[1] == 0x01u);

    for (size_t i = 0; i < xmlCmds.size() && i < EPI_RM692E5_INIT_CMD_COUNT; ++i)
    {
        const auto& x = xmlCmds[i];
        const EPI_DCS_CMD& c = g_EpiRm692e5InitSeq[i];
        const size_t payloadLen = x.size() - 1u;
        CHECK(c.Len == payloadLen);
        const uint8_t wantType = (payloadLen > 2u) ? static_cast<uint8_t>(EPI_DCS_TYPE_LONG) : x[0];
        CHECK(c.DsiType == wantType);
        for (size_t k = 0; k < payloadLen && k < 4u; ++k)
        {
            CHECK(c.Data[k] == x[1u + k]);
        }
    }
}

static void TestRm692e5ColdInit(const char* xmlPath)
{
    g_Suite = "RM692E5_COLD";

    // Exact counts and anchor indices
    CHECK(EPI_RM692E5_INIT_CMD_COUNT == 106u);
    CHECK(EPI_RM692E5_DSC_PPS_COUNT == 88u);
    CHECK(g_EpiRm692e5InitSeq[0].Data[0] == 0xFEu && g_EpiRm692e5InitSeq[0].Data[1] == 0x40u);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_REFRESH].Data[0] == 0xBDu);
    CHECK(g_EpiRm692e5InitSeq[2].Data[0] == 0xFEu && g_EpiRm692e5InitSeq[2].Data[1] == 0xD2u);
    // Spot-check DSC 1.1 PPS start, mid, and commit bytes
    CHECK(g_EpiRm692e5InitSeq[3].Data[0] == 0x50u && g_EpiRm692e5InitSeq[3].Data[1] == 0x11u);
    CHECK(g_EpiRm692e5InitSeq[4].Data[0] == 0x51u && g_EpiRm692e5InitSeq[4].Data[1] == 0xABu);
    CHECK(g_EpiRm692e5InitSeq[18].Data[0] == 0x60u && g_EpiRm692e5InitSeq[18].Data[1] == 0xE8u);
    CHECK(g_EpiRm692e5InitSeq[81].Data[0] == 0x9Fu && g_EpiRm692e5InitSeq[81].Data[1] == 0xF4u);
    CHECK(g_EpiRm692e5InitSeq[90].Data[0] == 0xA0u && g_EpiRm692e5InitSeq[90].Data[1] == 0x80u);
    // Brightness & sleep/display-on tail
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_BRIGHTNESS].DsiType == EPI_DCS_TYPE_LONG);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_BRIGHTNESS].Len == 3u);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_BRIGHTNESS].Data[0] == 0x51u);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_SLEEP_OUT].DsiType == EPI_DCS_TYPE_SHORT_0);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_SLEEP_OUT].Data[0] == 0x11u);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_SLEEP_OUT].WaitMs == 60u);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_DISPLAY_ON].DsiType == EPI_DCS_TYPE_SHORT_0);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_DISPLAY_ON].Data[0] == 0x29u);
    CHECK(g_EpiRm692e5InitSeq[EPI_RM692E5_IDX_DISPLAY_ON].WaitMs == 20u);

    if (xmlPath != nullptr && xmlPath[0] != '\0')
    {
        VerifyAgainstXmlFile(xmlPath);
    }

    // Full 4 KiB buffer packing across refresh rates (60/90/120 Hz) and brightness levels
    struct RateCase { uint32_t hz; uint8_t wantBd; uint32_t bl; uint8_t wantHi; uint8_t wantLo; };
    const RateCase cases[] =
    {
        {  60u, 0x00u, 0x0010u, 0x00u, 0x10u },
        {  90u, 0x06u, 0x0800u, 0x08u, 0x00u },
        { 120u, 0x07u, 0x0FFEu, 0x0Fu, 0xFEu },
        {  75u, 0x00u, 0x9999u, 0x0Fu, 0xFFu }, // unknown Hz -> 60 Hz fallback, brightness clamped to 0x0FFF
    };

    for (const auto& tc : cases)
    {
        uint8_t dma[EPI_DSI_DMA_MAX_BYTES + 16];
        std::memset(dma, 0xCC, sizeof(dma));
        unsigned int nextIdx = 0u, bytes = 0u, waitMs = 0u, cmds = 0u;

        // Chunk 0: cmds 0..104 (stops at SLEEP_OUT waitMs=60). 104 short (4 B) + 1 long (8 B) = 424 B.
        CHECK(EpiDsiPackColdInitDma(dma, EPI_DSI_DMA_MAX_BYTES, &nextIdx, tc.hz, tc.bl, &bytes, &waitMs, &cmds));
        CHECK(nextIdx == 105u);
        CHECK(cmds == 105u);
        CHECK(bytes == 424u);
        CHECK((bytes & 3u) == 0u);
        CHECK(waitMs == 60u);

        std::vector<DecodedDmaPkt> pkts;
        CHECK(DecodeDmaChunk(dma, bytes, pkts));
        CHECK(pkts.size() == 105u);
        CHECK(pkts[EPI_RM692E5_IDX_REFRESH].DsiType == 0x15u);
        CHECK(pkts[EPI_RM692E5_IDX_REFRESH].Data[0] == 0xBDu && pkts[EPI_RM692E5_IDX_REFRESH].Data[1] == tc.wantBd);
        CHECK(pkts[EPI_RM692E5_IDX_BRIGHTNESS].DsiType == 0x39u);
        CHECK(pkts[EPI_RM692E5_IDX_BRIGHTNESS].Data.size() == 3u);
        CHECK(pkts[EPI_RM692E5_IDX_BRIGHTNESS].Data[0] == 0x51u);
        CHECK(pkts[EPI_RM692E5_IDX_BRIGHTNESS].Data[1] == tc.wantHi);
        CHECK(pkts[EPI_RM692E5_IDX_BRIGHTNESS].Data[2] == tc.wantLo);
        CHECK(pkts[EPI_RM692E5_IDX_SLEEP_OUT].DsiType == 0x05u && pkts[EPI_RM692E5_IDX_SLEEP_OUT].Data[0] == 0x11u);
        CHECK((pkts[EPI_RM692E5_IDX_SLEEP_OUT].Flags & EPI_DSI_DMA_FLAG_LAST) != 0u);

        // Chunk 1: cmd 105 (DISPLAY_ON, 4 B, waitMs=20)
        CHECK(EpiDsiPackColdInitDma(dma, EPI_DSI_DMA_MAX_BYTES, &nextIdx, tc.hz, tc.bl, &bytes, &waitMs, &cmds));
        CHECK(nextIdx == 106u && cmds == 1u && bytes == 4u && waitMs == 20u);
        CHECK(DecodeDmaChunk(dma, bytes, pkts));
        CHECK(pkts.size() == 106u);
        CHECK(pkts[105].DsiType == 0x05u && pkts[105].Data[0] == 0x29u);

        // Next call: complete -> true with bytes == 0
        CHECK(EpiDsiPackColdInitDma(dma, EPI_DSI_DMA_MAX_BYTES, &nextIdx, tc.hz, tc.bl, &bytes, &waitMs, &cmds));
        CHECK(bytes == 0u && waitMs == 0u && cmds == 0u);

        // Canary untouched
        for (size_t k = EPI_DSI_DMA_MAX_BYTES; k < sizeof(dma); ++k) { CHECK(dma[k] == 0xCCu); }
    }

    // Tight small-buffer chunking tests (64 B, 12 B, 8 B) with canary guards & exact reconstruction
    const uint32_t smallCaps[] = { 64u, 12u, 8u };
    for (uint32_t cap : smallCaps)
    {
        struct ReplayCtx { std::vector<DecodedDmaPkt> pkts; std::vector<uint32_t> waits; uint32_t cap; };
        ReplayCtx rctx = { {}, {}, cap };
        std::vector<uint8_t> buf(cap + 16u, 0xA5u);

        auto commitFn = [](void* c, const unsigned char* b, unsigned int n) -> bool {
            ReplayCtx* rc = static_cast<ReplayCtx*>(c);
            if (n == 0u || n > rc->cap || (n & 3u) != 0u) { return false; }
            return DecodeDmaChunk(b, n, rc->pkts);
        };
        auto delayFn = [](void* c, unsigned int ms) {
            static_cast<ReplayCtx*>(c)->waits.push_back(ms);
        };

        unsigned int chunks = 0u;
        CHECK(EpiDsiReplayColdInit(buf.data(), cap, 120u, 0x0456u, commitFn, delayFn, &rctx, &chunks));
        CHECK(rctx.pkts.size() == EPI_RM692E5_INIT_CMD_COUNT);
        CHECK(rctx.waits.size() == 2u && rctx.waits[0] == 60u && rctx.waits[1] == 20u);
        CHECK(chunks > 2u);
        CHECK(rctx.pkts[EPI_RM692E5_IDX_REFRESH].Data[1] == 0x07u);
        CHECK(rctx.pkts[EPI_RM692E5_IDX_BRIGHTNESS].Data[1] == 0x04u);
        CHECK(rctx.pkts[EPI_RM692E5_IDX_BRIGHTNESS].Data[2] == 0x56u);
        for (uint32_t k = cap; k < cap + 16u; ++k) { CHECK(buf[k] == 0xA5u); }
    }

    // Buffer-overflow & invalid-arg rejection tests
    {
        uint8_t tiny[8] = { 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE };
        unsigned int idx = 0u, bytes = 0u, waitMs = 0u;
        CHECK(!EpiDsiPackColdInitDma(nullptr, 4096u, &idx, 60u, 2048u, &bytes, &waitMs));
        CHECK(!EpiDsiPackColdInitDma(tiny, 0u, &idx, 60u, 2048u, &bytes, &waitMs));
        CHECK(!EpiDsiPackColdInitDma(tiny, 3u, &idx, 60u, 2048u, &bytes, &waitMs));

        // Index 103 is 8-byte brightness long write: 4-byte buffer MUST fail closed without touching tiny[4..7]!
        idx = EPI_RM692E5_IDX_BRIGHTNESS;
        CHECK(!EpiDsiPackColdInitDma(tiny, 4u, &idx, 60u, 0x0800u, &bytes, &waitMs));
        CHECK(idx == EPI_RM692E5_IDX_BRIGHTNESS && bytes == 0u);
        for (int k = 0; k < 8; ++k) { CHECK(tiny[k] == 0xEEu); }

        // Exact 8-byte buffer succeeds for brightness long write and matches epi_dsi.cxx format (03 00 39 C0 51 hi lo FF)
        CHECK(EpiDsiPackColdInitDma(tiny, 8u, &idx, 60u, 0x0FFEu, &bytes, &waitMs));
        CHECK(bytes == 8u && idx == EPI_RM692E5_IDX_SLEEP_OUT);
        CHECK(tiny[0] == 3u && tiny[1] == 0u && tiny[2] == 0x39u && tiny[3] == 0xC0u);
        CHECK(tiny[4] == 0x51u && tiny[5] == 0x0Fu && tiny[6] == 0xFEu && tiny[7] == 0xFFu);
    }
}

// ============================================================================
// Suite 4: EPI_DEEP_STANDBY_STATE Mode 0/1/2/3 & 2-Strike Rollback
// ============================================================================

static void TestDeepStandbyStateMachine()
{
    g_Suite = "DEEP_STANDBY";

    // Mode 0 (Off): always blocked
    {
        EPI_DEEP_STANDBY_STATE s;
        s.Init(EPI_DEEP_STANDBY_OFF, 0u, 0u);
        CHECK(!s.CheckBootStrike());
        CHECK(!s.BeginAttempt());
        CHECK(s.LastReason == EPI_DS_REASON_DISABLED);
        CHECK(s.InProgress == 0u && s.Mode == EPI_DEEP_STANDBY_OFF);
    }

    // Mode 1 (Stage C1 PoFx Probe): never permits GDSC collapse, never trips rollback
    {
        EPI_DEEP_STANDBY_STATE s;
        s.Init(EPI_DEEP_STANDBY_POFX_PROBE, 0u, 0u);
        CHECK(!s.CheckBootStrike());
        CHECK(!s.BeginAttempt());
        CHECK(s.LastReason == EPI_DS_REASON_PROBE_ONLY);
        CHECK(s.Mode == EPI_DEEP_STANDBY_POFX_PROBE && s.InProgress == 0u && s.AutoDisabled == 0u);
    }

    // Mode 2 (Stage C2 OneShot): clears Mode->0 BEFORE hardware teardown, succeeds once, then stays off
    {
        EPI_DEEP_STANDBY_STATE s;
        s.Init(EPI_DEEP_STANDBY_ONESHOT, 0u, 0u);
        CHECK(!s.CheckBootStrike());
        CHECK(s.BeginAttempt());
        CHECK(s.Mode == EPI_DEEP_STANDBY_OFF); // cleared immediately for disk persistence
        CHECK(s.InProgress == 1u && s.AttemptActive == 1u);
        CHECK(!s.BeginAttempt());              // re-entrant attempt blocked
        s.CommitSuccess();
        CHECK(s.InProgress == 0u && s.AttemptActive == 0u && s.SuccessCycles == 1u && s.Strikes == 0u);
        CHECK(!s.BeginAttempt());              // one-shot exhausted
    }

    // Mode 2 (Stage C2 OneShot) boot strike (machine crashed while InProgress==1)
    {
        EPI_DEEP_STANDBY_STATE s;
        s.Init(EPI_DEEP_STANDBY_ONESHOT, 0u, 1u);
        CHECK(s.CheckBootStrike());
        CHECK(s.Mode == EPI_DEEP_STANDBY_OFF);
        CHECK(s.InProgress == 0u && s.AutoDisabled == 1u && s.LastReason == EPI_DS_REASON_BOOT_STRIKE);
        CHECK(!s.BeginAttempt());
    }

    // Mode 3 (Stage C3 Persistent): successes reset strikes; 1 failure retries; 2 consecutive failures auto-disable
    {
        EPI_DEEP_STANDBY_STATE s;
        s.Init(EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);
        CHECK(!s.CheckBootStrike());

        // Healthy cycle
        CHECK(s.BeginAttempt());
        CHECK(s.Mode == EPI_DEEP_STANDBY_PERSISTENT && s.InProgress == 1u);
        s.CommitSuccess();
        CHECK(s.SuccessCycles == 1u && s.Strikes == 0u);

        // Strike 1 (runtime failure) -> stays enabled for retry
        CHECK(s.BeginAttempt());
        CHECK(!s.RecordFailure(EPI_DS_REASON_PLL_FAIL));
        CHECK(s.Mode == EPI_DEEP_STANDBY_PERSISTENT && s.Strikes == 1u && s.AutoDisabled == 0u);

        // Healthy cycle resets strike counter back to 0!
        CHECK(s.BeginAttempt());
        s.CommitSuccess();
        CHECK(s.Strikes == 0u && s.SuccessCycles == 2u);

        // Now 2 consecutive runtime failures -> automatic rollback to Mode 0!
        CHECK(s.BeginAttempt());
        CHECK(!s.RecordFailure(EPI_DS_REASON_GDSC_FAIL));
        CHECK(s.Strikes == 1u && s.Mode == EPI_DEEP_STANDBY_PERSISTENT);
        CHECK(s.BeginAttempt());
        CHECK(s.RecordFailure(EPI_DS_REASON_NO_FRAMES));
        CHECK(s.Strikes == 2u && s.Mode == EPI_DEEP_STANDBY_OFF && s.AutoDisabled == 1u);
        CHECK(s.LastReason == EPI_DS_REASON_STRIKE_LIMIT);
        CHECK(!s.BeginAttempt());
    }

    // Mode 3 (Stage C3 Persistent): 2 consecutive unfinished boot strikes -> automatic rollback to Mode 0!
    {
        EPI_DEEP_STANDBY_STATE boot1;
        boot1.Init(EPI_DEEP_STANDBY_PERSISTENT, 0u, 1u);
        CHECK(boot1.CheckBootStrike());
        CHECK(boot1.Mode == EPI_DEEP_STANDBY_PERSISTENT && boot1.Strikes == 1u && boot1.AutoDisabled == 0u);
        CHECK(boot1.LastReason == EPI_DS_REASON_BOOT_STRIKE);

        EPI_DEEP_STANDBY_STATE boot2;
        boot2.Init(boot1.Mode, boot1.Strikes, 1u); // crashed again during next attempt
        CHECK(boot2.CheckBootStrike());
        CHECK(boot2.Mode == EPI_DEEP_STANDBY_OFF && boot2.Strikes == 2u && boot2.AutoDisabled == 1u);
        CHECK(boot2.LastReason == EPI_DS_REASON_STRIKE_LIMIT);
        CHECK(!boot2.BeginAttempt());
    }

    // Out-of-range mode (> 3) clamps safely to OFF
    {
        EPI_DEEP_STANDBY_STATE s;
        s.Init(99u, 0u, 0u);
        CHECK(s.Mode == EPI_DEEP_STANDBY_OFF);
        CHECK(!s.BeginAttempt());
    }
}

// ============================================================================
// Suite 5: EPI_FOD_HBM_STATE (C0 Global HBM 0x51 0x0F 0xFE + 10 s Watchdog)
// ============================================================================

static void TestFodHbmStateMachine()
{
    g_Suite = "FOD_HBM";

    EPI_FOD_HBM_STATE hbm;
    hbm.Init(1234u);
    CHECK(hbm.HbmActive == 0u && hbm.SavedUserLevel == 1234u);

    // Slider update while HBM inactive -> applies immediately
    bool applyNow = false;
    uint32_t levelToSend = 0u;
    hbm.UpdateUserBrightness(2000u, &applyNow, &levelToSend);
    CHECK(applyNow && levelToSend == 2000u && hbm.SavedUserLevel == 2000u);

    // Enable FOD Global HBM -> returns 0x0FFE, arms 10 s deadline
    uint32_t target = 0u;
    CHECK(hbm.Enable(1000ULL, &target));
    CHECK(target == EPI_FOD_HBM_LEVEL && target == 0x0FFEu);
    CHECK(hbm.HbmActive == 1u && hbm.SavedUserLevel == 2000u);
    CHECK(hbm.DeadlineMs == 11000ULL && hbm.EnableCount == 1u);

    // Slider update while HBM active -> updates SavedUserLevel WITHOUT overriding 0x0FFE!
    hbm.UpdateUserBrightness(777u, &applyNow, &levelToSend);
    CHECK(!applyNow && levelToSend == EPI_FOD_HBM_LEVEL && hbm.SavedUserLevel == 777u);

    // Re-enable keepalive while active -> refreshes deadline, does NOT clobber SavedUserLevel!
    CHECK(hbm.Enable(6000ULL, &target));
    CHECK(target == EPI_FOD_HBM_LEVEL && hbm.SavedUserLevel == 777u);
    CHECK(hbm.DeadlineMs == 16000ULL && hbm.EnableCount == 1u);

    // Disable -> restores updated SavedUserLevel (777)
    uint32_t restore = 0u;
    CHECK(hbm.Disable(&restore));
    CHECK(restore == 777u && hbm.HbmActive == 0u && hbm.DisableCount == 1u);
    CHECK(!hbm.Disable(&restore)); // idempotent when inactive

    // 10-second OLED burn-in safety watchdog auto-expiry
    CHECK(hbm.Enable(50000ULL, &target));
    CHECK(!hbm.CheckWatchdog(59999ULL, &restore));
    CHECK(hbm.HbmActive == 1u);
    CHECK(hbm.CheckWatchdog(60000ULL, &restore));
    CHECK(hbm.HbmActive == 0u && restore == 777u && hbm.WatchdogExpiries == 1u);
    CHECK(!hbm.CheckWatchdog(70000ULL, &restore));

    // Monotonic 64-bit wrap-safe watchdog check
    CHECK(hbm.Enable(0xFFFFFFFFFFFFEC78ULL, &target)); // UINT64_MAX - 4999
    CHECK(!hbm.CheckWatchdog(4999ULL, &restore));      // elapsed 9999 ms
    CHECK(hbm.CheckWatchdog(5000ULL, &restore));       // elapsed 10000 ms -> expires!
    CHECK(hbm.HbmActive == 0u && restore == 777u && hbm.WatchdogExpiries == 2u);

    // Forced restore on SetPowerState(D3) / StopDevice
    hbm.UpdateUserBrightness(5000u, &applyNow, &levelToSend); // clamped to 4095
    CHECK(applyNow && levelToSend == 4095u && hbm.SavedUserLevel == 4095u);
    CHECK(!hbm.ForceOffOnD3(&restore)); // inactive -> no-op
    CHECK(hbm.Enable(100ULL, &target));
    CHECK(hbm.ForceOffOnD3(&restore));
    CHECK(hbm.HbmActive == 0u && restore == 4095u && hbm.D3ForcedOffs == 1u);
}

// ============================================================================
// Suite 6: epi_pofx.hxx — PEP0 6-Component Table & EpiDeepStandby 0/1/2/3 Modes
// ============================================================================

static void TestPofxComponentTableAndModes()
{
    g_Suite = "POFX_MODES";

    for (unsigned int mode = 0; mode <= 3; ++mode)
    {
        EPI_POFX_STATE state = {};
        EpiPofxInit(&state, mode, 0u, 0u);
        EpiPofxMarkRegistered(&state);
        CHECK(EpiPofxHandleControlRequest(&state, EpiPofxPrepare) == (mode != 0));
        CHECK(!EpiPofxHandleControlRequest(&state, EpiPofxStarted));
        CHECK(!EpiPofxHandleControlRequest(&state, EpiPofxPrepare));
        CHECK(state.Comp0ActiveRef == (mode != 0 ? 1 : 0));
        unsigned int idle[EPI_POFX_COMP_COUNT] = {};
        for (unsigned int n = 0; n < 2; ++n)
        {
            if (EpiPofxShouldCollapseOnStandby(&state) && EpiPofxChangeRef(&state, false))
            {
                ++idle[EPI_POFX_COMP_G0MD];
            }
        }
        CHECK(state.Comp0ActiveRef == (mode == 1 ? 1 : 0));
        CHECK(idle[0] == (mode >= 2 ? 1u : 0u));
        for (unsigned int n = 1; n < EPI_POFX_COMP_COUNT; ++n) { CHECK(idle[n] == 0u); }
        CHECK(EpiPofxChangeRef(&state, true) == (mode >= 2));
        CHECK(!EpiPofxChangeRef(&state, true));
        CHECK(state.Comp0ActiveRef == (mode != 0 ? 1 : 0));
        CHECK(!EpiPofxHandleControlRequest(&state, EpiPofxStopped));
        CHECK(state.Comp0ActiveRef == 0);
        CHECK(EpiPofxHandleControlRequest(&state, EpiPofxStarted) == (mode != 0));
        CHECK(!EpiPofxHandleControlRequest(&state, EpiPofxStarted));
    }

    // Mode 0 (OFF): NUMPOWERCOMPONENTS == 0, descriptors rejected, F-state transitions rejected
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_OFF, 0u, 0u);
        CHECK(EpiPofxGetNumComponents(&st) == 0u);
        CHECK(!EpiPofxShouldCollapseOnStandby(&st));
        EPI_POFX_COMPONENT_DESC desc = {};
        CHECK(!EpiPofxGetComponentDesc(&st, 0u, &desc));
        CHECK(EpiPofxHandleSetFState(&st, 0u, 1u) == EPI_POFX_ERR_DISABLED);
        CHECK(!EpiPofxHandleControlRequest(&st) && st.ControlReqCount == 1u);
    }

    // Mode 1 (Stage C1 Read-Only Probe): 6 PEP0-aligned components, Comp 0 pinned in F0, G4MD/G5MD idle in F1
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_POFX_PROBE, 0u, 0u);
        CHECK(!EpiPofxCheckBootStrike(&st));
        EPI_POFX_STATE probe;
        EpiPofxInit(&probe, EPI_DEEP_STANDBY_POFX_PROBE, 0u, 1u);
        CHECK(!EpiPofxProbeHealthy(&probe, 14u, true));
        CHECK(!EpiPofxProbeHealthy(&probe, 15u, false));
        CHECK(EpiPofxProbeHealthy(&probe, 15u, true));
        CHECK(EpiPofxCheckBootStrike(&probe));
        CHECK(probe.Mode == EPI_DEEP_STANDBY_OFF && probe.NumComponents == 0u);
        CHECK(probe.AutoDisabled && probe.Strikes == 1u && !probe.InProgress);
        CHECK(!EpiPofxCheckBootStrike(&probe));
        CHECK(!EpiPofxProbeHealthy(&probe, 16u, true));
        CHECK(EpiPofxGetNumComponents(&st) == 6u);
        CHECK(!EpiPofxShouldCollapseOnStandby(&st));

        // Verify PEP0 sparse index layout: 0=G0MD, 1..3=dummy F0, 4=G4MD, 5=G5MD
        EPI_POFX_COMPONENT_DESC d = {};
        CHECK(EpiPofxGetComponentDesc(&st, EPI_POFX_COMP_G0MD, &d));
        CHECK(std::strcmp(d.Name, "G0MD_DSI0") == 0);
        CHECK(d.ComponentType == EPI_POFX_COMP_TYPE_OTHER);
        CHECK(d.StateCount == 2u);
        CHECK(d.States[0].TransitionLatency100Ns == 0ULL && d.States[0].ResidencyRequirement100Ns == 0ULL &&
              d.States[0].NominalPowerUw == EPI_POFX_G0MD_F0_POWER_UW);
        CHECK(d.States[1].TransitionLatency100Ns == EPI_POFX_G0MD_F1_LATENCY_100NS &&
              d.States[1].TransitionLatency100Ns > d.States[0].TransitionLatency100Ns &&
              d.States[1].NominalPowerUw < d.States[0].NominalPowerUw && d.States[1].NominalPowerUw == 0u);
        // dxgkrnl strictly forbids ActiveInD3 on DXGK_POWER_COMPONENT_OTHER / non-zero F1 latency.
        CHECK(d.PinF0InD3 == 0u);

        for (unsigned int idx = EPI_POFX_COMP_GPU0; idx <= EPI_POFX_COMP_GPUMEM; ++idx)
        {
            CHECK(EpiPofxGetComponentDesc(&st, idx, &d));
            CHECK(d.StateCount == 1u);
            CHECK(d.States[0].NominalPowerUw > 0u);
            CHECK(EpiPofxHandleSetFState(&st, idx, 0u) == EPI_POFX_OK);
            CHECK(EpiPofxHandleSetFState(&st, idx, 1u) == EPI_POFX_ERR_INVALID_FSTATE);
        }

        CHECK(EpiPofxGetComponentDesc(&st, EPI_POFX_COMP_G4MD, &d));
        CHECK(std::strcmp(d.Name, "G4MD_EDP") == 0 && d.StateCount == 2u && d.DefaultIdleFState == 1u);
        CHECK(EpiPofxHandleSetFState(&st, EPI_POFX_COMP_G4MD, 1u) == EPI_POFX_OK);
        CHECK(st.FState[EPI_POFX_COMP_G4MD] == 1u);

        CHECK(EpiPofxGetComponentDesc(&st, EPI_POFX_COMP_G5MD, &d));
        CHECK(std::strcmp(d.Name, "G5MD_DP") == 0 && d.StateCount == 2u && d.DefaultIdleFState == 1u);
        CHECK(EpiPofxHandleSetFState(&st, EPI_POFX_COMP_G5MD, 1u) == EPI_POFX_OK);
        CHECK(st.FState[EPI_POFX_COMP_G5MD] == 1u);

        // Out-of-bounds index rejected
        CHECK(!EpiPofxGetComponentDesc(&st, 6u, &d));
        CHECK(EpiPofxHandleSetFState(&st, 6u, 0u) == EPI_POFX_ERR_INVALID_COMP);

        // Component 0 F1 transition STRICTLY REFUSED in Stage C1 (pinned F0!)
        CHECK(EpiPofxHandleSetFState(&st, EPI_POFX_COMP_G0MD, 1u) == EPI_POFX_ERR_PINNED_F0);
        CHECK(st.FState[EPI_POFX_COMP_G0MD] == 0u && st.Comp0Active == 1u);
        CHECK(st.GdscCollapseCount == 0u && st.PinF0BlockedCount == 1u);
        CHECK(st.LastReason == EPI_DS_REASON_PROBE_ONLY);
    }

    // Mode 2 (Stage C2 One-Shot): persist-before-collapse, fail-closed on persist error, auto-disarms after 1 cycle
    {
        struct PersistMock
        {
            bool AllowPersist = true;
            uint32_t PersistCalls = 0;
            uint32_t SavedMode = 99u;
            uint32_t SavedInProgress = 99u;
            uint32_t SavedStrikes = 99u;
            uint32_t EnterCalls = 0;
            uint32_t ExitCalls = 0;
        };
        PersistMock pm;
        EPI_POFX_OPS ops = {};
        ops.Ctx = &pm;
        ops.OnPersist = [](void* c, const EPI_POFX_STATE* s) -> bool {
            PersistMock* p = static_cast<PersistMock*>(c);
            ++p->PersistCalls;
            if (!p->AllowPersist) { return false; }
            p->SavedMode = s->Mode;
            p->SavedInProgress = s->InProgress;
            p->SavedStrikes = s->Strikes;
            return true;
        };
        ops.OnEnterF1 = [](void* c, EPI_POFX_STATE* s) -> unsigned int {
            PersistMock* p = static_cast<PersistMock*>(c);
            ++p->EnterCalls;
            // Verify boot-strike marker & Mode->0 were ALREADY persisted on disk before HW touch!
            CHECK(p->SavedMode == EPI_DEEP_STANDBY_OFF);
            CHECK(p->SavedInProgress == 1u);
            CHECK(s->OneShotConsumed == 1u);
            return EPI_POFX_OK;
        };
        ops.OnExitF1 = [](void* c, EPI_POFX_STATE*) -> unsigned int {
            ++static_cast<PersistMock*>(c)->ExitCalls;
            return EPI_DS_REASON_OK;
        };

        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_ONESHOT, 0u, 0u);
        CHECK(EpiPofxGetNumComponents(&st) == 6u);
        CHECK(EpiPofxShouldCollapseOnStandby(&st));
        EPI_POFX_COMPONENT_DESC d = {};
        CHECK(EpiPofxGetComponentDesc(&st, EPI_POFX_COMP_G0MD, &d) && d.PinF0InD3 == 0u);

        // Fail-closed if registry flush fails -> ZERO HW touch, Mode stays 2!
        pm.AllowPersist = false;
        CHECK(EpiPofxHandleSetFState(&st, EPI_POFX_COMP_G0MD, 1u, &ops) == EPI_POFX_ERR_PERSIST_FAIL);
        CHECK(pm.EnterCalls == 0u && st.Mode == EPI_DEEP_STANDBY_ONESHOT && st.OneShotConsumed == 0u);
        CHECK(st.InProgress == 0u && st.FState[0] == 0u);

        // Now allow persist -> executes exactly ONE collapse + wake cycle
        pm.AllowPersist = true;
        CHECK(EpiPofxHandleSetFState(&st, EPI_POFX_COMP_G0MD, 1u, &ops) == EPI_POFX_OK);
        CHECK(pm.EnterCalls == 1u && st.FState[0] == 1u && st.Comp0Active == 0u && st.GdscCollapseCount == 1u);
        CHECK(st.Mode == EPI_DEEP_STANDBY_OFF && st.OneShotConsumed == 1u);
        CHECK(EpiPofxGetNumComponents(&st) == 6u); // stays latched for this boot!

        CHECK(EpiPofxHandleSetFState(&st, EPI_POFX_COMP_G0MD, 0u, &ops) == EPI_POFX_OK);
        CHECK(pm.ExitCalls == 1u && st.FState[0] == 0u && st.Comp0Active == 1u && st.ColdWakeCount == 1u);
        CHECK(pm.SavedInProgress == 0u && pm.SavedMode == EPI_DEEP_STANDBY_OFF);
        CHECK(!EpiPofxShouldCollapseOnStandby(&st));

        // 2nd sleep attempt MUST be blocked (one-shot exhausted!)
        CHECK(EpiPofxHandleSetFState(&st, EPI_POFX_COMP_G0MD, 1u, &ops) == EPI_POFX_ERR_ONESHOT_DONE);
        CHECK(pm.EnterCalls == 1u && st.FState[0] == 0u && st.GdscCollapseCount == 1u);

        // Boot strike on Mode 2 resets NumComponents -> 0 before dxgkrnl queries it!
        EPI_POFX_STATE crashed;
        EpiPofxInit(&crashed, EPI_DEEP_STANDBY_ONESHOT, 0u, 1u);
        CHECK(EpiPofxCheckBootStrike(&crashed));
        CHECK(crashed.Mode == EPI_DEEP_STANDBY_OFF && EpiPofxGetNumComponents(&crashed) == 0u);
        CHECK(crashed.AutoDisabled == 1u && crashed.LastReason == EPI_DS_REASON_BOOT_STRIKE);
    }

    // Mode 3 (Stage C3 Persistent): multi-cycle + 2-strike auto-rollback + boot-strike rollback
    {
        struct WakeCtrl { unsigned int NextWakeRc = EPI_DS_REASON_OK; uint32_t Persists = 0; };
        WakeCtrl wc;
        EPI_POFX_OPS ops = {};
        ops.Ctx = &wc;
        ops.OnPersist = [](void* c, const EPI_POFX_STATE*) -> bool {
            ++static_cast<WakeCtrl*>(c)->Persists;
            return true;
        };
        ops.OnEnterF1 = [](void*, EPI_POFX_STATE*) -> unsigned int { return EPI_POFX_OK; };
        ops.OnExitF1 = [](void* c, EPI_POFX_STATE*) -> unsigned int {
            return static_cast<WakeCtrl*>(c)->NextWakeRc;
        };

        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);
        CHECK(EpiPofxGetNumComponents(&st) == 6u && EpiPofxShouldCollapseOnStandby(&st));

        // Cycle 1: success
        CHECK(EpiPofxHandleSetFState(&st, 0u, 1u, &ops) == EPI_POFX_OK);
        CHECK(EpiPofxHandleSetFState(&st, 0u, 0u, &ops) == EPI_POFX_OK);
        CHECK(st.ColdWakeCount == 1u && st.Strikes == 0u && st.Mode == EPI_DEEP_STANDBY_PERSISTENT);

        // Cycle 2: strike 1 (stays Mode 3)
        wc.NextWakeRc = EPI_DS_REASON_PLL_FAIL;
        CHECK(EpiPofxHandleSetFState(&st, 0u, 1u, &ops) == EPI_POFX_OK);
        CHECK(EpiPofxHandleSetFState(&st, 0u, 0u, &ops) == EPI_POFX_ERR_COLD_WAKE_FAIL);
        CHECK(st.Strikes == 1u && st.ColdWakeFailCount == 1u && st.Mode == EPI_DEEP_STANDBY_PERSISTENT);

        // Cycle 3: healthy wake resets Strikes -> 0!
        wc.NextWakeRc = EPI_DS_REASON_OK;
        CHECK(EpiPofxHandleSetFState(&st, 0u, 1u, &ops) == EPI_POFX_OK);
        CHECK(EpiPofxHandleSetFState(&st, 0u, 0u, &ops) == EPI_POFX_OK);
        CHECK(st.Strikes == 0u && st.ColdWakeCount == 2u);

        // Cycles 4 & 5: 2 consecutive wake failures -> automatic rollback to Mode 0!
        wc.NextWakeRc = EPI_DS_REASON_GDSC_FAIL;
        CHECK(EpiPofxHandleSetFState(&st, 0u, 1u, &ops) == EPI_POFX_OK);
        CHECK(EpiPofxHandleSetFState(&st, 0u, 0u, &ops) == EPI_POFX_ERR_COLD_WAKE_FAIL);
        CHECK(st.Strikes == 1u && st.Mode == EPI_DEEP_STANDBY_PERSISTENT);

        wc.NextWakeRc = EPI_DS_REASON_NO_FRAMES;
        CHECK(EpiPofxHandleSetFState(&st, 0u, 1u, &ops) == EPI_POFX_OK);
        CHECK(EpiPofxHandleSetFState(&st, 0u, 0u, &ops) == EPI_POFX_ERR_COLD_WAKE_FAIL);
        CHECK(st.Strikes == 2u && st.Mode == EPI_DEEP_STANDBY_OFF && st.AutoDisabled == 1u);
        CHECK(st.LastReason == EPI_DS_REASON_STRIKE_LIMIT);
        CHECK(!EpiPofxShouldCollapseOnStandby(&st));
        CHECK(EpiPofxHandleSetFState(&st, 0u, 1u, &ops) == EPI_POFX_ERR_PINNED_F0);

        // Boot-strike rollback on 2nd unfinished boot resets NumComponents -> 0
        EPI_POFX_STATE b2;
        EpiPofxInit(&b2, EPI_DEEP_STANDBY_PERSISTENT, 1u, 1u);
        CHECK(EpiPofxCheckBootStrike(&b2));
        CHECK(b2.Mode == EPI_DEEP_STANDBY_OFF && EpiPofxGetNumComponents(&b2) == 0u && b2.Strikes == 2u);
    }
}

// ============================================================================
// Suite 7: SM7325 TLMM GPIO 44 Reset Timing Sequence (T6 & R4)
// ============================================================================

static void TestGpio44ResetTiming()
{
    g_Suite = "GPIO44_TIMING";

    // SM7325 live-proven TLMM tile PA verification (0x0F100000 + n*0x1000)
    CHECK(EpiTlmmPinPhysAddr(0u) == 0x0F100000ULL);
    CHECK(EpiTlmmPinPhysAddr(EPI_PANEL_RESET_GPIO_SPACEWAR) == 0x0F12C000ULL); // GPIO 44 (0x2C)
    CHECK(EpiTlmmPinPhysAddr(EPI_TLMM_GPIO_MAX) == 0ULL);
    CHECK(EpiTlmmPinPhysAddr(0xFFFFFFFFu) == 0ULL);

    struct GpioEvent { bool IsDelay; uint32_t Gpio; uint32_t ValueOrMs; };
    struct GpioLog { std::vector<GpioEvent> Events; uint32_t TotalMs = 0; };

    auto setFn = [](void* c, unsigned int gpio, unsigned int high) {
        static_cast<GpioLog*>(c)->Events.push_back({ false, gpio, high });
    };
    auto delayFn = [](void* c, unsigned int ms) {
        GpioLog* l = static_cast<GpioLog*>(c);
        l->Events.push_back({ true, 0u, ms });
        l->TotalMs += ms;
    };

    // Invalid GPIO or null callback fails closed
    GpioLog badLog;
    CHECK(!EpiPanelAssertResetLow(EPI_TLMM_GPIO_MAX, setFn, delayFn, &badLog));
    CHECK(!EpiPanelAssertResetLow(44u, nullptr, delayFn, &badLog));
    CHECK(!EpiPanelRunResetSequence(0xFFFFFFFFu, setFn, delayFn, &badLog));
    CHECK(badLog.Events.empty());

    // Step T6: GPIO 44 LOW -> wait 2 ms
    GpioLog t6Log;
    CHECK(EpiPanelAssertResetLow(EPI_PANEL_RESET_GPIO_SPACEWAR, setFn, delayFn, &t6Log));
    CHECK(t6Log.Events.size() == 2u);
    CHECK(!t6Log.Events[0].IsDelay && t6Log.Events[0].Gpio == 44u && t6Log.Events[0].ValueOrMs == 0u);
    CHECK(t6Log.Events[1].IsDelay && t6Log.Events[1].ValueOrMs == 2u);
    CHECK(t6Log.TotalMs == 2u);

    // Step R4: GPIO 44 HIGH (10 ms) -> LOW (2 ms) -> HIGH (32 ms) = 44 ms total
    GpioLog r4Log;
    CHECK(EpiPanelRunResetSequence(EPI_PANEL_RESET_GPIO_SPACEWAR, setFn, delayFn, &r4Log));
    CHECK(r4Log.Events.size() == 6u);
    CHECK(!r4Log.Events[0].IsDelay && r4Log.Events[0].Gpio == 44u && r4Log.Events[0].ValueOrMs == 1u);
    CHECK(r4Log.Events[1].IsDelay && r4Log.Events[1].ValueOrMs == 10u);
    CHECK(!r4Log.Events[2].IsDelay && r4Log.Events[2].Gpio == 44u && r4Log.Events[2].ValueOrMs == 0u);
    CHECK(r4Log.Events[3].IsDelay && r4Log.Events[3].ValueOrMs == 2u);
    CHECK(!r4Log.Events[4].IsDelay && r4Log.Events[4].Gpio == 44u && r4Log.Events[4].ValueOrMs == 1u);
    CHECK(r4Log.Events[5].IsDelay && r4Log.Events[5].ValueOrMs == 32u);
    CHECK(r4Log.TotalMs == 44u);
}

// ============================================================================
// Suite 8: End-to-End T3-T7 Teardown -> GDSC Wipe -> R1-R7 Cold Re-Init Cycle
// ============================================================================

static void TestFullDeepStandbyCycle()
{
    g_Suite = "FULL_T1_R7";

    struct FullSim
    {
        MockMdssHw                 Hw;
        EPI_MDSS_SNAPSHOT          Snap = {};
        EPI_MDSS_POWER_GUARD       Guard = {};
        EPI_POFX_STATE             Pofx = {};
        std::vector<std::string>   Trace;
        std::vector<DecodedDmaPkt> ColdPkts;
        uint8_t                    DmaBuf[EPI_DSI_DMA_MAX_BYTES] = {};
        bool                       PanelOffOk = true;
        bool                       DmaCommitOk = true;
        uint32_t                   LiveFrames = 3u;
        uint32_t                   RefreshHz = 120u;
        uint32_t                   Brightness = 0x0ABCu;
        uint32_t                   LivePrimaryPa = 0x9D200000u;

        EPI_COLD_REINIT_OPS ColdOps()
        {
            EPI_COLD_REINIT_OPS c = {};
            c.Ctx = this;
            c.Mmio = Hw.Ops();
            c.GpioSet = [](void* ctx, unsigned int gpio, unsigned int high) {
                FullSim* s = static_cast<FullSim*>(ctx);
                s->Trace.push_back(std::string("GPIO") + std::to_string(gpio) + (high ? "=HI" : "=LO"));
            };
            c.DelayMs = [](void* ctx, unsigned int ms) {
                FullSim* s = static_cast<FullSim*>(ctx);
                s->Hw.NowUs += static_cast<uint64_t>(ms) * 1000ULL;
                s->Trace.push_back(std::string("DELAY_") + std::to_string(ms) + "ms");
            };
            c.PanelOffDcs = [](void* ctx) -> unsigned int {
                FullSim* s = static_cast<FullSim*>(ctx);
                s->Trace.push_back("T3_PANEL_OFF");
                return s->PanelOffOk ? EPI_DS_REASON_OK : EPI_DS_REASON_PANEL_FAIL;
            };
            c.IsrSyncBarrier = [](void* ctx) {
                FullSim* s = static_cast<FullSim*>(ctx);
                CHECK(!s->Guard.IsPowered());
                s->Trace.push_back("ISR_SYNC");
            };
            c.CommitDmaChunk = [](void* ctx, const unsigned char* buf, unsigned int bytes) -> bool {
                FullSim* s = static_cast<FullSim*>(ctx);
                // Guard must STILL be 0 during R5 (external readers locked out until R7)!
                CHECK(!s->Guard.IsPowered());
                if (!s->DmaCommitOk) { return false; }
                s->Trace.push_back(std::string("R5_DMA_") + std::to_string(bytes) + "B");
                return DecodeDmaChunk(buf, bytes, s->ColdPkts);
            };
            c.VerifyLiveFrames = [](void* ctx, unsigned int minFrames, unsigned int) -> unsigned int {
                FullSim* s = static_cast<FullSim*>(ctx);
                CHECK(minFrames == 2u);
                CHECK(!s->Guard.IsPowered()); // still 0 until frames verified!
                s->Trace.push_back("R6_FRAMES");
                return s->LiveFrames;
            };
            return c;
        }
    };

    // --- Happy Path: Full Mode 3 T3-T7 -> GDSC Collapse -> R1-R7 Wake ---
    {
        FullSim sim;
        sim.Hw.PopulateGoldenSpacewar();
        sim.Guard.Init(true);
        EpiPofxInit(&sim.Pofx, EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);

        // Capture golden snapshot at StartDevice (687 Mbps boosted state)
        EPI_MDSS_MMIO_OPS mops = sim.Hw.Ops();
        CHECK(EpiMdssSnapshotCapture(&mops, &sim.Snap) == EPI_MDSS_OK);
        CHECK(sim.Snap.Valid == 1u && sim.Snap.Lines == 2400u);

        EPI_POFX_OPS pops = {};
        pops.Ctx = &sim;
        pops.OnPersist = [](void*, const EPI_POFX_STATE*) -> bool { return true; };
        pops.OnEnterF1 = [](void* c, EPI_POFX_STATE* st) -> unsigned int {
            FullSim* s = static_cast<FullSim*>(c);
            EPI_COLD_REINIT_OPS cops = s->ColdOps();
            return EpiPofxRunTeardown(st, &s->Guard, &cops, s->Snap.Lines, EPI_PANEL_RESET_GPIO_SPACEWAR);
        };
        pops.OnExitF1 = [](void* c, EPI_POFX_STATE* st) -> unsigned int {
            FullSim* s = static_cast<FullSim*>(c);
            EPI_COLD_REINIT_OPS cops = s->ColdOps();
            return EpiPofxRunColdReinit(st, &s->Snap, &s->Guard, &cops, s->DmaBuf, sizeof(s->DmaBuf),
                                        EPI_PANEL_RESET_GPIO_SPACEWAR, s->RefreshHz, s->Brightness, s->LivePrimaryPa);
        };

        // Enter F1 (T3..T7)
        sim.Hw.Reg(EPI_MDSS_BLK_INTF1, INTF_WR_LINE) = 0u;
        sim.Hw.Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_STATUS0) = 0u;
        sim.Hw.Reg(EPI_MDSS_BLK_DSI0_CTRL, DSI_LANE_STATUS) = DSI_LANES_STOPPED;
        CHECK(EpiPofxHandleSetFState(&sim.Pofx, EPI_POFX_COMP_G0MD, 1u, &pops) == EPI_POFX_OK);
        CHECK(sim.Pofx.FState[0] == 1u && sim.Pofx.Comp0Active == 0u && sim.Pofx.GdscCollapseCount == 1u);
        CHECK(!sim.Guard.IsPowered());

        // Simulate PEP0 G0MD F1 ENTER: GDSC OFF + complete loss of all MDSS registers + reset DISP_CC RCGs!
        sim.Hw.WipeMdssBlocks();
        sim.Hw.GdscPowered = false;
        sim.Hw.Reg(EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_BYTE0_CFG) = 0u;
        sim.Hw.Reg(EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_PCLK0_CFG) = 0u;
        CHECK(sim.Hw.IllegalMdssAccesses == 0u);

        // Simulate PEP0 G0MD F0 EXIT: GDSC powers on after 200 us, then PoFx invokes FState(0, 0) -> R1..R7!
        sim.Hw.NowUs = 0;
        sim.Hw.GdscReadyAtUs = 200;
        sim.Hw.EnforcePhyClockOrder = true;
        CHECK(EpiPofxHandleSetFState(&sim.Pofx, EPI_POFX_COMP_G0MD, 0u, &pops) == EPI_POFX_OK);

        CHECK(sim.Pofx.FState[0] == 0u && sim.Pofx.Comp0Active == 1u);
        CHECK(sim.Pofx.ColdWakeCount == 1u && sim.Pofx.ColdWakeFailCount == 0u);
        CHECK(sim.Pofx.LastColdWakeStep == EPI_COLD_STEP_R7_DONE);
        CHECK((sim.Pofx.LastGdscReg & EPI_DISPCC_GDSCR_PWR_ON) != 0u);
        CHECK((sim.Pofx.LastPllStatus & DSI_PLL_LOCKED) != 0u);
        CHECK(sim.Pofx.LastDsiCtrlOnWake == 0x000001F5u);
        CHECK(sim.Guard.IsPowered());
        CHECK(sim.Hw.IllegalMdssAccesses == 0u);
        CHECK(sim.Hw.OrderViolations == 0u);

        // Verify all 106 RM692E5 DCS commands sent with 120 Hz (BD 07) & Brightness 0x0ABC!
        CHECK(sim.ColdPkts.size() == EPI_RM692E5_INIT_CMD_COUNT);
        CHECK(sim.ColdPkts[EPI_RM692E5_IDX_REFRESH].Data[1] == 0x07u);
        CHECK(sim.ColdPkts[EPI_RM692E5_IDX_BRIGHTNESS].Data[1] == 0x0Au);
        CHECK(sim.ColdPkts[EPI_RM692E5_IDX_BRIGHTNESS].Data[2] == 0xBCu);

        // Verify MDP VIG0 primary PA & 120 Hz TE_CONFIG & CTL0_FLUSH restored!
        CHECK(sim.Hw.Reg(EPI_MDSS_BLK_VIG0, EPI_VIG0_SRC0_ADDR) == sim.LivePrimaryPa);
        CHECK(sim.Hw.Reg(EPI_MDSS_BLK_INTF1, INTF_TE_CONFIG) == 0x00180042u);
        CHECK(sim.Hw.Reg(EPI_MDSS_BLK_CTL0, EPI_CTL0_FLUSH) == EPI_CTL0_FLUSH_PIPELINE);

        // Verify exact chronological T3 -> T6 -> ISR_SYNC -> R4 (HI/10/LO/2/HI/32) -> R5 (424B/60ms/4B/20ms) -> R6
        const std::vector<std::string> wantTrace = {
            "T3_PANEL_OFF",
            "GPIO44=LO", "DELAY_2ms",
            "ISR_SYNC",
            "GPIO44=HI", "DELAY_10ms", "GPIO44=LO", "DELAY_2ms", "GPIO44=HI", "DELAY_32ms",
            "R5_DMA_424B", "DELAY_60ms", "R5_DMA_4B", "DELAY_20ms",
            "R6_FRAMES"
        };
        CHECK(sim.Trace == wantTrace);
    }

    // --- Fail-Closed Tests at Every Cold-Wake Stage (MdssPowered MUST stay 0 on failure!) ---
    struct FailCase { const char* Name; int FaultKind; uint32_t WantReason; uint32_t WantStep; };
    const FailCase failCases[] = {
        { "R1_GDSC_OFF",  1, EPI_DS_REASON_GDSC_FAIL,  EPI_COLD_STEP_R1_GDSC },
        { "R2_PLL_FAIL",  2, EPI_DS_REASON_PLL_FAIL,   EPI_COLD_STEP_R2_PHY_PLL },
        { "R3_LP11_FAIL", 3, EPI_DS_REASON_DSI_FAIL,   EPI_COLD_STEP_R3_DSI_LP11 },
        { "R5_DMA_FAIL",  4, EPI_DS_REASON_PANEL_FAIL, EPI_COLD_STEP_R5_PANEL_INIT },
        { "R6_NO_FRAMES", 5, EPI_DS_REASON_NO_FRAMES,  EPI_COLD_STEP_R6_FRAME_VERIFY },
    };

    for (const auto& fc : failCases)
    {
        FullSim sim;
        sim.Hw.PopulateGoldenSpacewar();
        sim.Guard.Init(false); // MDSS collapsed
        EpiPofxInit(&sim.Pofx, EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);
        EPI_MDSS_MMIO_OPS mops = sim.Hw.Ops();
        CHECK(EpiMdssSnapshotCapture(&mops, &sim.Snap) == EPI_MDSS_OK);

        sim.Hw.WipeMdssBlocks();
        if (fc.FaultKind == 1) { sim.Hw.GdscPowered = false; sim.Hw.FailGdsc = true; }
        if (fc.FaultKind == 2) { sim.Hw.FailPllLock = true; }
        if (fc.FaultKind == 3) { sim.Hw.FailLp11 = true; }
        if (fc.FaultKind == 4) { sim.DmaCommitOk = false; }
        if (fc.FaultKind == 5) { sim.LiveFrames = 1u; } // < 2 frames required!

        EPI_COLD_REINIT_OPS cops = sim.ColdOps();
        const unsigned int rc = EpiPofxRunColdReinit(&sim.Pofx, &sim.Snap, &sim.Guard, &cops,
                                                     sim.DmaBuf, sizeof(sim.DmaBuf),
                                                     EPI_PANEL_RESET_GPIO_SPACEWAR, 60u, 2048u, 0u);
        CHECK(rc == fc.WantReason);
        CHECK(sim.Pofx.LastColdWakeStep == fc.WantStep);
        CHECK(!sim.Guard.IsPowered());        // NEVER re-enables MMIO on failed cold wake!
        CHECK(sim.Hw.IllegalMdssAccesses == 0u); // R1 GDSC OFF never touched 0x0AE*!
    }
}

static void TestDelayedDeepStandby()
{
    g_Suite = "DelayedDeepStandby";

    // Clamp range 0..3600
    CHECK(EpiPofxClampDelaySec(0u) == 0u);
    CHECK(EpiPofxClampDelaySec(30u) == 30u);
    CHECK(EpiPofxClampDelaySec(3600u) == 3600u);
    CHECK(EpiPofxClampDelaySec(3601u) == 3600u);
    CHECK(EpiPofxClampDelaySec(0xFFFFFFFFu) == 3600u);

    // DelaySec == 0 -> immediate collapse (never arms delay)
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);
        EpiPofxSetDelaySec(&st, 0u);
        CHECK(st.DelaySec == 0u);
        CHECK(!EpiPofxShouldDelayOnStandby(&st));
        unsigned int gen = 99u;
        CHECK(!EpiPofxDelayArm(&st, &gen));
        CHECK(st.DelayArmed == 0u && st.DelayPending == 0u && gen == 99u);
    }

    // Mode 0 / Mode 1 -> never arms delay even when DelaySec > 0
    for (unsigned int mode : { EPI_DEEP_STANDBY_OFF, EPI_DEEP_STANDBY_POFX_PROBE })
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, mode, 0u, 0u);
        EpiPofxSetDelaySec(&st, 60u);
        CHECK(st.DelaySec == 60u);
        CHECK(!EpiPofxShouldDelayOnStandby(&st));
        unsigned int gen = 0u;
        CHECK(!EpiPofxDelayArm(&st, &gen));
        CHECK(st.DelayArmed == 0u && st.DelayPending == 0u);
    }

    // Mode 3 + DelaySec > 0: wake before expiry cancels (Cancelled++), no collapse
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);
        EpiPofxSetDelaySec(&st, 9999u);
        CHECK(st.DelaySec == EPI_DEEP_STANDBY_DELAY_MAX_SEC);
        CHECK(EpiPofxShouldDelayOnStandby(&st));
        unsigned int gen = 0u;
        CHECK(EpiPofxDelayArm(&st, &gen));
        CHECK(gen != 0u && st.DelayPending == 1u && st.DelayArmed == 1u);
        CHECK(EpiPofxDelayCanFire(&st, gen, true));
        CHECK(!EpiPofxDelayCanFire(&st, gen, false));
        // Monitor D0 cancels before expiry
        CHECK(EpiPofxDelayCancel(&st, true));
        CHECK(st.DelayPending == 0u && st.DelayCancelled == 1u && st.DelayFired == 0u);
        // Second cancel is a no-op for Cancelled counter
        CHECK(!EpiPofxDelayCancel(&st, true));
        CHECK(st.DelayCancelled == 1u);
        // Stale DPC/workitem carrying cancelled token is rejected
        CHECK(!EpiPofxDelayCanFire(&st, gen, true));
        CHECK(!EpiPofxDelayTryBeginFire(&st, gen, true));
        CHECK(st.DelayFired == 0u);
    }

    // Mode 3 + DelaySec > 0: cancel + re-arm ignores stale token, fires only on new token
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);
        EpiPofxSetDelaySec(&st, 15u);
        unsigned int gen1 = 0u, gen2 = 0u;
        CHECK(EpiPofxDelayArm(&st, &gen1));
        CHECK(EpiPofxDelayCancel(&st, true));
        CHECK(EpiPofxDelayArm(&st, &gen2));
        CHECK(gen2 != gen1 && st.DelayArmed == 2u && st.DelayCancelled == 1u);
        CHECK(!EpiPofxDelayCanFire(&st, gen1, true));
        CHECK(!EpiPofxDelayTryBeginFire(&st, gen1, true));
        CHECK(st.DelayPending == 1u && st.DelayFired == 0u);
        CHECK(EpiPofxDelayTryBeginFire(&st, gen2, true));
        CHECK(st.DelayPending == 0u && st.DelayFired == 1u);
        // Double fire with same token is blocked
        CHECK(!EpiPofxDelayTryBeginFire(&st, gen2, true));
        CHECK(st.DelayFired == 1u);
    }

    // Stop / rundown blocks firing & future arming without counting as wake-cancel
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);
        EpiPofxSetDelaySec(&st, 10u);
        unsigned int gen = 0u;
        CHECK(EpiPofxDelayArm(&st, &gen));
        CHECK(EpiPofxDelaySetStopping(&st));
        CHECK(st.DelayStopping == 1u && st.DelayPending == 0u);
        CHECK(st.DelayArmed == 1u && st.DelayFired == 0u && st.DelayCancelled == 0u);
        CHECK(!EpiPofxDelayCanFire(&st, gen, true));
        CHECK(!EpiPofxDelayTryBeginFire(&st, gen, true));
        CHECK(!EpiPofxShouldDelayOnStandby(&st));
        CHECK(!EpiPofxDelayArm(&st, &gen));
    }

    // Mode 2 one-shot + DelaySec > 0:
    //   - Cancel before expiry does NOT consume OneShot, so next D3 can re-arm.
    //   - Expiry collapses and consumes OneShot, so subsequent D3 will NOT re-arm.
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_ONESHOT, 0u, 0u);
        EpiPofxSetDelaySec(&st, 30u);
        unsigned int gen = 0u;
        CHECK(EpiPofxDelayArm(&st, &gen));
        CHECK(EpiPofxDelayCancel(&st, true));
        CHECK(st.OneShotConsumed == 0u && st.Mode == EPI_DEEP_STANDBY_ONESHOT);
        // Re-arm and expire
        CHECK(EpiPofxDelayArm(&st, &gen));
        CHECK(EpiPofxDelayTryBeginFire(&st, gen, true));
        CHECK(EpiPofxArmCollapse(&st) == EPI_POFX_OK);
        CHECK(st.OneShotConsumed == 1u && st.Mode == EPI_DEEP_STANDBY_OFF);
        CHECK(st.DelayArmed == 2u && st.DelayCancelled == 1u && st.DelayFired == 1u);
        // Subsequent D3 must NOT re-arm
        CHECK(!EpiPofxShouldDelayOnStandby(&st));
        CHECK(!EpiPofxDelayArm(&st, &gen));
        CHECK(st.DelayArmed == 2u);
    }

    // Strike limit prevents arming delayed collapse
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_PERSISTENT, EPI_DEEP_STANDBY_STRIKE_LIMIT, 0u);
        EpiPofxSetDelaySec(&st, 30u);
        unsigned int gen = 0u;
        CHECK(!EpiPofxShouldDelayOnStandby(&st));
        CHECK(!EpiPofxDelayArm(&st, &gen));
    }

    // Mode 3 + DelaySec > 0 full teardown/cold-wake integration with already-off panel (PanelOff == TRUE semantics)
    {
        EPI_POFX_STATE st;
        EpiPofxInit(&st, EPI_DEEP_STANDBY_PERSISTENT, 0u, 0u);
        EpiPofxSetDelaySec(&st, 45u);
        unsigned int gen = 0u;
        CHECK(EpiPofxDelayArm(&st, &gen));
        CHECK(EpiPofxDelayTryBeginFire(&st, gen, true));
        // If D0 arrived while collapse workitem was executing, wake cancel does NOT bump DelayCancelled.
        CHECK(!EpiPofxDelayCancel(&st, true));
        CHECK(st.DelayArmed == 1u && st.DelayFired == 1u && st.DelayCancelled == 0u);
    }
}

int main(int argc, char** argv)
{
    const char* xmlPath = (argc >= 2) ? argv[1] : nullptr;

    TestMdssSnapshot();
    TestPowerGuard();
    TestRm692e5ColdInit(xmlPath);
    TestDeepStandbyStateMachine();
    TestFodHbmStateMachine();
    TestPofxComponentTableAndModes();
    TestGpio44ResetTiming();
    TestFullDeepStandbyCycle();
    TestDelayedDeepStandby();

    std::printf("mdss_cold_test: %d passed, %d failed\n", g_Pass, g_Fail);
    return (g_Fail == 0) ? 0 : 1;
}
