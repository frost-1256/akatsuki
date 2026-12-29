// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Exhaustive Host Unit Test Suite for Milestone C:
//   - epi_mdss_snap.hxx: Golden MDSS/DPU 7.2/DSC 1.2/DSI0 PHY+PLL Snapshot & Atomic Power Guard
//   - epi_dsi_cold.hxx:  RM692E5 <DSIInitSequence> LP DMA Chunker, EpiDeepStandby Strike Machine, C0 FOD HBM Watchdog
//
// Zero-FP kernel headers verified on x64 host with MSVC /W4 /WX and clang-cl.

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
    bool EnforceNoMdssWhenGdscOff = true;
    bool EnforcePhyClockOrder = false;
    uint32_t IllegalMdssAccesses = 0;
    uint32_t OrderViolations = 0;
    uint32_t SoftResetPulses = 0;
    uint32_t RbufPulses = 0;
    uint32_t LastRbuf = 0;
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
// Suite 4: EPI_DEEP_STANDBY_STATE Mode 0/1/2 & 2-Strike Rollback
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

    // Mode 1 (OneShot): clears Mode->0 BEFORE hardware teardown, succeeds once, then stays off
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

    // Mode 1 (OneShot) boot strike (machine crashed while InProgress==1)
    {
        EPI_DEEP_STANDBY_STATE s;
        s.Init(EPI_DEEP_STANDBY_ONESHOT, 0u, 1u);
        CHECK(s.CheckBootStrike());
        CHECK(s.Mode == EPI_DEEP_STANDBY_OFF);
        CHECK(s.InProgress == 0u && s.AutoDisabled == 1u && s.LastReason == EPI_DS_REASON_BOOT_STRIKE);
        CHECK(!s.BeginAttempt());
    }

    // Mode 2 (Persistent): successes reset strikes; 1 failure retries; 2 consecutive failures auto-disable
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

    // Mode 2 (Persistent): 2 consecutive unfinished boot strikes -> automatic rollback to Mode 0!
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

int main(int argc, char** argv)
{
    const char* xmlPath = (argc >= 2) ? argv[1] : nullptr;

    TestMdssSnapshot();
    TestPowerGuard();
    TestRm692e5ColdInit(xmlPath);
    TestDeepStandbyStateMachine();
    TestFodHbmStateMachine();

    std::printf("mdss_cold_test: %d passed, %d failed\n", g_Pass, g_Fail);
    return (g_Fail == 0) ? 0 : 1;
}
