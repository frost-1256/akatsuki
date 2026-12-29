// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Milestone C (W-7b-2):
//   PoFx Component Registration Table (PEP0-aligned 6-component layout: 0=G0MD, 4=G4MD, 5=G5MD),
//   EpiDeepStandby 0/1/2/3 Safety State Machine, and T1-T7 / R1-R7 Deep Standby Orchestration.
//
// Kernel-safe, zero-FP, zero-CRT standalone header: compiles identically into Epinephrine.sys
// (ARM64 WDK /kernel) and host unit tests (tools/edid_test/mdss_cold_test.cxx).
//
// Hardware & ACPI/PEP0 Ground Truth (SM7325 spacewar):
//   - \_SB.PEP0 defines 3 display components for \_SB.GPU0 at sparse indices:
//       Index 0 = G0MD (Primary DSI0/MDP display + disp_cc_mdss_core_gdsc + LDO6_B/10_C/8_C/12_C)
//       Index 4 = G4MD (eDP clocks - unused on spacewar, stays idle in F1)
//       Index 5 = G5MD (DP clocks + USB-C DP LDOs - unused on spacewar, stays idle in F1)
//   - Indices 1, 2, 3 are dummy 1-F-state (F0-only) GPU/Engine/Memory alignment slots matching qcdxkm7325.
//   - Default EpiDeepStandby = 0 (OFF): NUMPOWERCOMPONENTS = 0 -> 100% identical to proven W-7b-1!
#pragma once

#include "epi_mdss_snap.hxx"
#include "epi_dsi_cold.hxx"

// ============================================================================
// 1. PoFx Component Index & Constants (PEP0 \_SB.GPU0 Alignment)
// ============================================================================

#define EPI_POFX_COMP_G0MD              0u  // Primary DSI0/MDP display (2 F-states: F0 active, F1 GDSC collapsed)
#define EPI_POFX_COMP_GPU0              1u  // Dummy GPU 3D node alignment slot (1 F-state: F0 only)
#define EPI_POFX_COMP_GPU1              2u  // Dummy GPU Copy node alignment slot (1 F-state: F0 only)
#define EPI_POFX_COMP_GPUMEM            3u  // Dummy GPU Memory alignment slot (1 F-state: F0 only)
#define EPI_POFX_COMP_G4MD              4u  // eDP display block (2 F-states: unused on spacewar, always idle F1)
#define EPI_POFX_COMP_G5MD              5u  // DP display block (2 F-states: unused on spacewar, always idle F1)
#define EPI_POFX_COMP_COUNT             6u

#define EPI_POFX_MAX_F_STATES           2u
#define EPI_POFX_NAME_SIZE              40u // matches DXGK_POWER_COMPONENT_NAME_SIZE

// Matches DXGK_POWER_COMPONENT_TYPE::DXGK_POWER_COMPONENT_OTHER (5) so KMD owns G0MD active/idle
// refcounts explicitly and dxgkrnl never unexpectedly idles MDSS during VSync or static frames.
#define EPI_POFX_COMP_TYPE_OTHER        5u

// Maximum configurable delayed deep-standby timeout (seconds); 0 = immediate collapse.
#define EPI_DEEP_STANDBY_DELAY_MAX_SEC  3600u

// F-state latencies & residencies in 100 ns units (WDK DXGK_POWER_RUNTIME_STATE units)
#define EPI_POFX_G0MD_F0_POWER_UW       500000u       // 500 mW nominal active display
#define EPI_POFX_G0MD_F1_LATENCY_100NS  1500000ULL    // 150 ms cold re-init (R1..R6)
#define EPI_POFX_G0MD_F1_RESID_100NS    5000000ULL    // 500 ms min residency
#define EPI_POFX_DUMMY_F0_POWER_UW      100000u       // 100 mW nominal
#define EPI_POFX_UNUSED_F1_LAT_100NS    10000ULL      // 1 ms (unused eDP/DP)
#define EPI_POFX_UNUSED_F1_RES_100NS    100000ULL     // 10 ms (unused eDP/DP)

// HandleSetFState return codes (zero WDK dependency)
#define EPI_POFX_OK                     0u
#define EPI_POFX_ERR_INVALID_ARG        1u
#define EPI_POFX_ERR_DISABLED           2u
#define EPI_POFX_ERR_INVALID_COMP       3u
#define EPI_POFX_ERR_INVALID_FSTATE     4u
#define EPI_POFX_ERR_PINNED_F0          5u  // Blocked by Mode 1 (Stage C1 probe) or Mode 0
#define EPI_POFX_ERR_ONESHOT_DONE       6u  // Blocked after Stage C2 one-shot cycle consumed
#define EPI_POFX_ERR_STRIKE_LIMIT       7u  // Blocked after 2 consecutive strikes
#define EPI_POFX_ERR_PERSIST_FAIL       8u  // Failed to flush boot-strike marker to registry
#define EPI_POFX_ERR_TEARDOWN_FAIL      9u  // T1..T6 teardown failed
#define EPI_POFX_ERR_COLD_WAKE_FAIL     10u // R1..R7 cold re-init failed

// Telemetry step codes for EPI_POFX_STATE::LastColdWakeStep
#define EPI_COLD_STEP_NONE              0x00u
#define EPI_COLD_STEP_T3_PANEL_OFF      0x13u
#define EPI_COLD_STEP_T4_QUIESCE        0x14u
#define EPI_COLD_STEP_T5_DSI_PHY_OFF    0x15u
#define EPI_COLD_STEP_T6_GPIO_LOW       0x16u
#define EPI_COLD_STEP_T7_POFX_F1        0x17u
#define EPI_COLD_STEP_R1_GDSC           0x01u
#define EPI_COLD_STEP_R2_PHY_PLL        0x02u
#define EPI_COLD_STEP_R2_DISPCC_RCG     0x22u
#define EPI_COLD_STEP_R3_DSI_LP11       0x03u
#define EPI_COLD_STEP_R4_GPIO_RESET     0x04u
#define EPI_COLD_STEP_R5_PANEL_INIT     0x05u
#define EPI_COLD_STEP_R6_MDP_REPLAY     0x06u
#define EPI_COLD_STEP_R6_FRAME_VERIFY   0x26u
#define EPI_COLD_STEP_R7_DONE           0x07u

// ============================================================================
// 2. EPI_POFX_STATE & Pure Host-Testable Component Descriptors
// ============================================================================

struct EPI_POFX_STATE
{
    unsigned int Mode;                                // 0=Off, 1=C1 Probe, 2=C2 OneShot, 3=C3 Persistent
    unsigned int NumComponents;                       // 0 when Mode==0 at boot, 6 when Mode>=1
    unsigned int FState[EPI_POFX_COMP_COUNT];         // Current F-state per component (0=F0, 1=F1)
    unsigned int Comp0Active;                         // 1 = Component 0 (G0MD) active in F0, 0 = idle/F1
    unsigned int GdscCollapseCount;                   // Completed G0MD F0->F1 transitions
    unsigned int ColdWakeCount;                       // Completed G0MD F1->F0 cold re-init wakes
    unsigned int ColdWakeFailCount;                   // Failed G0MD F1->F0 cold re-init wakes
    unsigned int LastColdWakeStep;                    // EPI_COLD_STEP_* breadcrumb
    unsigned int LastGdscReg;                         // Last DISPCC_MDSS_CORE_GDSCR readback (0x0AF01004)
    unsigned int LastPllStatus;                       // Last DSI_PLL_STATUS readback (0x0AE94AB0)
    unsigned int LastDsiCtrlOnWake;                   // Last DSI_CTRL readback on wake (0x0AE94004)
    unsigned int Strikes;                             // Consecutive failed wakes / unfinished boot strikes
    unsigned int OneShotConsumed;                     // 1 after Stage C2 one-shot has fired
    unsigned int InProgress;                          // Persisted boot-strike marker: 1 during F1 collapse/wake
    unsigned int AutoDisabled;                        // 1 if boot strike or strike limit forced Mode -> 0
    unsigned int LastReason;                          // EPI_DS_REASON_*
    unsigned int PinF0BlockedCount;                   // F0->F1 requests refused by Mode<=1 or OneShotConsumed
    unsigned int TeardownPrepared;                    // 1 after T3..T6 completed and MdssPowered == 0
    unsigned int RegisteredWithDxgk;                  // 1 once dxgkrnl queried POWERCOMPONENTINFO
    volatile long Comp0ActiveRef;                    // Our single G0MD reference for this registration
    unsigned int ControlReqCount;                     // Diagnostic counter for PowerRuntimeControlRequest
    unsigned int TransitionCount[EPI_POFX_COMP_COUNT];// Total F-state transitions per component
    // Delayed Deep Standby (Device Parameters\EpiDeepStandbyDelaySec, 0 = immediate collapse)
    unsigned int DelaySec;                            // Clamped 0..3600 s
    unsigned int DelayPending;                        // 1 while delayed-collapse timer is armed
    unsigned int DelayStopping;                       // 1 during StopDevice / rundown (blocks arm & fire)
    unsigned int DelayGeneration;                     // Monotonic generation guarding stale DPC/workitem
    unsigned int DelayArmed;                          // Counter: delayed-collapse timer arms
    unsigned int DelayFired;                          // Counter: delayed-collapse timer expiries that collapsed
    unsigned int DelayCancelled;                      // Counter: armed timers cancelled before firing
};

struct EPI_POFX_FSTATE_DESC
{
    unsigned long long TransitionLatency100Ns;
    unsigned long long ResidencyRequirement100Ns;
    unsigned int       NominalPowerUw;
};

struct EPI_POFX_COMPONENT_DESC
{
    unsigned int         ComponentIndex;
    unsigned int         ComponentType;               // EPI_POFX_COMP_TYPE_OTHER (5)
    unsigned int         StateCount;                  // 1 (F0 only) or 2 (F0/F1)
    EPI_POFX_FSTATE_DESC States[EPI_POFX_MAX_F_STATES];
    unsigned int         PinF0InD3;                   // 1 -> ActiveInD3 = 1 (Stage C1 probe)
    unsigned int         DefaultIdleFState;           // 0 for G0MD/dummies, 1 for unused G4MD/G5MD
    char                 Name[EPI_POFX_NAME_SIZE];
    unsigned int         GuidData1;
    unsigned short       GuidData2;
    unsigned short       GuidData3;
    unsigned char        GuidData4[8];
};

struct EPI_POFX_OPS
{
    void*        Ctx;
    unsigned int (*OnEnterF1)(void* Ctx, EPI_POFX_STATE* State);
    unsigned int (*OnExitF1)(void* Ctx, EPI_POFX_STATE* State);
    bool         (*OnPersist)(void* Ctx, const EPI_POFX_STATE* State);
};

// ============================================================================
// 3. PoFx Initialization, Boot-Strike Check & Component Enumeration
// ============================================================================

inline void EpiPofxZeroBytes(void* Ptr, unsigned int Size)
{
    unsigned char* p = static_cast<unsigned char*>(Ptr);
    for (unsigned int i = 0u; i < Size; ++i) { p[i] = 0u; }
}

inline void EpiPofxCopyName(char* Dst, unsigned int Cap, const char* Src)
{
    unsigned int i = 0u;
    for (; i + 1u < Cap && Src[i] != '\0'; ++i) { Dst[i] = Src[i]; }
    for (; i < Cap; ++i) { Dst[i] = '\0'; }
}

// Initializes EPI_POFX_STATE from persisted registry DWORDs during StartDevice.
inline void EpiPofxInit(EPI_POFX_STATE* State, unsigned int PersistedMode,
                        unsigned int PersistedStrikes, unsigned int PersistedInProgress)
{
    if (State == nullptr) { return; }
    EpiPofxZeroBytes(State, static_cast<unsigned int>(sizeof(*State)));
    State->Mode = (PersistedMode <= EPI_DEEP_STANDBY_PERSISTENT) ? PersistedMode : EPI_DEEP_STANDBY_OFF;
    State->NumComponents = (State->Mode >= EPI_DEEP_STANDBY_POFX_PROBE) ? EPI_POFX_COMP_COUNT : 0u;
    State->Comp0Active = 1u;
    State->Strikes = PersistedStrikes;
    State->InProgress = (PersistedInProgress != 0u) ? 1u : 0u;
    State->LastReason = EPI_DS_REASON_OK;
    State->LastColdWakeStep = EPI_COLD_STEP_NONE;
}

// Must run once in StartDevice BEFORE dxgkrnl queries NUMPOWERCOMPONENTS.
// Returns true iff persisted state changed and caller MUST flush Mode/Strikes/InProgress to registry.
inline bool EpiPofxCheckBootStrike(EPI_POFX_STATE* State)
{
    if (State == nullptr) { return false; }

    if (State->InProgress == 0u)
    {
        if (State->Mode == EPI_DEEP_STANDBY_PERSISTENT && State->Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
        {
            State->Mode = EPI_DEEP_STANDBY_OFF;
            State->NumComponents = 0u;
            State->AutoDisabled = 1u;
            State->LastReason = EPI_DS_REASON_STRIKE_LIMIT;
            return true;
        }
        return false;
    }

    // Stage C1 failed before the scanout watchdog confirmed a healthy boot.
    if (State->Mode == EPI_DEEP_STANDBY_POFX_PROBE)
    {
        State->Mode = EPI_DEEP_STANDBY_OFF;
        State->NumComponents = 0u;
        State->InProgress = 0u;
        State->Strikes++;
        State->AutoDisabled = 1u;
        State->LastReason = EPI_DS_REASON_BOOT_STRIKE;
        return true;
    }

    // Machine rebooted/hung while inside a deep-standby collapse/wake cycle!
    State->InProgress = 0u;
    State->ColdWakeFailCount++;
    if (State->Mode == EPI_DEEP_STANDBY_ONESHOT)
    {
        State->Mode = EPI_DEEP_STANDBY_OFF;
        State->NumComponents = 0u;
        State->Strikes = 0u;
        State->OneShotConsumed = 1u;
        State->AutoDisabled = 1u;
        State->LastReason = EPI_DS_REASON_BOOT_STRIKE;
        return true;
    }
    if (State->Mode == EPI_DEEP_STANDBY_PERSISTENT)
    {
        State->Strikes++;
        if (State->Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
        {
            State->Mode = EPI_DEEP_STANDBY_OFF;
            State->NumComponents = 0u;
            State->AutoDisabled = 1u;
            State->LastReason = EPI_DS_REASON_STRIKE_LIMIT;
        }
        else
        {
            State->LastReason = EPI_DS_REASON_BOOT_STRIKE;
        }
        return true;
    }

    // Mode 0 (e.g. Mode 2 already cleared Mode->0 on disk before hanging in collapse/wake):
    // clear stale InProgress marker and record the boot strike.
    State->LastReason = EPI_DS_REASON_BOOT_STRIKE;
    if (State->Mode == EPI_DEEP_STANDBY_OFF)
    {
        State->NumComponents = 0u;
        State->AutoDisabled = 1u;
    }
    return true;
}

inline bool EpiPofxProbeHealthy(const EPI_POFX_STATE* State, unsigned int Seconds, bool Scanned)
{
    return State != nullptr && State->Mode == EPI_DEEP_STANDBY_POFX_PROBE &&
           State->InProgress != 0u && Seconds >= 15u && Scanned;
}

// Returns 0 when Mode == 0 at boot, 6 when Mode >= 1 (latched for the adapter start).
inline unsigned int EpiPofxGetNumComponents(const EPI_POFX_STATE* State)
{
    if (State == nullptr) { return 0u; }
    if (State->NumComponents != 0u) { return State->NumComponents; }
    return (State->Mode >= EPI_DEEP_STANDBY_POFX_PROBE) ? EPI_POFX_COMP_COUNT : 0u;
}

inline void EpiPofxMarkRegistered(EPI_POFX_STATE* State)
{
    if (State != nullptr && EpiPofxGetNumComponents(State) != 0u)
    {
        State->RegisteredWithDxgk = 1u;
    }
}

// True iff GDSC power collapse is currently armed for a screen-off / standby transition.
inline bool EpiPofxShouldCollapseOnStandby(const EPI_POFX_STATE* State)
{
    if (State == nullptr) { return false; }
    if (State->Mode == EPI_DEEP_STANDBY_ONESHOT)
    {
        return State->OneShotConsumed == 0u;
    }
    if (State->Mode == EPI_DEEP_STANDBY_PERSISTENT)
    {
        return State->Strikes < EPI_DEEP_STANDBY_STRIKE_LIMIT;
    }
    return false;
}

// Clamps EpiDeepStandbyDelaySec registry value to [0, EPI_DEEP_STANDBY_DELAY_MAX_SEC].
inline unsigned int EpiPofxClampDelaySec(unsigned int DelaySec)
{
    return (DelaySec > EPI_DEEP_STANDBY_DELAY_MAX_SEC) ? EPI_DEEP_STANDBY_DELAY_MAX_SEC : DelaySec;
}

inline void EpiPofxSetDelaySec(EPI_POFX_STATE* State, unsigned int DelaySec)
{
    if (State == nullptr) { return; }
    State->DelaySec = EpiPofxClampDelaySec(DelaySec);
}

// True iff Monitor D3 should defer GDSC collapse behind the delayed-standby timer.
inline bool EpiPofxShouldDelayOnStandby(const EPI_POFX_STATE* State)
{
    return State != nullptr &&
           State->DelaySec > 0u &&
           State->DelayStopping == 0u &&
           EpiPofxShouldCollapseOnStandby(State);
}

// Arms the delayed-collapse state machine and outputs the new generation token in *OutGen.
// Returns false when DelaySec == 0, stopping, or Mode/OneShot does not allow collapse.
inline bool EpiPofxDelayArm(EPI_POFX_STATE* State, unsigned int* OutGen)
{
    if (!EpiPofxShouldDelayOnStandby(State)) { return false; }
    State->DelayGeneration++;
    if (State->DelayGeneration == 0u) { State->DelayGeneration = 1u; }
    State->DelayPending = 1u;
    State->DelayArmed++;
    if (OutGen != nullptr) { *OutGen = State->DelayGeneration; }
    return true;
}

// True iff a DPC or workitem carrying TokenGen is still eligible to queue/execute collapse.
inline bool EpiPofxDelayCanFire(const EPI_POFX_STATE* State, unsigned int TokenGen, bool MonitorIsD3)
{
    if (State == nullptr || !MonitorIsD3) { return false; }
    return State->DelayStopping == 0u &&
           State->DelayPending != 0u &&
           TokenGen != 0u &&
           State->DelayGeneration == TokenGen &&
           EpiPofxShouldCollapseOnStandby(State);
}

// Atomically consumes an armed delayed-collapse token. Returns true iff caller must run collapse.
inline bool EpiPofxDelayTryBeginFire(EPI_POFX_STATE* State, unsigned int TokenGen, bool MonitorIsD3)
{
    if (!EpiPofxDelayCanFire(State, TokenGen, MonitorIsD3)) { return false; }
    State->DelayPending = 0u;
    State->DelayFired++;
    return true;
}

// Cancels any armed delayed-collapse timer and bumps DelayGeneration so stale DPCs/workitems are ignored.
// Increments DelayCancelled iff CountAsCancel is true and a timer was pending.
inline bool EpiPofxDelayCancel(EPI_POFX_STATE* State, bool CountAsCancel = true)
{
    if (State == nullptr) { return false; }
    const bool wasPending = (State->DelayPending != 0u);
    State->DelayPending = 0u;
    State->DelayGeneration++;
    if (State->DelayGeneration == 0u) { State->DelayGeneration = 1u; }
    if (wasPending && CountAsCancel) { State->DelayCancelled++; }
    return wasPending;
}

// Marks stopping/rundown and cancels any pending timer without counting as a wake cancel.
inline bool EpiPofxDelaySetStopping(EPI_POFX_STATE* State)
{
    if (State == nullptr) { return false; }
    State->DelayStopping = 1u;
    return EpiPofxDelayCancel(State, false);
}

// Populates pure host-testable PEP0-aligned component descriptor for ComponentIndex 0..5.
inline bool EpiPofxGetComponentDesc(const EPI_POFX_STATE* State, unsigned int ComponentIndex,
                                    EPI_POFX_COMPONENT_DESC* Out)
{
    if (State == nullptr || Out == nullptr) { return false; }
    const unsigned int numComp = EpiPofxGetNumComponents(State);
    if (numComp == 0u || ComponentIndex >= numComp || ComponentIndex >= EPI_POFX_COMP_COUNT)
    {
        return false;
    }

    EpiPofxZeroBytes(Out, static_cast<unsigned int>(sizeof(*Out)));
    Out->ComponentIndex = ComponentIndex;
    Out->ComponentType = EPI_POFX_COMP_TYPE_OTHER;

    // Deterministic unique GUID per component: {E1A7C00x-7325-4B72-A001-535041434557}
    Out->GuidData1 = 0xE1A7C000u | ComponentIndex;
    Out->GuidData2 = 0x7325u;
    Out->GuidData3 = 0x4B72u;
    Out->GuidData4[0] = 0xA0u; Out->GuidData4[1] = 0x01u;
    Out->GuidData4[2] = 0x53u; Out->GuidData4[3] = 0x50u;
    Out->GuidData4[4] = 0x41u; Out->GuidData4[5] = 0x43u;
    Out->GuidData4[6] = 0x45u; Out->GuidData4[7] = 0x57u;

    switch (ComponentIndex)
    {
    case EPI_POFX_COMP_G0MD:
        Out->StateCount = 2u;
        Out->States[0].TransitionLatency100Ns = 0ULL;
        Out->States[0].ResidencyRequirement100Ns = 0ULL;
        Out->States[0].NominalPowerUw = EPI_POFX_G0MD_F0_POWER_UW;
        Out->States[1].TransitionLatency100Ns = EPI_POFX_G0MD_F1_LATENCY_100NS;
        Out->States[1].ResidencyRequirement100Ns = EPI_POFX_G0MD_F1_RESID_100NS;
        Out->States[1].NominalPowerUw = 0u;
        // dxgkrnl.sys (DXGADAPTER::InitializePowerManagement) strictly rejects ActiveInD3 == 1 unless
        // ComponentType is MEMORY or SHARED AND States[1].TransitionLatency == 0. For DXGK_POWER_COMPONENT_OTHER,
        // dxgkrnl initializes every component ACTIVE (IsActive = TRUE), so Stage C1 (Mode == 1) keeps G0MD
        // pinned in F0 simply by never calling DxgkCbSetPowerComponentIdle(0).
        Out->PinF0InD3 = 0u;
        Out->DefaultIdleFState = 0u;
        EpiPofxCopyName(Out->Name, EPI_POFX_NAME_SIZE, "G0MD_DSI0");
        return true;

    case EPI_POFX_COMP_GPU0:
        Out->StateCount = 1u;
        Out->States[0].NominalPowerUw = EPI_POFX_DUMMY_F0_POWER_UW;
        EpiPofxCopyName(Out->Name, EPI_POFX_NAME_SIZE, "GPU_NODE0");
        return true;

    case EPI_POFX_COMP_GPU1:
        Out->StateCount = 1u;
        Out->States[0].NominalPowerUw = EPI_POFX_DUMMY_F0_POWER_UW / 2u;
        EpiPofxCopyName(Out->Name, EPI_POFX_NAME_SIZE, "GPU_NODE1");
        return true;

    case EPI_POFX_COMP_GPUMEM:
        Out->StateCount = 1u;
        Out->States[0].NominalPowerUw = EPI_POFX_DUMMY_F0_POWER_UW / 2u;
        EpiPofxCopyName(Out->Name, EPI_POFX_NAME_SIZE, "GPU_MEM");
        return true;

    case EPI_POFX_COMP_G4MD:
        Out->StateCount = 2u;
        Out->States[0].NominalPowerUw = EPI_POFX_DUMMY_F0_POWER_UW;
        Out->States[1].TransitionLatency100Ns = EPI_POFX_UNUSED_F1_LAT_100NS;
        Out->States[1].ResidencyRequirement100Ns = EPI_POFX_UNUSED_F1_RES_100NS;
        Out->States[1].NominalPowerUw = 0u;
        Out->DefaultIdleFState = 1u;
        EpiPofxCopyName(Out->Name, EPI_POFX_NAME_SIZE, "G4MD_EDP");
        return true;

    case EPI_POFX_COMP_G5MD:
        Out->StateCount = 2u;
        Out->States[0].NominalPowerUw = EPI_POFX_DUMMY_F0_POWER_UW;
        Out->States[1].TransitionLatency100Ns = EPI_POFX_UNUSED_F1_LAT_100NS;
        Out->States[1].ResidencyRequirement100Ns = EPI_POFX_UNUSED_F1_RES_100NS;
        Out->States[1].NominalPowerUw = 0u;
        Out->DefaultIdleFState = 1u;
        EpiPofxCopyName(Out->Name, EPI_POFX_NAME_SIZE, "G5MD_DP");
        return true;

    default:
        return false;
    }
}

#ifdef _KERNEL_MODE
// Kernel-mode WDDM adapter helper for DXGKQAITYPE_POWERCOMPONENTINFO.
// Keeps stack frame tiny (< 256 bytes) and returns STATUS_INVALID_PARAMETER on out-of-range index.
inline NTSTATUS EpiPofxFillComponentInfo(const EPI_POFX_STATE* State, UINT ComponentIndex,
                                         DXGK_POWER_RUNTIME_COMPONENT* Out)
{
    if (Out == NULL) { return STATUS_INVALID_PARAMETER; }
    EPI_POFX_COMPONENT_DESC desc;
    if (!EpiPofxGetComponentDesc(State, ComponentIndex, &desc))
    {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(Out, sizeof(*Out));
    Out->StateCount = desc.StateCount;
    for (ULONG s = 0; s < desc.StateCount && s < DXGK_MAX_F_STATES; ++s)
    {
        Out->States[s].TransitionLatency = desc.States[s].TransitionLatency100Ns;
        Out->States[s].ResidencyRequirement = desc.States[s].ResidencyRequirement100Ns;
        Out->States[s].NominalPower = desc.States[s].NominalPowerUw;
    }
    Out->ComponentMapping.ComponentType = static_cast<DXGK_POWER_COMPONENT_TYPE>(desc.ComponentType);
    Out->Flags.Value = 0;
    // Component 0 (G0MD) completes asynchronously via DxgkCbCompleteFStateTransition so DISPATCH_LEVEL calls
    // from PoFx can safely hop to a PASSIVE_LEVEL IO_WORKITEM for mutex/registry/DSI cold re-init.
    Out->Flags.DriverCompletesFStateTransition = (ComponentIndex == EPI_POFX_COMP_G0MD) ? 1u : 0u;
    // ActiveInD3 MUST remain 0 for DXGK_POWER_COMPONENT_OTHER (dxgkrnl rejects ActiveInD3 on OTHER/non-zero F1 latency).
    Out->Flags.ActiveInD3 = 0u;
    Out->ComponentGuid.Data1 = desc.GuidData1;
    Out->ComponentGuid.Data2 = desc.GuidData2;
    Out->ComponentGuid.Data3 = desc.GuidData3;
    for (UINT i = 0; i < 8u; ++i) { Out->ComponentGuid.Data4[i] = desc.GuidData4[i]; }
    for (UINT i = 0; i < DXGK_POWER_COMPONENT_NAME_SIZE && i < EPI_POFX_NAME_SIZE; ++i)
    {
        Out->ComponentName[i] = static_cast<UCHAR>(desc.Name[i]);
    }
    Out->ProviderCount = 0;
    return STATUS_SUCCESS;
}
#endif // _KERNEL_MODE

// ============================================================================
// 4. PoFx F-State Transition Handler (DxgkDdiSetPowerComponentFState)
// ============================================================================

// Arms a collapse cycle BEFORE T3..T6 hardware teardown runs (called by SetPowerState / EnterDeepStandby).
// Enforces Mode 0/1/2/3 guards, clears Mode 2 -> 0 & sets InProgress = 1, and flushes via Ops->OnPersist.
// Fail-closed: if OnPersist fails, rolls back in-memory flags and returns EPI_POFX_ERR_PERSIST_FAIL.
inline unsigned int EpiPofxArmCollapse(EPI_POFX_STATE* State, const EPI_POFX_OPS* Ops = nullptr)
{
    if (State == nullptr) { return EPI_POFX_ERR_INVALID_ARG; }
    if (State->TeardownPrepared != 0u) { return EPI_POFX_OK; }

    if (State->Mode <= EPI_DEEP_STANDBY_POFX_PROBE)
    {
        State->PinF0BlockedCount++;
        State->FState[EPI_POFX_COMP_G0MD] = 0u;
        State->Comp0Active = 1u;
        State->LastReason = (State->Mode == EPI_DEEP_STANDBY_POFX_PROBE)
            ? EPI_DS_REASON_PROBE_ONLY
            : (State->OneShotConsumed != 0u ? EPI_DS_REASON_ONESHOT_DONE : EPI_DS_REASON_DISABLED);
        return (State->OneShotConsumed != 0u) ? EPI_POFX_ERR_ONESHOT_DONE : EPI_POFX_ERR_PINNED_F0;
    }

    if (State->Mode == EPI_DEEP_STANDBY_ONESHOT && State->OneShotConsumed != 0u)
    {
        State->PinF0BlockedCount++;
        State->FState[EPI_POFX_COMP_G0MD] = 0u;
        State->Comp0Active = 1u;
        State->LastReason = EPI_DS_REASON_ONESHOT_DONE;
        return EPI_POFX_ERR_ONESHOT_DONE;
    }

    if (State->Mode == EPI_DEEP_STANDBY_PERSISTENT && State->Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
    {
        State->Mode = EPI_DEEP_STANDBY_OFF;
        State->AutoDisabled = 1u;
        State->LastReason = EPI_DS_REASON_STRIKE_LIMIT;
        if (Ops != nullptr && Ops->OnPersist != nullptr) { (void)Ops->OnPersist(Ops->Ctx, State); }
        return EPI_POFX_ERR_STRIKE_LIMIT;
    }

    const unsigned int savedMode = State->Mode;
    const unsigned int savedOneShot = State->OneShotConsumed;
    if (State->Mode == EPI_DEEP_STANDBY_ONESHOT)
    {
        State->OneShotConsumed = 1u;
        State->Mode = EPI_DEEP_STANDBY_OFF;
    }
    State->InProgress = 1u;

    if (Ops != nullptr && Ops->OnPersist != nullptr)
    {
        if (!Ops->OnPersist(Ops->Ctx, State))
        {
            State->Mode = savedMode;
            State->OneShotConsumed = savedOneShot;
            State->InProgress = 0u;
            State->LastReason = EPI_DS_REASON_PERSIST_FAIL;
            return EPI_POFX_ERR_PERSIST_FAIL;
        }
    }
    return EPI_POFX_OK;
}

inline unsigned int EpiPofxHandleSetFState(EPI_POFX_STATE* State, unsigned int ComponentIndex,
                                           unsigned int FState, const EPI_POFX_OPS* Ops = nullptr)
{
    if (State == nullptr) { return EPI_POFX_ERR_INVALID_ARG; }
    const unsigned int numComp = EpiPofxGetNumComponents(State);
    if (numComp == 0u) { return EPI_POFX_ERR_DISABLED; }
    if (ComponentIndex >= numComp || ComponentIndex >= EPI_POFX_COMP_COUNT)
    {
        return EPI_POFX_ERR_INVALID_COMP;
    }

    // Indices 1..3: dummy 1-F-state (F0-only) slots
    if (ComponentIndex >= EPI_POFX_COMP_GPU0 && ComponentIndex <= EPI_POFX_COMP_GPUMEM)
    {
        if (FState != 0u) { return EPI_POFX_ERR_INVALID_FSTATE; }
        State->FState[ComponentIndex] = 0u;
        State->TransitionCount[ComponentIndex]++;
        return EPI_POFX_OK;
    }

    // Indices 4 (G4MD eDP) and 5 (G5MD DP): unused on spacewar; accept F0/F1 with zero MMIO
    if (ComponentIndex == EPI_POFX_COMP_G4MD || ComponentIndex == EPI_POFX_COMP_G5MD)
    {
        if (FState > 1u) { return EPI_POFX_ERR_INVALID_FSTATE; }
        State->FState[ComponentIndex] = FState;
        State->TransitionCount[ComponentIndex]++;
        return EPI_POFX_OK;
    }

    // Index 0 (G0MD Primary DSI0/MDP Display)
    if (FState > 1u) { return EPI_POFX_ERR_INVALID_FSTATE; }

    if (FState == 1u)
    {
        // Idempotent if already collapsed
        if (State->FState[EPI_POFX_COMP_G0MD] == 1u) { return EPI_POFX_OK; }

        // If SetPowerState did not already arm & execute T3..T6 teardown, enforce guards, persist, and tear down now.
        if (State->TeardownPrepared == 0u)
        {
            const unsigned int armRc = EpiPofxArmCollapse(State, Ops);
            if (armRc != EPI_POFX_OK) { return armRc; }

            if (Ops != nullptr && Ops->OnEnterF1 != nullptr)
            {
                const unsigned int rc = Ops->OnEnterF1(Ops->Ctx, State);
                if (rc != EPI_POFX_OK)
                {
                    State->InProgress = 0u;
                    State->LastReason = EPI_DS_REASON_TEARDOWN_FAIL;
                    if (Ops->OnPersist != nullptr) { (void)Ops->OnPersist(Ops->Ctx, State); }
                    return EPI_POFX_ERR_TEARDOWN_FAIL;
                }
            }
            State->TeardownPrepared = 1u;
        }

        State->FState[EPI_POFX_COMP_G0MD] = 1u;
        State->Comp0Active = 0u;
        State->GdscCollapseCount++;
        State->TransitionCount[EPI_POFX_COMP_G0MD]++;
        State->LastColdWakeStep = EPI_COLD_STEP_T7_POFX_F1;
        return EPI_POFX_OK;
    }

    // FState == 0u (F1 -> F0 wake & cold re-init)
    if (State->FState[EPI_POFX_COMP_G0MD] == 0u && State->TeardownPrepared == 0u)
    {
        State->Comp0Active = 1u;
        return EPI_POFX_OK;
    }

    unsigned int wakeRc = EPI_DS_REASON_OK;
    if (Ops != nullptr && Ops->OnExitF1 != nullptr)
    {
        wakeRc = Ops->OnExitF1(Ops->Ctx, State);
    }

    State->FState[EPI_POFX_COMP_G0MD] = 0u;
    State->Comp0Active = 1u;
    State->TeardownPrepared = 0u;
    State->InProgress = 0u;
    State->TransitionCount[EPI_POFX_COMP_G0MD]++;

    if (wakeRc == EPI_DS_REASON_OK)
    {
        State->ColdWakeCount++;
        State->Strikes = 0u;
        State->LastReason = EPI_DS_REASON_OK;
        State->LastColdWakeStep = EPI_COLD_STEP_R7_DONE;
        if (Ops != nullptr && Ops->OnPersist != nullptr) { (void)Ops->OnPersist(Ops->Ctx, State); }
        return EPI_POFX_OK;
    }

    // Cold re-init failed: record strike and auto-rollback to OFF if strike limit reached!
    State->ColdWakeFailCount++;
    State->Strikes++;
    State->LastReason = wakeRc;
    if (State->Mode == EPI_DEEP_STANDBY_PERSISTENT && State->Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
    {
        State->Mode = EPI_DEEP_STANDBY_OFF;
        State->AutoDisabled = 1u;
        State->LastReason = EPI_DS_REASON_STRIKE_LIMIT;
    }
    if (Ops != nullptr && Ops->OnPersist != nullptr) { (void)Ops->OnPersist(Ops->Ctx, State); }
    return EPI_POFX_ERR_COLD_WAKE_FAIL;
}

// Only the caller winning the edge issues the corresponding Dxgk callback.
inline bool EpiPofxChangeRef(EPI_POFX_STATE* State, bool Active)
{
    if (EpiPofxGetNumComponents(State) == 0u) { return false; }
    const long next = Active ? 1L : 0L;
#ifdef _KERNEL_MODE
    return InterlockedCompareExchange(&State->Comp0ActiveRef, next, 1L - next) == 1L - next;
#else
    if (State->Comp0ActiveRef == next) { return false; }
    State->Comp0ActiveRef = next;
    return true;
#endif
}

enum EPI_POFX_REQUEST { EpiPofxUnknown, EpiPofxPrepare, EpiPofxStarted, EpiPofxStopped };
inline bool EpiPofxHandleControlRequest(EPI_POFX_STATE* State, EPI_POFX_REQUEST Request = EpiPofxUnknown)
{
    if (State == nullptr) { return false; }
    State->ControlReqCount++;
    if (Request == EpiPofxStopped)
    {
        // The framework discarded the registration. No Idle callback is legal here.
        (void)EpiPofxChangeRef(State, false);
        return false;
    }
    return (Request == EpiPofxPrepare || Request == EpiPofxStarted) && EpiPofxChangeRef(State, true);
}

// ============================================================================
// 5. Pure Injectable T3-T6 Teardown & R1-R7 Cold Re-Init Orchestrators
//    (Shared verbatim between Epinephrine.sys epi_dsi.cxx and mdss_cold_test.cxx)
// ============================================================================

struct EPI_COLD_REINIT_OPS
{
    void*                Ctx;
    EPI_MDSS_MMIO_OPS    Mmio;
    EpiGpioSetFn         GpioSet;
    EpiDelayMsFn         DelayMs;
    EpiDsiCommitChunkFn  CommitDmaChunk;
    unsigned int         (*PanelOffDcs)(void* Ctx);
    void                 (*IsrSyncBarrier)(void* Ctx);
    unsigned int         (*VerifyLiveFrames)(void* Ctx, unsigned int MinFrames, unsigned int TimeoutMs);
};

// Executes T3 (Panel Off DCS) -> T4 (Quiesce INTF1/DSI0) -> T5 (Disable DSI0/PHY/PLL) ->
// T6 (Assert GPIO 44 LOW + 2 ms) -> Atomic MdssPowered = 0 drain + ISR sync barrier.
// Returns EPI_DS_REASON_OK on success, or non-zero EPI_DS_REASON_* on failure (leaving Guard powered!).
inline unsigned int EpiPofxRunTeardown(EPI_POFX_STATE* State, EPI_MDSS_POWER_GUARD* Guard,
                                       const EPI_COLD_REINIT_OPS* Ops, unsigned int Lines,
                                       unsigned int ResetGpio)
{
    if (State == nullptr || Guard == nullptr || Ops == nullptr || Ops->Mmio.Read32 == nullptr ||
        Ops->Mmio.Write32 == nullptr || Ops->GpioSet == nullptr)
    {
        return EPI_DS_REASON_TEARDOWN_FAIL;
    }

    // T3: Panel Off DCS (0x28 DISPLAY_OFF -> 20 ms -> 0x10 SLEEP_IN -> 120 ms)
    State->LastColdWakeStep = EPI_COLD_STEP_T3_PANEL_OFF;
    if (Ops->PanelOffDcs != nullptr)
    {
        const unsigned int pRc = Ops->PanelOffDcs(Ops->Ctx);
        if (pRc != EPI_DS_REASON_OK) { return EPI_DS_REASON_PANEL_FAIL; }
    }

    // T4 + T5: Quiesce INTF1/DSI0 and disable DSI0 controller, PHY clocks, PLL, RBUF, PHY analog
    State->LastColdWakeStep = EPI_COLD_STEP_T4_QUIESCE;
    const unsigned int tdRc = EpiMdssTeardownDsiAndPhy(&Ops->Mmio, Lines, 60000u);
    if (tdRc != EPI_MDSS_OK) { return EPI_DS_REASON_TEARDOWN_FAIL; }
    State->LastColdWakeStep = EPI_COLD_STEP_T5_DSI_PHY_OFF;

    // T6: Assert panel reset GPIO LOW + 2 ms (prevents back-powering when LDO12_C drops in T7)
    State->LastColdWakeStep = EPI_COLD_STEP_T6_GPIO_LOW;
    if (!EpiPanelAssertResetLow(ResetGpio, Ops->GpioSet, Ops->DelayMs, Ops->Ctx))
    {
        return EPI_DS_REASON_TEARDOWN_FAIL;
    }

    // Atomic Anti-SError barrier: drop MdssPowered -> 0, drain all active MMIO readers, sync with ISR!
    if (!Guard->BeginPowerCollapse(Ops->Mmio.DelayUs, Ops->Mmio.Ctx, 50000u))
    {
        // Readers did not drain cleanly: abort before collapsing GDSC.
        return EPI_DS_REASON_TEARDOWN_FAIL;
    }
    if (Ops->IsrSyncBarrier != nullptr)
    {
        Ops->IsrSyncBarrier(Ops->Ctx);
    }
    State->TeardownPrepared = 1u;
    return EPI_DS_REASON_OK;
}

// Executes R1 (Verify GDSC PWR_ON) -> R2 (Golden DSI0 PHY + 5nm PLL 687 Mbps + DISP_CC RCG muxes) ->
// R3 (Golden DSI0 CTRL LP11) -> R4 (GPIO 44 HIGH 10ms -> LOW 2ms -> HIGH 32ms) ->
// R5 (All 106 verbatim RM692E5 <DSIInitSequence> cmds in LP mode with RefreshHz & Brightness) ->
// R6 (Golden MDP/DPU 7.2/DSC0/VIG0/LM0/PP0/CTL0/INTF1 + CTL0_FLUSH + >=2 live frames) ->
// R7 (Atomic Guard->EndPowerRestore()).
// Fail-closed: NEVER enables Guard (MdssPowered stays 0) if ANY step R1..R6 fails!
inline unsigned int EpiPofxRunColdReinit(EPI_POFX_STATE* State, const EPI_MDSS_SNAPSHOT* Snap,
                                         EPI_MDSS_POWER_GUARD* Guard, const EPI_COLD_REINIT_OPS* Ops,
                                         unsigned char* DmaBuf, unsigned int DmaBufCap,
                                         unsigned int ResetGpio, unsigned int RefreshHz,
                                         unsigned int BrightnessLevel, unsigned int LiveSrc0Addr)
{
    if (State == nullptr || Snap == nullptr || Guard == nullptr || Ops == nullptr ||
        Ops->Mmio.Read32 == nullptr || Ops->Mmio.Write32 == nullptr || Ops->GpioSet == nullptr ||
        Ops->CommitDmaChunk == nullptr || DmaBuf == nullptr || DmaBufCap < 8u)
    {
        return EPI_DS_REASON_NO_SNAPSHOT;
    }
    if (Snap->Valid == 0u || Snap->Version != EPI_MDSS_SNAPSHOT_VERSION)
    {
        return EPI_DS_REASON_NO_SNAPSHOT;
    }

    // R1: Verify DISPCC_MDSS_CORE_GDSCR (0x0AF01004) bit 31 PWR_ON == 1 BEFORE touching ANY 0x0AE* MMIO!
    State->LastColdWakeStep = EPI_COLD_STEP_R1_GDSC;
    const unsigned int gdscRc = EpiMdssVerifyGdscOn(&Ops->Mmio, 5000u);
    State->LastGdscReg = Ops->Mmio.Read32(Ops->Mmio.Ctx, EPI_MDSS_BLK_DISP_CC, EPI_DISPCC_MDSS_CORE_GDSCR);
    if (gdscRc != EPI_MDSS_OK) { return EPI_DS_REASON_GDSC_FAIL; }

    // R2: Replay golden DSI0 PHY v4.1 + 5 nm PLL (687 Mbps) & wait for PLL lock
    State->LastColdWakeStep = EPI_COLD_STEP_R2_PHY_PLL;
    const unsigned int pllRc = EpiMdssRestorePhyPll(&Ops->Mmio, Snap, 5000u);
    State->LastPllStatus = Ops->Mmio.Read32(Ops->Mmio.Ctx, EPI_MDSS_BLK_DSI0_PLL, DSI_PLL_STATUS);
    if (pllRc != EPI_MDSS_OK) { return EPI_DS_REASON_PLL_FAIL; }

    // R2b: Verify/restore DISP_CC BYTE0 / PCLK0 / ESC0 RCG muxes (no-op if PEP0 preserved them)
    State->LastColdWakeStep = EPI_COLD_STEP_R2_DISPCC_RCG;
    const unsigned int rcgRc = EpiMdssRestoreDispCcMuxes(&Ops->Mmio, Snap, 500u);
    if (rcgRc != EPI_MDSS_OK) { return EPI_DS_REASON_PLL_FAIL; }

    // R3: Replay golden DSI0 controller into LP11 command mode & verify DSI_LANE_STATUS & 0x1F == 0x1F
    State->LastColdWakeStep = EPI_COLD_STEP_R3_DSI_LP11;
    const unsigned int dsiRc = EpiMdssRestoreDsiCtrl(&Ops->Mmio, Snap, 2000u);
    State->LastDsiCtrlOnWake = Ops->Mmio.Read32(Ops->Mmio.Ctx, EPI_MDSS_BLK_DSI0_CTRL, DSI_CTRL);
    if (dsiRc != EPI_MDSS_OK) { return EPI_DS_REASON_DSI_FAIL; }

    // R4: RM692E5 hardware reset on TLMM GPIO 44 (HIGH 10 ms -> LOW 2 ms -> HIGH 32 ms)
    State->LastColdWakeStep = EPI_COLD_STEP_R4_GPIO_RESET;
    if (!EpiPanelRunResetSequence(ResetGpio, Ops->GpioSet, Ops->DelayMs, Ops->Ctx))
    {
        return EPI_DS_REASON_PANEL_FAIL;
    }

    // R5: Transmit all 106 verbatim RM692E5 <DSIInitSequence> commands in embedded LP mode
    State->LastColdWakeStep = EPI_COLD_STEP_R5_PANEL_INIT;
    const unsigned int savedDmaCtrl = Ops->Mmio.Read32(Ops->Mmio.Ctx, EPI_MDSS_BLK_DSI0_CTRL, EPI_DSI_CMD_MODE_DMA_CTRL);
    const unsigned int lpDmaCtrl = savedDmaCtrl | 0x14000000u; // EMBEDDED_MODE (bit 28) | LP_POWER_MODE (bit 26)
    if (lpDmaCtrl != savedDmaCtrl)
    {
        Ops->Mmio.Write32(Ops->Mmio.Ctx, EPI_MDSS_BLK_DSI0_CTRL, EPI_DSI_CMD_MODE_DMA_CTRL, lpDmaCtrl);
    }
    unsigned int chunks = 0u;
    const bool panelOk = EpiDsiReplayColdInit(DmaBuf, DmaBufCap, RefreshHz, BrightnessLevel,
                                              Ops->CommitDmaChunk, Ops->DelayMs, Ops->Ctx, &chunks);
    if (lpDmaCtrl != savedDmaCtrl)
    {
        Ops->Mmio.Write32(Ops->Mmio.Ctx, EPI_MDSS_BLK_DSI0_CTRL, EPI_DSI_CMD_MODE_DMA_CTRL, savedDmaCtrl);
    }
    if (!panelOk || chunks == 0u) { return EPI_DS_REASON_PANEL_FAIL; }

    // R6: Replay golden MDP/DPU 7.2/DSC0/VIG0/LM0/PP0/CTL0/INTF1 + CTL0_FLUSH
    State->LastColdWakeStep = EPI_COLD_STEP_R6_MDP_REPLAY;
    const unsigned int mdpRc = EpiMdssRestoreMdpPipeline(&Ops->Mmio, Snap, LiveSrc0Addr, RefreshHz);
    if (mdpRc != EPI_MDSS_OK) { return EPI_DS_REASON_NO_FRAMES; }

    // R6b: Confirm >= 2 live frames scanning out before re-enabling general MDSS MMIO
    State->LastColdWakeStep = EPI_COLD_STEP_R6_FRAME_VERIFY;
    if (Ops->VerifyLiveFrames != nullptr)
    {
        const unsigned int liveFrames = Ops->VerifyLiveFrames(Ops->Ctx, 2u, 120u);
        if (liveFrames < 2u) { return EPI_DS_REASON_NO_FRAMES; }
    }

    // R7: Safe to re-enable MDSS MMIO for ISR, VSync timer, brightness, refresh, GetScanLine, W4b!
    Guard->EndPowerRestore();
    State->LastColdWakeStep = EPI_COLD_STEP_R7_DONE;
    return EPI_DS_REASON_OK;
}

/* ============================================================================
 * COORDINATOR INTEGRATION SNIPPET (~15 lines across 3 files outside Milestone C scope)
 * ============================================================================
 *
 * 1) src/epinephrine/epi_wddm.hxx (header include; single source of truth lives on Bdd->EpiDsiMut()->Pofx,
 *    or mirror EPI_POFX_STATE Pofx; inside _EPI_WDDM if desired):
 *
 *      #include "epi_pofx.hxx"
 *
 *    (In epi_wddm.cxx struct _EPI_WDDM: add `EPI_POFX_STATE* Pofx;` initialized in
 *     wddm/lifecycle.inc: `W->Pofx = &Bdd->EpiDsiMut()->Pofx;` â€” OR `EPI_POFX_STATE Pofx;` synced!)
 *
 * 2) src/epinephrine/wddm/adapter.inc (inside EpiWddmQueryAdapterInfo switch):
 *
 *      case DXGKQAITYPE_NUMPOWERCOMPONENTS:
 *      {
 *          if (p->OutputDataSize < sizeof(UINT)) { EPI_QAI_SMALL(W); }
 *          *static_cast<UINT*>(p->pOutputData) = EpiPofxGetNumComponents(&W->Bdd->EpiDsiMut()->Pofx);
 *          return STATUS_SUCCESS;
 *      }
 *      case DXGKQAITYPE_POWERCOMPONENTINFO:
 *      {
 *          if (p->InputDataSize < sizeof(UINT) || p->pInputData == NULL) { return STATUS_INVALID_PARAMETER; }
 *          if (p->OutputDataSize < sizeof(DXGK_POWER_RUNTIME_COMPONENT)) { EPI_QAI_SMALL(W); }
 *          const UINT idx = *static_cast<const UINT*>(p->pInputData);
 *          EPI_POFX_STATE* pofx = &W->Bdd->EpiDsiMut()->Pofx;
 *          const NTSTATUS st = EpiPofxFillComponentInfo(pofx, idx,
 *                                  static_cast<DXGK_POWER_RUNTIME_COMPONENT*>(p->pOutputData));
 *          if (NT_SUCCESS(st)) { EpiPofxMarkRegistered(pofx); }
 *          return st;
 *      }
 *
 * 3) src/epinephrine/wddm/control.inc (replace stubs in SetPowerComponentFState / PowerRuntimeControlRequest):
 *
 *      NTSTATUS APIENTRY EpiWddmSetPowerComponentFState(IN_CONST_HANDLE DriverContext, UINT ComponentIndex, UINT FState)
 *      {
 *          EPI_WDDM* W = EpiW(DriverContext);
 *          if (W == NULL) { return STATUS_SUCCESS; }
 *          EpiDdi(W, EpiDdiSetPowerComponentFState);
 *          (void)EpiDsiHandlePofxFState(W->Bdd->EpiDsiMut(), W->Dxgk, W->Pdo, ComponentIndex, FState);
 *          return STATUS_SUCCESS; // WDDM requires STATUS_SUCCESS from SetPowerComponentFState
 *      }
 *
 *      PREPARE_TO_START and STARTED acquire one G0MD reference per registration.
 *      STOPPED retires the reference without calling back into the stopped framework.
 *
 * 4) Optional W-4b belt-and-suspenders guard in src/epinephrine/epi_w4b.inc & wddm/display.inc:
 *      - In EpiW4bService / EpiW4bScanout / EpiW4bRestoreBootFb / EpiW4bCheckHwPrecond:
 *        `if (!EpiMdssGuardIsPowered(&g_EpiMdssGuard)) { return ...; }`
 * ============================================================================ */
