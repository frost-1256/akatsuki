// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - GMU boot, GPU probes and resident session. Independent of KMDOD.
//
// Clean room: register offsets, the firmware block format, the GMU memory layout and the boot order are hardware /
// firmware facts read from mainline Linux (a6xx_gmu.c, a6xx_gmu.xml, a6xx_hfi.c/.h, a6xx_catalog.c) used as a
// datasheet only; no code taken. Nothing here is derived from qcdxkm. The adreno SMMU is only driven through the
// epi_smmu.hxx API.
//
// Order (inside the EpiGpuProbe CX window; CM3 held in reset on entry, GX off):
//   1. Regions: fixed a660-family GMU buffers (dummy 16 KB @0x60000000, debug 28 KB @0x60400000, log 16 KB
//      @0x60004000, HFI 16 KB @0x60008000), then every size-0 descriptor block of a660_gmu.bin outside the TCMs
//      (icache code @0x4000, zero-initialised regions @0x100000/0x200000/0x300000). Descriptors already covered by a
//      fixed buffer (the two type-7 pages inside dummy) are skipped.
//   2. Allocate each region (physically contiguous, non-cached), zero it, copy the data blocks that fall in it, and
//      build the HFI queue table (table header + 3 queue headers, queues at +4/8/12 KB).
//   3. EpiSmmuCreate + EpiSmmuMap for every region (SMMU still disabled).
//   4. Initialise ten RSCC controls, then GMU setup: CX FAL interfaces, ITCM/DTCM load with read-back,
//      FW_INIT_RESULT 0, BOOT_CONFIG 2, RPMH_CTRL=0xF11,
//      HFI table, AHB fence range, CM3_CFG, chip id, log buffer, bus/cache config, inter-frame control.
//      Bit10 additionally applies four GBIF QSB settings after the log address, with GX still off.
//   5. EpiSmmuEnable, then release the CM3 (SYSRESET 1, CP_RESP 0, SYSRESET 0) and poll FW_INIT_RESULT. This
//      firmware is newer than 0x20010004, so the done value is (v & 0x1FF) == 0x100. Up to 100 ms.
//      Bit11 first votes GCC GPLL0_DIV and switches GMU/hub RCGs to 200/150 MHz while CM3 is reset.
//   6. After successful FW init, start HFI and send PERF_TABLE / BW_TABLE; bit9 adds CORE_FW_START / START.
//      Bit10 adds GX_BW_PERF_VOTE after START and read-only GCC/TCS/CX-busy/GBIF observations.
//      Bit12 then performs OOB GPU_SET/release and PREPARE_SLUMBER before diagnostics/reset.
//      Bit13 reads six GX registers once each after OOB ACK and GX-on checks, strictly before release.
//      Bit14 then clears CX GBIF_HALT and RBBM_GBIF_HALT with immediate posted-write readbacks.
//      Bit15 then clears four SECVID TSB controls under the same OOB lease (stage A only).
//      Bit16 follows successful stage A with twelve ADDR_MODE controls set to 1; bit17 then enables hwcg.
//      Bit18 then applies stage D fixed settings without CP_AHB_CNTL; no CP execution is started.
//      Bit19 adds stage E UBWC / CP protection settings after successful stage D under the same OOB lease.
//      Bit20 then writes CP_AHB_CNTL and reads four known registers, still before OOB release.
//      Bit21 prepares GPU buffers/streams before Enable and programs seven CP bases under OOB; CP remains stopped.
//      Bit22 explicitly starts SQE, publishes ME_INIT, and waits for CP/GMU idle under the same OOB lease.
//      Bit23 appends the scratch/MEM_WRITE/REG_TO_MEM probe and waits for WPTR=20 before releasing OOB.
//      Bit24 appends CACHE_FLUSH_TS without IRQ, waits for WPTR=25 and verifies both new and preserved data.
//      Bit25 probes the IRQ source with MASK=0; never unmasks the interrupt line or changes the ISR.
//      Bit26 calls one IB at ring+0x6000, then a return-to-ring event; WPTR=39, no new memory mappings.
//      Bit27 fills a 16x16 RGBA8 image through CP_BLIT in a second IB; WPTR=48, existing ring memory only.
//      Bit28 applies three magic registers then repeats the fill, records global faults and scans ring memory.
//      Bit29 performs direct PAS zap loading, then SET_SECURE_MODE 0 and repeats the fill under OOB.
//      Bit31 follows successful Z-1c with one compute shader invocation and global store; WPTR=82.
//      EpiGpuProbe2 bit0 follows successful S-1 with a VS/FS RECTLIST draw to a private 16x16 target; WPTR=91.
//      Record ACKs/queue indices,
//      diagnostics, the SMMU fault state and the GMU log; put CM3 back in reset, bit12 rpmh_stop, check RSCC/GX idle.
//   7. EpiSmmuDisable, restore GMU controls, optional GBIF and RSCC, then Unmap / Destroy / free.
//      A failed Disable keeps everything and asks the caller to keep
//      CX on (*KeepCx).
// Not done here: rpmh_start, force_off, SECVID_TRUST_CNTL, GPU PDC (reading it reset the phone on 2026-11-07).
// No PLL programming; bit11 uses the existing GCC GPLL0_DIV source.
// Preserve all RSCC HIDDEN_TCS ADDR and PDC slave/sequence/match values.

#ifdef EPI_GMU_HOST_TEST
#include "gmu_shim.hxx"
#else
#include "BDD.hxx"
#include "epi_hw.hxx"
#include <ntstrsafe.h>
#endif
#include "epi_smmu.hxx"
#include "epi_gmu.hxx"
#include "epi_zap.hxx"
#include "epi_soc_profile.hxx"
#include "epi_w2b.hxx"
#include "epi_w3.hxx"
#include "epi_w3c.hxx"
#include "epi_w4a.hxx"
#include "epi_w5.hxx"
#include "epi_gpu_irq.hxx"

#define EPI_GMU_GPU_BASE        0x03D00000ULL
#define EPI_GMU_PAGE_C_PHYS     0x03D7D000ULL       // dwords 0x1F400..0x1F7FF
#define EPI_GMU_PAGE_A_PHYS     0x03D7E000ULL       // dwords 0x1F800..0x1FBFF
#define EPI_GMU_PAGE_B_PHYS     0x03D8E000ULL       // dwords 0x23800..0x23BFF
#define EPI_GMU_ITCM_PHYS_      (EPI_GMU_GPU_BASE + 0x1B400ULL * 4)
#define EPI_GMU_DTCM_PHYS_      (EPI_GMU_GPU_BASE + 0x1C400ULL * 4)
#define EPI_GMU_TCM_SIZE        0x4000UL
#define EPI_GMU_ITCM_BASE       0x00000000UL
#define EPI_GMU_DTCM_BASE       0x10004000UL        // a650 family
#define EPI_GMU_VER_DTCM_OFF    0x3FE0UL            // CORE_FW_VERSION (dword 0x1D3F8)
#define EPI_GMU_RSCC_PHYS       0x03DE0000ULL
#define EPI_GMU_RSCC_SIZE       0x2000UL
#define EPI_GMU_GBIF_PHYS       (EPI_GMU_GPU_BASE + 0xF000ULL)
#define EPI_GMU_GCC_VOTE_PHYS   0x00152000ULL
static_assert(EPI_GMU_RSCC_SIZE>=0x1500,"RSCC mapping must cover TCS3 status");

// register dwords (from the GPU base)
#define R_ICACHE_CONFIG         0x1F400
#define R_DCACHE_CONFIG         0x1F401
#define R_SYS_BUS_CONFIG        0x1F40F
#define R_CM3_SYSRESET          0x1F800
#define R_CM3_BOOT_CONFIG       0x1F801
#define R_CM3_FW_BUSY           0x1F81A
#define R_CM3_FW_INIT_RESULT    0x1F81C
#define R_CM3_CFG               0x1F82D
#define R_PWR_COL_IFRAME_CTRL   0x1F8C0
#define R_GMU_RPMH_CTRL         0x1F8E8
#define R_GMU_RPMH_POWER_STATE  0x1F8EC
#define R_CX_FAL_INTF           0x1F8F0
#define R_CX_FALNEXT_INTF       0x1F8F1
#define R_PWR_COL_CP_MSG        0x1F900
#define R_PWR_COL_CP_RESP       0x1F901
#define R_HFI_SFR_ADDR          0x1F982
#define R_HFI_CTRL_STATUS       0x1F980
#define R_HFI_QTBL_INFO         0x1F984
#define R_HFI_QTBL_ADDR         0x1F985
#define R_HFI_CTRL_INIT         0x1F986
#define R_GMU2HOST_INTR_CLR     0x1F991
#define R_GMU2HOST_INTR_INFO    0x1F992
#define R_HOST2GMU_INTR_SET     0x1F994
#define R_GENERAL_0             0x1F9C5
#define R_GENERAL_1             0x1F9C6
#define R_GENERAL_7             0x1F9CC
#define R_AO_HOST_INTR          0x23B05
#define R_AHB_FENCE_RANGE_0     0x23B11

// values (a660 family / A635, chip id 0x06030500 in the GMU packing)
#define V_GMU_CHIPID            0x06035000UL
#define V_AHB_FENCE_RANGE_0     (0x80000000UL | (0x0AUL << 18) | 0xA0UL)
#define V_CM3_CFG               0x4052UL
#define V_IFRAME_CTRL           0x09C40400UL
#define V_FW_INIT_MASK          0x1FFUL
#define V_FW_INIT_DONE          0x100UL

// fixed GMU buffers
#define EPI_GMU_DUMMY_IOVA      0x60000000UL
#define EPI_GMU_DUMMY_SIZE      0x4000UL
#define EPI_GMU_DEBUG_IOVA      0x60400000UL
#define EPI_GMU_DEBUG_SIZE      0x7000UL
#define EPI_GMU_LOG_IOVA        0x60004000UL
#define EPI_GMU_LOG_SIZE        0x4000UL
#define EPI_GMU_HFI_IOVA        0x60008000UL
#define EPI_GMU_HFI_SIZE        0x4000UL
#define EPI_GMU_LOG_DUMP        0x2000UL
static_assert(EPI_GMU_LOG_DUMP<=EPI_GMU_LOG_SIZE,"GMU log dump must fit its allocated region");

#define EPI_GMU_MAX_REGIONS     18
#define EPI_GMU_POLL_LOOPS      1000                // x 100 us
#define EPI_GMU_TAG             'gmEE'

typedef struct _EPI_GMU_FBLK { ULONG Addr; ULONG Size; ULONG Type; ULONG Value; } EPI_GMU_FBLK;

struct GMU_REGION {
    ULONG Iova, Size, Flags;
    PVOID Va;
    PHYSICAL_ADDRESS Pa;
    BOOLEAN Mapped;
    BOOLEAN External; // Physical RAM owned by the display subsystem: never allocate, zero, or free it.
};
struct GMU_W3_TRACE;
struct GMU_W3B1_TRACE {
    ULONG Version,Bytes,IrqFences,Watchdogs,LastSeq,FenceSeen,Pending,DrainTimeouts;
};
static_assert(sizeof(GMU_W3B1_TRACE)==32,"W-3b-1 owner trace ABI v1");
struct GMU_W3_PIPE_SLOT { EPI_W3_JOB Job; ULONGLONG Begin; };
struct GMU_W3_PIPE_TRACE {
    ULONG Version,Bytes,MaxInFlight,InFlight,Watchdogs,LastSeq,FenceSeen;
    ULONG RingHead,RingTail,RingUsed,MaxRingUsed,RingWaits,DrainTimeouts;
    // Version 2: a serial ring user (W-3c, W-4a, W-5a, W-2b, P-2) had to wait for the pipeline
    ULONG SerialDrains,SerialDrainMaxUs,SerialRetries; // Retries: still busy after GmuW3DrainLimit
};
static_assert(sizeof(GMU_W3_PIPE_TRACE)==64,"W-3b-2 owner trace ABI v2");
struct GMU_W3_PIPE {
    GMU_W3_PIPE_TRACE T;
    GMU_W3_PIPE_SLOT Slots[8];
    ULONG Head,CompletedSeq;
    BOOLEAN Initialized,FailureValid;
    ULONGLONG DrainBegin;
};
struct GMU_A1_TIMING {
    ULONG Version,Bytes,FrameLimitUs,Frame,ElapsedUs,FrameWaitUs,FrameMaxWaitUs,FailFrame,Timeouts;
};
static_assert(sizeof(GMU_A1_TIMING)==36,"A-1 timing ABI v1");
struct GMU_W3C_TRACE {
    ULONG Version,Bytes,Jobs,Good,Failed,Blits,PreFlushes,MaxUs;
    ULONGLONG SumUs;
    EPI_W3C_JOB Last,FirstBad;
    EPI_W2B_CP_TRACE Cp;
    EPI_W2B_FAULT_TRACE Fault;
    ULONG Stage,FenceSeen,RingPos,RingTarget;
};
static_assert(sizeof(GMU_W3C_TRACE)==400,"W-3c owner trace ABI v1");
struct GMU_W3C_WORK {
    ULONG Ops; BOOLEAN Pending,Issued,PartialFlush;
    ULONG HandoffAfter;
    struct {
        ULONG Version,Total,Fills,Copies;
        struct { ULONG Op,Bytes,Status,GpuUs,Packets,PeakUs,GapUs,Stage; } Rows[18];
    } History;
    EPI_W3C_JOB Job;
    GMU_W3C_TRACE Trace;
    // Separate from the stable v1 trace. Times in microseconds.
    struct { ULONG Version,Job,Packets,StartUs,LastUs,PeakUs,PeakPacket,Polls,Ready,MaxGapUs; } Timing;
    ULONGLONG LastEnd;
    ULONG Words[128],Count;
    ULONGLONG Begin;
};
struct GMU_TEST {
    GMU_REGION Regions[EPI_GMU_MAX_REGIONS];
    ULONG Count;
    EPI_SMMU* Smmu;
    PVOID Maps[8]; // control C/A/B, ITCM, DTCM, RSCC, optional GBIF/GCC vote; retained on failed teardown
    ULONG SmmuCbar[5][3]; // GX snapshot stages: {stage, query NTSTATUS, CBAR0}
    BOOLEAN W2Pending;
    EPI_W2B_JOB W2Job;
    BOOLEAN W3b0,W3b1,W3b2,IrqKeep,AllowWarm,OffscreenDiag;
    GMU_W3_PIPE Pipe;
    GMU_A1_TIMING A1Timing;
    GMU_W3C_WORK W3c;
    GMU_W4A_WORK W4a;
    GMU_W5_WORK W5;
    GMU_W3B1_TRACE W3Irq;
    EPI_W3_JOB W3Job; // owner copy: mailbox request may disappear in the DPC
    ULONGLONG W3Begin;
    PVOID IrqMaps[3]; // quarantined on failed synchronized disarm
    EPI_GPU_IRQ_TRACE Irq;
    GMU_W3_TRACE* W3; // borrowed from the pooled boot traces; NULL without opt-in
    // Runtime GX DVFS (HFI GX_BW_PERF_VOTE id=30, levels 1=315 / 2=450 / 3=550 MHz)
    ULONG HfiSeq;
    ULONG PerfLevel;
    ULONG PerfTarget;
    ULONG PerfSwitches;
    ULONG PerfFails;
    BOOLEAN PerfFailed;
    NTSTATUS PerfFirstStatus; // of the first failed switch, to PerfFailLevel
    ULONG PerfFailLevel;
    // Registry logging of single jobs. Every job of every process waits for the owner thread, so a persistent session
    // logs only the first W-2b job and failures (see GmuW2Job); the periodic diagnostics carry the rest.
    BOOLEAN JobLog,W2Logged;
    ULONG W2Jobs,W2MaxUs; // whole job on the owner thread, with its logging
    ULONGLONG W2SumUs;
    EPI_W2B_FAULT_TRACE W2Fault;
    EPI_W2B_CP_TRACE W2Cp;
};
static volatile LONG g_GpuQuarantined=0;
BOOLEAN EpiGpuQuarantined() { return InterlockedCompareExchange(&g_GpuQuarantined,0,0)!=0; }
static GMU_TEST* g_KeptGmu = NULL; // debugger-visible ownership of quarantined allocations
static const ULONG GmuG1Iova[]={0x70000000,0x70010000,0x70020000};
static const ULONG GmuG1Size[]={0xA000,0x8000,0x1000};
static const ULONG GmuG1Flags[]={EPI_SMMU_READ,EPI_SMMU_READ|EPI_SMMU_WRITE,
                                EPI_SMMU_READ|EPI_SMMU_WRITE|EPI_SMMU_PRIVILEGED};
struct GMU_G1_TRACE {
    ULONG Requested;
    NTSTATUS MemoryStatus, RegisterStatus;
    ULONG Reason, Count, Gdscr, GxHm, SqeBytes, SqeFirst, SqeLast;
    ULONG Regions[3][6], Before[7], Value[7], After[7];
};
static_assert(sizeof(GMU_G1_TRACE)==196,"G-1 diagnostic ABI");
static VOID GmuG1TraceInit(GMU_G1_TRACE* t,BOOLEAN ShortRing=FALSE,BOOLEAN Wddm=FALSE)
{
    RtlFillMemory(t,sizeof(*t),0xFF);
    t->Requested=1; t->MemoryStatus=STATUS_NOT_FOUND; t->RegisterStatus=STATUS_NOT_FOUND;
    t->Reason=1; t->Count=0;
    const ULONG hi=Wddm ? 0xFFFFFFFFUL : 0UL;
    const ULONG values[]={GmuG1Iova[0],hi,GmuG1Iova[1],hi,ShortRing ? 0x20BUL : 0x20CUL,GmuG1Iova[2],hi};
    for (ULONG i=0;i<7;++i) { t->Value[i]=values[i]; }
    for (ULONG i=0;i<3;++i)
    { t->Regions[i][0]=GmuG1Iova[i]; t->Regions[i][1]=GmuG1Size[i]; t->Regions[i][2]=GmuG1Flags[i]; t->Regions[i][5]=0; }

}

#include "gmu/memory_plan.inc"
// Probe execution is serialized by the caller; use atomic updates so sampling never raises the minimum.
static volatile LONG g_GmuStackMin=0x7FFFFFFF;
VOID EpiGmuStackReset()
{
    InterlockedExchange(&g_GmuStackMin,0x7FFFFFFF);
}
ULONG EpiGmuStackMinimum()
{
    const LONG value=InterlockedCompareExchange(&g_GmuStackMin,0,0);
    return value==0x7FFFFFFF ? 0xFFFFFFFFUL : static_cast<ULONG>(value);
}
static VOID GmuStackSample()
{
    const LONG remaining=static_cast<LONG>(IoGetRemainingStackSize());
    LONG previous=InterlockedCompareExchange(&g_GmuStackMin,0,0);
    while (remaining<previous)
    {
        const LONG observed=InterlockedCompareExchange(&g_GmuStackMin,remaining,previous);
        if (observed==previous) { break; }
        previous=observed;
    }
}
static const WCHAR* g_GmuStepName=L"EpiGpuProbeStep"; // P-1 switches this to GpuSessionStep after the handover
static NTSTATUS GmuStep(HANDLE Params, ULONG Step)
{
    GmuStackSample();
    NTSTATUS st=EpiSetDword(Params,g_GmuStepName,Step);
    return NT_SUCCESS(st) ? ZwFlushKey(Params) : st;
}
// Unlike setup, mandatory RAM restore/unmap/free must continue if logging fails.
static VOID GmuCleanupStep(HANDLE Params,ULONG Step,NTSTATUS* Status,ULONG* Reason)
{
    const NTSTATUS logged=GmuStep(Params,Step);
    if (NT_SUCCESS(*Status) && !NT_SUCCESS(logged)) { *Status=logged; *Reason=6; }
}
static NTSTATUS GmuG1Copy(GMU_TEST* S,HANDLE Params,const UCHAR* Sqe,GMU_G1_TRACE* T)
{
    const NTSTATUS st=GmuStep(Params,0xC01); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* r=GmuFind(S,GmuG1Iova[0],GmuG1Size[0]);
    if (r==NULL || r->Va==NULL) { return STATUS_INVALID_DEVICE_STATE; }
    RtlCopyMemory(r->Va,Sqe+4,EPI_GMU_SQE_CODE_SIZE);
    KeMemoryBarrier();
    T->SqeBytes=EPI_GMU_SQE_CODE_SIZE;
    RtlCopyMemory(&T->SqeFirst,r->Va,4);
    RtlCopyMemory(&T->SqeLast,static_cast<const UCHAR*>(r->Va)+EPI_GMU_SQE_CODE_SIZE-4,4);
    return STATUS_SUCCESS;
}
static NTSTATUS GmuWrite(GMU_TEST* S, HANDLE Params, ULONG Dword, ULONG Value, ULONG Step,
                         ULONG CmpMask = 0xFFFFFFFFUL, ULONG* Readback = NULL)
{
    NTSTATUS st=GmuStep(Params,Step); if (!NT_SUCCESS(st)) { return st; }
    WRITE_REGISTER_ULONG(GmuReg(S,Dword),Value);
    const ULONG readback=READ_REGISTER_ULONG(GmuReg(S,Dword));
    if (Readback != NULL) { *Readback=readback; }
    return (readback & CmpMask) == (Value & CmpMask) ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
}
#include "gmu/bus.inc"
#include "gmu/clocks.inc"
static VOID GmuText(PWCHAR Text, SIZE_T Cch, PCWSTR Name, ULONG Value)
{
    WCHAR line[72];
    RtlStringCchPrintfW(line,RTL_NUMBER_OF(line),L"%s=%08X; ",Name,Value);
    RtlStringCchCatW(Text,Cch,line);
}
static VOID GmuSmmuDisableDiag(EPI_SMMU* Context, HANDLE Diag)
{
    EPI_SMMU_DISABLE_WRITE writes[EPI_SMMU_DISABLE_WRITE_MAX]={};
    ULONG count=0;
    if (NT_SUCCESS(EpiSmmuQueryDisableWrites(Context,writes,EPI_SMMU_DISABLE_WRITE_MAX,&count)))
    { EpiSetValue(Diag,L"GpuSmmuDisableWrites",REG_BINARY,writes,static_cast<ULONG>(count*sizeof(writes[0]))); }
}

#include "gmu/hfi.inc"
#include "gmu/gx_registers.inc"
#include "gmu/gx_init.inc"
#include "gmu/command_processor.inc"
#include "probes/g3_commands.inc"
#include "probes/g4_g5_commands.inc"
#include "probes/z1_zap.inc"
#include "probes/s1_shader.inc"
#include "probes/r1_render.inc"
#include "probes/d1_draw.inc"
#include "probes/v1_vertices.inc"
#include "probes/a1_frames.inc"
#include "probes/t1_texture.inc"
#include "probes/w1_ring_wrap.inc"
#include "probes/m1_tiles.inc"
#include "probes/q1_quad.inc"
#include "probes/h1_heap.inc"
#include "probes/b1_pipeline.inc"
#include "runtime/heartbeat.inc"
#include "runtime/present.inc"
#include "runtime/page_tables.inc"
#include "runtime/fences.inc"
#include "runtime/session.inc"
#include "gmu/power.inc"
#include "gmu/firmware_copy.inc"
#include "gmu/boot_traces.inc"
ULONG EpiGmuBootTest(HANDLE Params, HANDLE Diag, volatile ULONG* Cc, const UCHAR* Fw, ULONG FwLen,
                     PWCHAR Text, SIZE_T TextCch, BOOLEAN* KeepCx, BOOLEAN StartHfi, BOOLEAN VoteGx, BOOLEAN FastClock,
                     BOOLEAN GxOn, BOOLEAN GxReg, BOOLEAN ClearHalt, BOOLEAN Secvid, BOOLEAN AddrMode, BOOLEAN Hwcg,
                     BOOLEAN GxCfg, BOOLEAN StageE, BOOLEAN StageF, BOOLEAN G1, const UCHAR* Sqe, ULONG SqeLen,
                     BOOLEAN G2, BOOLEAN G3, BOOLEAN G3b, BOOLEAN G3c, BOOLEAN G4, BOOLEAN G5, BOOLEAN G5b,
                     BOOLEAN Z1,const UCHAR* Zap,ULONG ZapLen,BOOLEAN S1,BOOLEAN R1,BOOLEAN D1,const ULONG* Disp,BOOLEAN V1,BOOLEAN A1,BOOLEAN T1,BOOLEAN W1,BOOLEAN M1,BOOLEAN Q1,BOOLEAN H1,BOOLEAN B1,BOOLEAN P1,BOOLEAN P2,BOOLEAN W2b,BOOLEAN W3a,BOOLEAN W3b0,BOOLEAN W3b1,BOOLEAN W3b2,BOOLEAN W3cFill,BOOLEAN W3cCopy,BOOLEAN Endpoints,ULONG HandoffAfter,BOOLEAN W4a,ULONGLONG VidMemPa,SIZE_T VidMemSize,BOOLEAN W5Ib,BOOLEAN AllowWarm,BOOLEAN OffscreenDiag)
{
    PAGED_CODE();
    if (KeepCx == NULL) { return EPI_GMU_E_PRECOND; }
    *KeepCx=FALSE;
    if (g_KeptGmu != NULL) { *KeepCx=TRUE; return EPI_GMU_E_TEARDOWN; }
    if (P2 && !P1) { return EPI_GMU_E_PRECOND; }
    if (W2b && !P2) { return EPI_GMU_E_PRECOND; }
    if ((W3cFill && !W3b2) || (W3cCopy && !W3cFill) || (Endpoints && !W3cCopy) || (HandoffAfter && (!W3cCopy || Endpoints || (HandoffAfter!=8 && HandoffAfter!=18))) || (W4a && (!W3cCopy || HandoffAfter || VidMemPa==0 || VidMemSize==0)) || (W5Ib && (!W3cCopy || HandoffAfter))) { return EPI_GMU_E_PRECOND; }
    if (W3b2 && !W3b1) { return EPI_GMU_E_PRECOND; }
    if (W3b1 && !W3b0) { return EPI_GMU_E_PRECOND; }
    if (W3b0 && !W3a) { return EPI_GMU_E_PRECOND; }
    if (W3a && !W2b) { return EPI_GMU_E_PRECOND; }
    if (P1 && !B1) { return EPI_GMU_E_PRECOND; }
    if (B1 && !H1) { return EPI_GMU_E_PRECOND; }
    if (H1 && !Q1) { return EPI_GMU_E_PRECOND; }
    if (Q1 && !M1) { return EPI_GMU_E_PRECOND; }
    if (M1 && !W1) { return EPI_GMU_E_PRECOND; }
    if (W1 && !T1) { return EPI_GMU_E_PRECOND; }
    if (T1 && !A1) { return EPI_GMU_E_PRECOND; }
    if (A1 && !V1) { return EPI_GMU_E_PRECOND; }
    if (V1 && !D1) { return EPI_GMU_E_PRECOND; }
    if (D1 && (!R1 || !EpiGmuD1DisplayMatches(Disp))) { return EPI_GMU_E_PRECOND; }
    if (VoteGx && !StartHfi) { return EPI_GMU_E_PRECOND; }
    if (FastClock && (!VoteGx || !StartHfi)) { return EPI_GMU_E_PRECOND; }
    if (GxOn && (!FastClock || !VoteGx || !StartHfi)) { return EPI_GMU_E_PRECOND; }
    if (GxReg && !GxOn) { return EPI_GMU_E_PRECOND; }
    if (ClearHalt && !GxReg) { return EPI_GMU_E_PRECOND; }
    if (Secvid && !ClearHalt) { return EPI_GMU_E_PRECOND; }
    if (AddrMode && !Secvid) { return EPI_GMU_E_PRECOND; }
    if (Hwcg && !AddrMode) { return EPI_GMU_E_PRECOND; }
    if (GxCfg && !Hwcg) { return EPI_GMU_E_PRECOND; }
    if (StageE && !GxCfg) { return EPI_GMU_E_PRECOND; }
    if (StageF && !StageE) { return EPI_GMU_E_PRECOND; }
    if (G1 && !StageF) { return EPI_GMU_E_PRECOND; }
    if (G2 && !G1) { return EPI_GMU_E_PRECOND; }
    if (G3 && !G2) { return EPI_GMU_E_PRECOND; }
    if (G3b && !G3) { return EPI_GMU_E_PRECOND; }
    if (G3c && !G3b) { return EPI_GMU_E_PRECOND; }
    if (G4 && !G3c) { return EPI_GMU_E_PRECOND; }
    if (G5 && !G4) { return EPI_GMU_E_PRECOND; }
    if (G5b && !G5) { return EPI_GMU_E_PRECOND; }
    if (Z1 && (!G5b || !EpiZapValidate(Zap,ZapLen))) { return EPI_GMU_E_PRECOND; }
    if (S1 && !Z1) { return EPI_GMU_E_PRECOND; }
    if (R1 && !S1) { return EPI_GMU_E_PRECOND; }
    if (Cc == NULL || Text == NULL || TextCch==0) { return EPI_GMU_E_PRECOND; }
    GMU_BOOT_TRACES* p=static_cast<GMU_BOOT_TRACES*>(ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(GMU_BOOT_TRACES),EPI_GMU_TAG));
    if (p==NULL) { return EPI_GMU_E_NOMEM; }
    g_GmuStepName=L"EpiGpuProbeStep";
    GmuBootTracesInit(p,VoteGx,Disp,W1,W2b);
    const EPI_SOC_PROFILE* soc=EpiDefaultSocProfile();
    for (ULONG i=0;i<RTL_NUMBER_OF(p->setup);++i)
    {
        if (p->setup[i].Reg==R_HFI_SFR_ADDR) { p->setup[i].Value=soc->GmuChipId; }
    }
    EpiSetDword(Diag,L"GpuRsccWarmWake",0);
    EpiSetDword(Diag,L"GpuGmuKeepCx",0);
    EpiSetDword(Diag,L"GpuGmuFaultStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetDword(Diag,L"GpuGmuDisableStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetDword(Diag,L"GpuGmuBadIndex",0xFFFFFFFFUL);
    EpiSetValue(Diag,L"GpuGmuSetup",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuSmmuBadWrite",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuSmmuIdSnapshot",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuSmmuDisableWrites",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuSmmuCbar",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuRsccSetup",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuRsccEntry",REG_BINARY,NULL,0);
    EpiSetDword(Diag,L"GpuGmuRsccBadIndex",0xFFFFFFFFUL);
    EpiSetDword(Diag,L"GpuGmuRsccRestoreBadIndex",0xFFFFFFFFUL);
    EpiSetDword(Diag,L"GpuGmuRsccRestoreStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetDword(Diag,L"GpuGmuHfiStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetDword(Diag,L"GpuGmuHfiCtrlStatus",0xFFFFFFFF);
    EpiSetDword(Diag,L"GpuGmuHfiBwPublished",0);
    EpiSetDword(Diag,L"GpuGmuHfiIdleStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetValue(Diag,L"GpuGmuHfiMessages",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuHfiQueues",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuHfiPower",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuHfiRscc",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuHfiExtra",REG_BINARY,NULL,0);
    EpiSetDword(Diag,L"GpuGmuHfiExtraStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetValue(Diag,L"GpuGmuGbifSetup",REG_BINARY,NULL,0);
    EpiSetDword(Diag,L"GpuGmuGbifStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetDword(Diag,L"GpuGmuGbifRestoreStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetDword(Diag,L"GpuGmuGbifBadIndex",0xFFFFFFFF);
    EpiSetDword(Diag,L"GpuGmuGbifRestoreBadIndex",0xFFFFFFFF);
    EpiSetDword(Diag,L"GpuGmuClockStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetDword(Diag,L"GpuGmuClockRestoreStatus",static_cast<ULONG>(STATUS_NOT_FOUND));
    EpiSetValue(Diag,L"GpuGmuClockGcc",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuClockRcgs",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuClockBranches",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuGx",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuGxReg",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuGxHalt",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuGxInit",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuGxHwcg",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuGxCfg",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuGxStageE",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuGxStageF",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuG1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuG2",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuG3",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuG3b",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuG3c",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuG4",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuG5",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuG5b",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuZ1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuZ1Pas",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuS1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuR1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuD1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuV1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuA1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuA1Timing",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuWddmBlit",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuT1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuW1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuM1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuQ1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuH1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuGmuB1",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuSession",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuPresent",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuWddmScanout",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuWddmRender",REG_BINARY,NULL,0);
    EpiSetValue(Diag,L"GpuSmmuGpuStreams",REG_BINARY,NULL,0);
    GMU_TEST* s=static_cast<GMU_TEST*>(ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(GMU_TEST),EPI_GMU_TAG));
    if (s==NULL) { ExFreePoolWithTag(p,EPI_GMU_TAG); return EPI_GMU_E_NOMEM; }
    s->AllowWarm=AllowWarm;
    s->OffscreenDiag=OffscreenDiag;
    s->W3c.Ops=(W3cFill ? EPI_W3C_OP_FILL : 0UL)|(W3cCopy ? EPI_W3C_OP_COPY : 0UL) |
               (Endpoints ? EPI_W3C_ENDPOINTS : 0UL);
    s->W3c.HandoffAfter=HandoffAfter;
    s->W3c.Trace.Version=1; s->W3c.Trace.Bytes=sizeof(s->W3c.Trace);
    s->W4a.Enabled=W4a;
    s->W4a.Trace.Version=1; s->W4a.Trace.Bytes=sizeof(s->W4a.Trace);
    s->W4a.Trace.LastStatus=STATUS_NOT_FOUND;
    s->W5.Enabled=W5Ib;
    s->W5.Trace.Version=1; s->W5.Trace.Bytes=sizeof(s->W5.Trace);
    s->W5.Trace.LastStatus=STATUS_NOT_FOUND;
    s->W3b2=W3b2; s->Pipe.T.Version=2; s->Pipe.T.Bytes=sizeof(s->Pipe.T);
    s->W3b1=W3b1; s->W3Irq.Version=1; s->W3Irq.Bytes=sizeof(s->W3Irq);
    s->W3b0=W3b0; s->Irq.Version=1; s->Irq.Bytes=sizeof(s->Irq);
    s->Irq.ArmStatus=s->Irq.DisarmStatus=s->Irq.TrialStatus=STATUS_NOT_FOUND;
    if (W3a) { s->W3=&p->w3; GmuW3Diag(Diag,s->W3); }
    for (ULONG i=0;i<RTL_NUMBER_OF(s->SmmuCbar);++i)
    {
        s->SmmuCbar[i][0]=i; s->SmmuCbar[i][1]=static_cast<ULONG>(STATUS_NOT_FOUND);
        s->SmmuCbar[i][2]=0xFFFFFFFF;
    }
    ULONG result=EPI_GMU_OK, configured=0, rsccConfigured=0;
    NTSTATUS st=STATUS_SUCCESS;
    BOOLEAN detached=FALSE;
    BOOLEAN smmuAttempted=FALSE, released=FALSE, rsccSaved=FALSE, rpmhStopIssued=FALSE, needRsccWake=FALSE;
    const ULONGLONG gpuBase=soc->GpuBase;
    const ULONGLONG bases[]={gpuBase+0x1F400ULL*4,gpuBase+0x1F800ULL*4,gpuBase+0x23800ULL*4,
                             gpuBase+0x1B400ULL*4,gpuBase+0x1C400ULL*4,gpuBase+soc->RsccOffset};
    if (!GmuPlan(s,Fw,FwLen)) { result=EPI_GMU_E_FW; goto cleanup; }
    if (G1)
    {
        st=GmuStep(Params,0xC00);
        if (NT_SUCCESS(st)) { st=GmuG1Plan(s,Sqe,SqeLen); }
        if (!NT_SUCCESS(st)) { p->g1.MemoryStatus=st; result=EPI_GMU_E_GPU_MEMORY; goto cleanup; }
    }
    if (H1 && !GmuH1Plan(s)) { result=EPI_GMU_E_GPU_MEMORY; st=STATUS_INSUFFICIENT_RESOURCES; goto cleanup; }
    if (P2 && !GmuP2Plan(s)) { result=EPI_GMU_E_GPU_MEMORY; st=STATUS_INSUFFICIENT_RESOURCES; goto cleanup; }
    if (D1 && !GmuD1Plan(s,OffscreenDiag)) { result=EPI_GMU_E_GPU_MEMORY; st=STATUS_INSUFFICIENT_RESOURCES; goto cleanup; }
    if (W3a && !GmuW3Plan(s)) { result=EPI_GMU_E_GPU_MEMORY; st=STATUS_INSUFFICIENT_RESOURCES; goto cleanup; }
    if (W4a && !GmuW4aPlan(s,VidMemPa,VidMemSize)) { result=EPI_GMU_E_GPU_MEMORY; st=STATUS_INSUFFICIENT_RESOURCES; goto cleanup; }
    // Confirm the CX window before accessing any GMU register.
    {
        const ULONG branchOffsets[]={0x1078,0x109C,0x1098,0x1204,0x5000};
        if (!(READ_REGISTER_ULONG(Cc+0x106C/4)&0x80000000UL) ||
            (READ_REGISTER_ULONG(Cc+0x100C/4)&0x80000001UL)!=1) { result=EPI_GMU_E_PRECOND; goto cleanup; }
        for (ULONG i=0;i<RTL_NUMBER_OF(branchOffsets);++i)
        { if (READ_REGISTER_ULONG(Cc+branchOffsets[i]/4)&0x80000000UL) { result=EPI_GMU_E_PRECOND; goto cleanup; } }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(bases);++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=bases[i];
        s->Maps[i]=MmMapIoSpaceEx(pa,GmuMapLength(i),PAGE_READWRITE|PAGE_NOCACHE);
        if (s->Maps[i]==NULL) { result=EPI_GMU_E_NOMEM; goto cleanup; }
    }
    if (READ_REGISTER_ULONG(GmuReg(s,R_CM3_SYSRESET))!=1)
    { result=EPI_GMU_E_TEARDOWN; goto keep; } // never collapse a pre-existing running GMU
    if ((READ_REGISTER_ULONG(GmuReg(s,0x1F8D0))&0xC0)!=0xC0)
    { result=EPI_GMU_E_PRECOND; goto cleanup; }
    if (VoteGx)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=gpuBase+0xF000ULL;
        s->Maps[6]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        pa.QuadPart=EPI_GMU_GCC_VOTE_PHYS;
        s->Maps[7]=MmMapIoSpaceEx(pa,PAGE_SIZE,(FastClock ? PAGE_READWRITE : PAGE_READONLY)|PAGE_NOCACHE);
        if (s->Maps[6]==NULL || s->Maps[7]==NULL) { result=EPI_GMU_E_NOMEM; goto cleanup; }
    }
    for (ULONG i=0;i<s->Count;++i)
    {
        GMU_REGION* r=&s->Regions[i];
        if (r->External) { continue; }
        PHYSICAL_ADDRESS low,high,boundary; low.QuadPart=0; high.QuadPart=(1ULL<<36)-1; boundary.QuadPart=0;
        r->Va=MmAllocateContiguousMemorySpecifyCache(r->Size,low,high,boundary,MmNonCached);
        if (r->Va==NULL)
        { st=STATUS_INSUFFICIENT_RESOURCES; if (G1) { p->g1.MemoryStatus=st; } result=EPI_GMU_E_NOMEM; goto cleanup; }
        r->Pa=MmGetPhysicalAddress(r->Va); RtlZeroMemory(r->Va,r->Size);
    }
    if (G1)
    {
        st=GmuG1Copy(s,Params,Sqe,&p->g1);
        if (!NT_SUCCESS(st)) { p->g1.MemoryStatus=st; result=EPI_GMU_E_GPU_MEMORY; goto cleanup; }
    }
    st=EpiSmmuCreate(Params,&s->Smmu);
    if (!NT_SUCCESS(st)) { if (G1) { p->g1.MemoryStatus=st; } result=EPI_GMU_E_SMMU_MAP; goto cleanup; }
    if (G1)
    {
        st=W2b ? EpiSmmuConfigureWddm(s->Smmu) : EpiSmmuConfigureGpuStreams(s->Smmu);
        if (!NT_SUCCESS(st)) { p->g1.MemoryStatus=st; result=EPI_GMU_E_SMMU_MAP; goto cleanup; }
    }
    for (ULONG i=0;i<s->Count;++i)
    {
        GMU_REGION* r=&s->Regions[i];
        st=EpiSmmuMap(s->Smmu,r->Iova,r->Pa,r->Size,r->Flags);
        if (!NT_SUCCESS(st)) { if (G1) { p->g1.MemoryStatus=st; } result=EPI_GMU_E_SMMU_MAP; goto cleanup; }
        r->Mapped=TRUE;
    }
    if (G1) { p->g1.MemoryStatus=STATUS_SUCCESS; GmuG1Diag(s,Diag,&p->g1); }
    GmuQueues(s);
    // Snapshot all controls before writing any. IRQ masks remain masked until CX off.
    for (ULONG i=0;i<RTL_NUMBER_OF(p->setup);++i) { p->setup[i].Original=READ_REGISTER_ULONG(GmuReg(s,p->setup[i].Reg)); }
    st=GmuStep(Params,0x680);
    if (!NT_SUCCESS(st)) { result=EPI_GMU_E_RSCC; goto cleanup; }
    {
        const ULONG entry[]={READ_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[5])+0x004),
                             READ_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[5])+0x101),
                             READ_REGISTER_ULONG(GmuReg(s,0x23B07)),READ_REGISTER_ULONG(GmuReg(s,0x23B08))};
        EpiSetValue(Diag,L"GpuGmuRsccEntry",REG_BINARY,entry,sizeof(entry));
        if ((entry[0]&(1UL<<16)) || entry[1]!=0 || entry[2]!=0 || entry[3]!=0)
        {
            // W-7a: an earlier GmuGxRpmhStop in the same boot leaves RSCC in PDC sleep
            // (STATUS0 bit16=1, SEQ_BUSY=0 or 1, REQ=0, ACK=0 or bit0).
            // Defer a6xx_rpmh_start until after p->rscc (microcode + PDC_ENABLE) and p->setup (RPMH_CTRL=0xF11).
            if (AllowWarm && (entry[0]&(1UL<<16))!=0 && entry[1]<=1 && entry[2]==0 && (entry[3]&~1UL)==0)
            {
                needRsccWake=TRUE;
            }
            else
            { st=STATUS_INVALID_DEVICE_STATE; result=EPI_GMU_E_PRECOND; goto cleanup; }
        }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->rscc);++i)
    { p->rscc[i].Original=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[5])+p->rscc[i].Dword); }
    rsccSaved=TRUE;
    for (ULONG i=0;i<RTL_NUMBER_OF(p->rscc);++i)
    {
        st=GmuStep(Params,0x690+i);
        if (NT_SUCCESS(st))
        {
            rsccConfigured=i+1;
            WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[5])+p->rscc[i].Dword,p->rscc[i].Value);
            p->rscc[i].Readback=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[5])+p->rscc[i].Dword);
            const ULONG cmpMask=p->rscc[i].Dword==0x004 ? 0x01000000UL : 0xFFFFFFFFUL;
            if ((p->rscc[i].Readback&cmpMask)!=(p->rscc[i].Value&cmpMask)) { st=STATUS_IO_DEVICE_ERROR; }
        }
        if (!NT_SUCCESS(st))
        { EpiSetDword(Diag,L"GpuGmuRsccBadIndex",i); result=EPI_GMU_E_RSCC; goto cleanup; }
    }
    EpiSetValue(Diag,L"GpuGmuRsccSetup",REG_BINARY,p->rscc,sizeof(p->rscc));
    for (ULONG i=0;i<RTL_NUMBER_OF(p->setup);++i)
    {
        configured=i+1;
        st=GmuWrite(s,Params,p->setup[i].Reg,p->setup[i].Value,0x600+i,p->setup[i].CmpMask,&p->setup[i].Readback);
        if (!NT_SUCCESS(st))
        {
            EpiSetDword(Diag,L"GpuGmuBadIndex",i);
            EpiSetValue(Diag,L"GpuGmuSetup",REG_BINARY,p->setup,sizeof(p->setup));
            result=EPI_GMU_E_TCM; goto cleanup;
        }
        if (VoteGx && p->setup[i].Reg==R_PWR_COL_CP_MSG)
        {
            // Log address is configured; apply CX-side GBIF before the remaining power controls.
            st=GmuGbifSetup(s,Params,Cc,&p->gbif); p->gbif.Status=st;
            GmuGbifDiag(Diag,&p->gbif);
            if (!NT_SUCCESS(st))
            {
                EpiSetValue(Diag,L"GpuGmuSetup",REG_BINARY,p->setup,sizeof(p->setup));
                result=EPI_GMU_E_GBIF; goto cleanup;
            }
        }
    }
    EpiSetValue(Diag,L"GpuGmuSetup",REG_BINARY,p->setup,sizeof(p->setup));
    if (needRsccWake)
    {
        st=GmuGxRpmhStart(s,Params,Diag);
        if (!NT_SUCCESS(st)) { result=EPI_GMU_E_RSCC; goto cleanup; }
    }
    if (!GmuCopy(s,Params,Fw,FwLen))
    {
        EpiSetDword(Diag,L"GpuGmuBadIndex",0xFF);
        st=STATUS_IO_DEVICE_ERROR; result=EPI_GMU_E_TCM; goto cleanup;
    }
    GmuText(Text,TextCch,L"gmu_fw_ver",READ_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[4])+EPI_GMU_VER_DTCM_OFF/4));
    if (FastClock)
    {
        st=GmuClockSetup(s,Params,Cc,&p->clocks); p->clocks.Status=st; GmuClockDiag(Diag,&p->clocks);
        if (!NT_SUCCESS(st)) { result=EPI_GMU_E_CLOCK; goto cleanup; }
    }
    smmuAttempted=TRUE;
    st=EpiSmmuEnable(s->Smmu,Cc,static_cast<volatile ULONG*>(s->Maps[1]));
    {
        EPI_SMMU_ID_SNAPSHOT idSnap={};
        if (NT_SUCCESS(EpiSmmuQueryIdSnapshot(s->Smmu,&idSnap)))
        { EpiSetValue(Diag,L"GpuSmmuIdSnapshot",REG_BINARY,&idSnap,sizeof(idSnap)); }
        EPI_PRR_STATUS prr={};
        if (NT_SUCCESS(st) && NT_SUCCESS(EpiSmmuQueryPrr(s->Smmu,&prr)))
        {
            EpiSetDword(Diag,L"GpuPrrSupported",prr.Supported);
            EpiSetDword(Diag,L"GpuPrrTzLocked",prr.TzLocked);
            EpiSetDword(Diag,L"GpuPrrFailStage",prr.FailStage);
            EpiSetDword(Diag,L"GpuPrrRawLaddr",prr.RawLaddr);
            EpiSetDword(Diag,L"GpuPrrRawUaddr",prr.RawUaddr);
            EpiSetDword(Diag,L"GpuPrrRawActlr",prr.RawActlr);
            EpiSetDword(Diag,L"GpuPrrRbLaddr",prr.ReadbackLaddr);
            EpiSetDword(Diag,L"GpuPrrRbUaddr",prr.ReadbackUaddr);
            EpiSetDword(Diag,L"GpuPrrRbActlr",prr.ReadbackActlr);
        }
    }
    if (!NT_SUCCESS(st))
    {
        // GpuSmmuBadWrite: four little-endian ULONGs {Step, Offset (bytes), Value, Readback}.
        // Keep the Enable status in st even when the failure was not a write mismatch.
        ULONG badWrite[4]={};
        if (NT_SUCCESS(EpiSmmuQueryLastError(s->Smmu,&badWrite[0],&badWrite[1],&badWrite[2],&badWrite[3])))
        { EpiSetValue(Diag,L"GpuSmmuBadWrite",REG_BINARY,badWrite,sizeof(badWrite)); }
        GmuSmmuDisableDiag(s->Smmu,Diag); // Enable may have attempted an internal rollback
        result=EPI_GMU_E_SMMU_ENABLE; goto cleanup;
    }
    // No release unless SMMU and all buffers are ready; clear stale init result first.
    st=GmuStep(Params,0x620);
    if (!NT_SUCCESS(st)) { result=EPI_GMU_E_PRECOND; goto cleanup; }
    WRITE_REGISTER_ULONG(GmuReg(s,R_CM3_SYSRESET),1);
    st=GmuWrite(s,Params,R_PWR_COL_CP_RESP,0,0x621);
    if (!NT_SUCCESS(st)) { result=EPI_GMU_E_PRECOND; goto cleanup; }
    st=GmuStep(Params,0x622);
    if (!NT_SUCCESS(st)) { result=EPI_GMU_E_PRECOND; goto cleanup; }
    released=TRUE; KeMemoryBarrier(); WRITE_REGISTER_ULONG(GmuReg(s,R_CM3_SYSRESET),0);
    result=EPI_GMU_E_TIMEOUT;
    for (ULONG i=0;i<EPI_GMU_POLL_LOOPS;++i)
    {
        if ((READ_REGISTER_ULONG(GmuReg(s,R_CM3_FW_INIT_RESULT))&V_FW_INIT_MASK)==V_FW_INIT_DONE)
        { result=EPI_GMU_OK; break; }
        KeStallExecutionProcessor(100);
    }
    if (result==EPI_GMU_E_TIMEOUT) { st=STATUS_IO_TIMEOUT; }
    if (result==EPI_GMU_OK)
    {
        st=GmuHfiTables(s,Params,Cc,&p->hfi,StartHfi,VoteGx); p->hfi.Status=st;
        if (!NT_SUCCESS(st)) { result=EPI_GMU_E_HFI; }
        else if (GxOn)
        {
            const NTSTATUS oob=GmuGxOob(s,Params,Cc,&p->gx,GxReg ? &p->gxReg : NULL,
                                        ClearHalt ? &p->gxHalt : NULL,Secvid ? &p->gxInit : NULL,AddrMode,Hwcg ? &p->gxHwcg : NULL,
                                        GxCfg ? &p->gxCfg : NULL,StageE ? &p->gxStageE : NULL,StageF ? &p->gxStageF : NULL,
                                        G1 ? &p->g1 : NULL,G2 ? &p->g2 : NULL,G3 ? &p->g3 : NULL,G3b ? &p->g3b : NULL,
                                        G3c ? &p->g3c : NULL,G4 ? &p->g4 : NULL,G5 ? &p->g5 : NULL,G5b ? &p->g5b : NULL,
                                        Z1 ? &p->z1 : NULL,Diag,Zap,ZapLen,S1 ? &p->s1 : NULL,R1 ? &p->r1 : NULL,D1 ? &p->d1 : NULL,V1 ? &p->v1 : NULL,A1 ? &p->a1 : NULL,T1 ? &p->t1 : NULL,W1 ? &p->w1 : NULL,M1 ? &p->m1 : NULL,Q1 ? &p->q1 : NULL,H1 ? &p->h1 : NULL,H1 ? &p->h1Work : NULL,B1 ? &p->b1 : NULL,P1 ? &p->p1 : NULL,P2 ? &p->p2 : NULL);
            if (s->IrqKeep) { result=EPI_GMU_E_TEARDOWN; st=STATUS_IO_DEVICE_ERROR; goto keep; }
            NTSTATUS slumber=STATUS_NOT_FOUND;
            if (p->gx.Attempted)
            {
                slumber=GmuGxSlumber(s,Params,Cc,&p->gx,&p->hfi);
                if (!NT_SUCCESS(slumber)) { p->hfi.Status=slumber; }
            }
            if (!NT_SUCCESS(oob) || (p->gx.Attempted && !NT_SUCCESS(slumber)) || !NT_SUCCESS(p->gx.BreadcrumbStatus) ||
                (ClearHalt && !NT_SUCCESS(p->gxHalt.Status)) || (Secvid && !NT_SUCCESS(p->gxInit.Status)) ||
                (Hwcg && !NT_SUCCESS(p->gxHwcg.Status)) || (GxCfg && !NT_SUCCESS(p->gxCfg.Status)) ||
                (StageE && !NT_SUCCESS(p->gxStageE.Status)) || (StageF && !NT_SUCCESS(p->gxStageF.Status)) ||
                (G1 && !NT_SUCCESS(p->g1.RegisterStatus)))
            {
                result=EPI_GMU_E_GX;
                st=!NT_SUCCESS(oob) ? oob : (!NT_SUCCESS(slumber) ? slumber :
                   (!NT_SUCCESS(p->gx.BreadcrumbStatus) ? p->gx.BreadcrumbStatus :
                    (ClearHalt && !NT_SUCCESS(p->gxHalt.Status) ? p->gxHalt.Status :
                     (Secvid && !NT_SUCCESS(p->gxInit.Status) ? p->gxInit.Status :
                      (Hwcg && !NT_SUCCESS(p->gxHwcg.Status) ? p->gxHwcg.Status :
                       (GxCfg && !NT_SUCCESS(p->gxCfg.Status) ? p->gxCfg.Status :
                        (StageE && !NT_SUCCESS(p->gxStageE.Status) ? p->gxStageE.Status :
                         (StageF && !NT_SUCCESS(p->gxStageF.Status) ? p->gxStageF.Status : p->g1.RegisterStatus))))))));
            }
            if (result==EPI_GMU_OK && G2 && !NT_SUCCESS(p->g2.Status))
            { result=EPI_GMU_E_CP; st=p->g2.Status; }
            if (result==EPI_GMU_OK && G3 && !NT_SUCCESS(p->g3.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->g3.Cp.Status; }
            if (result==EPI_GMU_OK && G3b && !NT_SUCCESS(p->g3b.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->g3b.Cp.Status; }
            if (result==EPI_GMU_OK && G3c && !NT_SUCCESS(p->g3c.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->g3c.Cp.Status; }
            if (result==EPI_GMU_OK && G4 && !NT_SUCCESS(p->g4.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->g4.Cp.Status; }
            if (result==EPI_GMU_OK && G5 && !NT_SUCCESS(p->g5.Cp.Status) && !(G5b && GmuG5bCanFollow(&p->g5)))
            { result=EPI_GMU_E_CP; st=p->g5.Cp.Status; }
            if (result==EPI_GMU_OK && G5b && !NT_SUCCESS(p->g5b.Draw.Cp.Status) && !(Z1 && GmuZ1CanFollow(&p->g5b)))
            { result=EPI_GMU_E_CP; st=p->g5b.Draw.Cp.Status; }
            if (result==EPI_GMU_OK && Z1 && !NT_SUCCESS(p->z1.Gpu.Draw.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->z1.Gpu.Draw.Cp.Status; }
            if (result==EPI_GMU_OK && S1 && !NT_SUCCESS(p->s1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->s1.Cp.Status; }
            if (result==EPI_GMU_OK && R1 && !NT_SUCCESS(p->r1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->r1.Cp.Status; }
            if (result==EPI_GMU_OK && D1 && !NT_SUCCESS(p->d1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->d1.Cp.Status; }
            if (result==EPI_GMU_OK && V1 && !NT_SUCCESS(p->v1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->v1.Cp.Status; }
            if (result==EPI_GMU_OK && A1 && !NT_SUCCESS(p->a1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->a1.Cp.Status; }
            if (result==EPI_GMU_OK && T1 && !NT_SUCCESS(p->t1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->t1.Cp.Status; }
            if (result==EPI_GMU_OK && W1 && !NT_SUCCESS(p->w1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->w1.Cp.Status; }
            if (result==EPI_GMU_OK && M1 && !NT_SUCCESS(p->m1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->m1.Cp.Status; }
            if (result==EPI_GMU_OK && Q1 && !NT_SUCCESS(p->q1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->q1.Cp.Status; }
            if (result==EPI_GMU_OK && H1 && !NT_SUCCESS(p->h1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->h1.Cp.Status; }
            if (result==EPI_GMU_OK && B1 && !NT_SUCCESS(p->b1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->b1.Cp.Status; }
            if (result==EPI_GMU_OK && P1 && !NT_SUCCESS(p->p1.Cp.Status))
            { result=EPI_GMU_E_CP; st=p->p1.Cp.Status; }
        }
        GmuHfiPower(s,Params,Cc,&p->hfi,1);
        GmuText(Text,TextCch,L"gmu_hfi_status",static_cast<ULONG>(p->hfi.Status));
    }
    {
        const ULONG regs[]={R_CM3_FW_INIT_RESULT,R_CM3_FW_BUSY,R_GMU2HOST_INTR_INFO,R_AO_HOST_INTR,R_GENERAL_0,R_GENERAL_1};
        ULONG values[RTL_NUMBER_OF(regs)]={};
        for (ULONG i=0;i<RTL_NUMBER_OF(regs);++i) { values[i]=READ_REGISTER_ULONG(GmuReg(s,regs[i])); }
        EpiSetValue(Diag,L"GpuGmuRegs",REG_BINARY,values,sizeof(values));
        GmuText(Text,TextCch,L"gmu_fw_init",values[0]);
        ULONG fsr=0,syn=0; ULONGLONG faultAddress=0;
        NTSTATUS fault=EpiSmmuQueryFault(s->Smmu,&fsr,&faultAddress,&syn);
        EpiSetDword(Diag,L"GpuGmuFaultStatus",static_cast<ULONG>(fault));
        const ULONGLONG faults[]={fsr,faultAddress,syn};
        EpiSetValue(Diag,L"GpuGmuFault",REG_BINARY,faults,sizeof(faults));
        GMU_REGION* log=GmuFind(s,EPI_GMU_LOG_IOVA,EPI_GMU_LOG_SIZE);
        EpiSetValue(Diag,L"GpuGmuLog",REG_BINARY,log->Va,EPI_GMU_LOG_DUMP);
    }
cleanup:
    if (G3c) { EpiSetValue(Diag,L"GpuGmuG3c",REG_BINARY,&p->g3c,sizeof(p->g3c)); }
    if (G4) { EpiSetValue(Diag,L"GpuGmuG4",REG_BINARY,&p->g4,sizeof(p->g4)); }
    if (G5) { EpiSetValue(Diag,L"GpuGmuG5",REG_BINARY,&p->g5,sizeof(p->g5)); }
    if (G5b) { EpiSetValue(Diag,L"GpuGmuG5b",REG_BINARY,&p->g5b,sizeof(p->g5b)); }
    if (Z1) { EpiSetValue(Diag,L"GpuGmuZ1",REG_BINARY,&p->z1,sizeof(p->z1)); }
    if (S1) { EpiSetValue(Diag,L"GpuGmuS1",REG_BINARY,&p->s1,sizeof(p->s1)); }
    if (R1) { EpiSetValue(Diag,L"GpuGmuR1",REG_BINARY,&p->r1,sizeof(p->r1)); }
    if (D1) { EpiSetValue(Diag,L"GpuGmuD1",REG_BINARY,&p->d1,sizeof(p->d1)); }
    if (V1) { EpiSetValue(Diag,L"GpuGmuV1",REG_BINARY,&p->v1,sizeof(p->v1)); }
    if (A1) { EpiSetValue(Diag,L"GpuGmuA1",REG_BINARY,&p->a1,sizeof(p->a1)); }
    if (T1) { EpiSetValue(Diag,L"GpuGmuT1",REG_BINARY,&p->t1,sizeof(p->t1)); }
    if (W1) { EpiSetValue(Diag,L"GpuGmuW1",REG_BINARY,&p->w1,sizeof(p->w1)); }
    if (M1) { EpiSetValue(Diag,L"GpuGmuM1",REG_BINARY,&p->m1,sizeof(p->m1)); }
    if (Q1) { EpiSetValue(Diag,L"GpuGmuQ1",REG_BINARY,&p->q1,sizeof(p->q1)); }
    if (H1) { EpiSetValue(Diag,L"GpuGmuH1",REG_BINARY,&p->h1,sizeof(p->h1)); }
    if (B1) { EpiSetValue(Diag,L"GpuGmuB1",REG_BINARY,&p->b1,sizeof(p->b1)); }
    if (G3b) { EpiSetValue(Diag,L"GpuGmuG3b",REG_BINARY,&p->g3b,sizeof(p->g3b)); }
    if (G3) { EpiSetValue(Diag,L"GpuGmuG3",REG_BINARY,&p->g3,sizeof(p->g3)); }
    if (G2) { EpiSetValue(Diag,L"GpuGmuG2",REG_BINARY,&p->g2,sizeof(p->g2)); }
    if (G1) { GmuG1Diag(s,Diag,&p->g1); }
    if (StageF) { EpiSetValue(Diag,L"GpuGmuGxStageF",REG_BINARY,&p->gxStageF,sizeof(p->gxStageF)); }
    if (StageE) { EpiSetValue(Diag,L"GpuGmuGxStageE",REG_BINARY,&p->gxStageE,sizeof(p->gxStageE)); }
    if (GxCfg) { EpiSetValue(Diag,L"GpuGmuGxCfg",REG_BINARY,&p->gxCfg,sizeof(p->gxCfg)); }
    if (Hwcg) { EpiSetValue(Diag,L"GpuGmuGxHwcg",REG_BINARY,&p->gxHwcg,sizeof(p->gxHwcg)); }
    EpiSetDword(Diag,L"GpuGmuNtStatus",static_cast<ULONG>(st));
    if (Secvid) { EpiSetValue(Diag,L"GpuGmuGxInit",REG_BINARY,&p->gxInit,sizeof(p->gxInit)); }
    if (GxReg) { EpiSetValue(Diag,L"GpuGmuGxReg",REG_BINARY,&p->gxReg,sizeof(p->gxReg)); }
    if (ClearHalt) { EpiSetValue(Diag,L"GpuGmuGxHalt",REG_BINARY,&p->gxHalt,sizeof(p->gxHalt)); }
    if (GxOn)
    {
        EpiSetValue(Diag,L"GpuGmuGx",REG_BINARY,&p->gx,sizeof(p->gx));
        EpiSetValue(Diag,L"GpuSmmuCbar",REG_BINARY,s->SmmuCbar,sizeof(s->SmmuCbar));
    }
    if (p->clocks.Attempted) { GmuClockDiag(Diag,&p->clocks); }
    if (p->gbif.Attempted) { GmuGbifDiag(Diag,&p->gbif); }
    if (p->hfi.Attempted) { GmuHfiDiag(Diag,&p->hfi); }
    if (rsccSaved) { EpiSetValue(Diag,L"GpuGmuRsccSetup",REG_BINARY,p->rscc,sizeof(p->rscc)); }
    if (released)
    {
        // Reset/RSCC collapse is unsafe until both GBIF clients and firmware have stopped.
        if (GxOn && p->gx.Attempted && (!NT_SUCCESS(p->gx.HaltStatus) ||
            !NT_SUCCESS(p->gx.SlumberStatus) || !NT_SUCCESS(p->gx.BusyStatus)))
        { result=EPI_GMU_E_TEARDOWN; goto keep; }
        GmuStep(Params,0x630);
        WRITE_REGISTER_ULONG(GmuReg(s,R_CM3_SYSRESET),1);
        const BOOLEAN reset=READ_REGISTER_ULONG(GmuReg(s,R_CM3_SYSRESET))==1;
        if (p->hfi.Attempted)
        { GmuHfiQueues(s,&p->hfi,8); GmuHfiPower(s,Params,Cc,&p->hfi,2); }
        if (!reset) { result=EPI_GMU_E_TEARDOWN; goto keep; }
        KeStallExecutionProcessor(100);
        if (GxOn && p->gx.Attempted)
        { rpmhStopIssued=GmuGxRpmhStop(s,Params,&p->gx); GmuGxSnap(s,Cc,&p->gx,3); }
        if (p->hfi.BwPublished || (GxOn && p->gx.Attempted))
        {
            // Accept confirmed RSCC sleep only after this run actually issued rpmh_stop.
            GmuStep(Params,0x730);
            BOOLEAN idle=FALSE;
            for (ULONG i=0;i<=100;++i)
            {
                if (GmuHfiIdle(s,Cc,rpmhStopIssued)) { idle=TRUE; break; }
                if (i!=100) { KeStallExecutionProcessor(100); }
            }
            GmuHfiPower(s,Params,Cc,&p->hfi,2);
            EpiSetDword(Diag,L"GpuGmuHfiIdleStatus",static_cast<ULONG>(idle ? STATUS_SUCCESS : STATUS_IO_TIMEOUT));
            if (GxOn && p->gx.Attempted)
            { GmuGxStep(Params,0x7F3,&p->gx); GmuGxSnap(s,Cc,&p->gx,4); }
            if (!idle) { result=EPI_GMU_E_TEARDOWN; goto keep; }
            // GmuHfiIdle confirmed GX off in both GDSCR and HM. Only now release CX GBIF.
            if (GxOn && p->gx.Attempted)
            { WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[6])+0x45,0); }
        }
    }
    if (GxOn)
    {
        EpiSetValue(Diag,L"GpuGmuGx",REG_BINARY,&p->gx,sizeof(p->gx));
        EpiSetValue(Diag,L"GpuSmmuCbar",REG_BINARY,s->SmmuCbar,sizeof(s->SmmuCbar));
    }
    if (ClearHalt && p->gx.Attempted)
    {
        // CX-side halt may survive GX collapse. Never proceed to CX teardown while it remains asserted.
        p->gxHalt.CxIdleStatus=GmuGxCxHaltIdle(s,Params,&p->gxHalt);
        EpiSetValue(Diag,L"GpuGmuGxHalt",REG_BINARY,&p->gxHalt,sizeof(p->gxHalt));
        if (!NT_SUCCESS(p->gxHalt.CxIdleStatus)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
    }
    if (smmuAttempted)
    {
        st=EpiSmmuDisable(s->Smmu);
        GmuSmmuDisableDiag(s->Smmu,Diag);
        if (G1) { GmuG1Diag(s,Diag,&p->g1); }
        EpiSetDword(Diag,L"GpuGmuDisableStatus",static_cast<ULONG>(st));
        if (!NT_SUCCESS(st))
        {
            // Preserve the first SMMU mismatch on Disable too; do not replace its failure status in st.
            ULONG badWrite[4]={};
            if (NT_SUCCESS(EpiSmmuQueryLastError(s->Smmu,&badWrite[0],&badWrite[1],&badWrite[2],&badWrite[3])))
            { EpiSetValue(Diag,L"GpuSmmuBadWrite",REG_BINARY,badWrite,sizeof(badWrite)); }
            result=EPI_GMU_E_TEARDOWN; goto keep;
        }
    }
    // The GPU can no longer reach memory through the SMMU: release everything it has borrowed, before anything below can fail
    // and return through keep. Close fence admission before a released worker can submit the next job.
    detached=TRUE;
    if (W3a) { EpiW3Close(); }
    if (W2b) { GmuW2bDetached(s); }
    if (W3a)
    {
        GmuW3cDetached(s,Diag);
        GmuW4aDetached(s,Diag);
        GmuW5Detached(s,Diag);
        p->w3.State=3; GmuW3Diag(Diag,&p->w3,TRUE);
    }
    if (GxCfg && p->gxCfg.CxWritten!=0)
    {
        p->gxCfg.CxRestoreStatus=GmuGxCfgRestore(s,Params,&p->gxCfg,&p->gx);
        EpiSetValue(Diag,L"GpuGmuGxCfg",REG_BINARY,&p->gxCfg,sizeof(p->gxCfg));
        EpiSetValue(Diag,L"GpuGmuGx",REG_BINARY,&p->gx,sizeof(p->gx));
        if (!NT_SUCCESS(p->gxCfg.CxRestoreStatus)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
    }
    if (Hwcg && p->gxHwcg.Count!=0)
    {
        p->gxHwcg.CgcRestoreStatus=GmuGxHwcgRestore(s,Params,&p->gxHwcg);
        EpiSetValue(Diag,L"GpuGmuGxHwcg",REG_BINARY,&p->gxHwcg,sizeof(p->gxHwcg));
        if (!NT_SUCCESS(p->gxHwcg.CgcRestoreStatus)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
    }
    if (p->clocks.Saved && (p->clocks.Changed[0] || p->clocks.Changed[1] || p->clocks.Gcc[6]))
    {
        p->clocks.RestoreStatus=GmuClockRestore(s,Params,Cc,&p->clocks); GmuClockDiag(Diag,&p->clocks);
        if (!NT_SUCCESS(p->clocks.RestoreStatus)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
    }
    // Processor reset and SMMU detached; restore address/config registers before freeing buffers.
    for (ULONG i=configured; i-- > 2;)
    {
        st=GmuWrite(s,Params,p->setup[i].Reg,p->setup[i].Original,0x640+i,p->setup[i].CmpMask);
        if (!NT_SUCCESS(st)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
    }
    if (p->gx.PowerCounterSaved && p->gx.PowerCounterOriginal!=0 && !(GxCfg && (p->gxCfg.CxWritten&4)))
    {
        p->gx.PowerCounterRestoreStatus=GmuWrite(s,Params,0x1F840,p->gx.PowerCounterOriginal,0x7F8);
        EpiSetValue(Diag,L"GpuGmuGx",REG_BINARY,&p->gx,sizeof(p->gx));
        if (!NT_SUCCESS(p->gx.PowerCounterRestoreStatus)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
    }
    if (p->gbif.Written!=0)
    {
        p->gbif.RestoreStatus=GmuGbifRestore(s,Params,&p->gbif); GmuGbifDiag(Diag,&p->gbif);
        if (!NT_SUCCESS(p->gbif.RestoreStatus)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
    }
    // CM3 is reset and SMMU detached; RPMH_CTRL has been restored before RSCC changes.
    if (rsccConfigured!=0)
    {
        NTSTATUS restoreStatus=STATUS_SUCCESS;
        for (ULONG i=rsccConfigured; i-- > 0;)
        {
            // Restore even if breadcrumb persistence fails, and attempt every written target.
            st=GmuStep(Params,0x6B0+i);
            WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[5])+p->rscc[i].Dword,p->rscc[i].Original);
            p->rscc[i].Restored=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(s->Maps[5])+p->rscc[i].Dword);
            // STATUS0 contains live sleep/status bits; compare only the bit24 control we changed.
            // Keep the unmasked readback above in GpuGmuRsccSetup for diagnosis.
            const ULONG cmpMask=p->rscc[i].Dword==0x004 ? 0x01000000UL : 0xFFFFFFFFUL;
            if ((p->rscc[i].Restored&cmpMask)!=(p->rscc[i].Original&cmpMask)) { st=STATUS_IO_DEVICE_ERROR; }
            if (!NT_SUCCESS(st) && NT_SUCCESS(restoreStatus))
            { restoreStatus=st; EpiSetDword(Diag,L"GpuGmuRsccRestoreBadIndex",i); }
        }
        EpiSetValue(Diag,L"GpuGmuRsccSetup",REG_BINARY,p->rscc,sizeof(p->rscc));
        EpiSetDword(Diag,L"GpuGmuRsccRestoreStatus",static_cast<ULONG>(restoreStatus));
        if (!NT_SUCCESS(restoreStatus)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
    }
    if (p->hfi.Attempted) { GmuHfiPower(s,Params,Cc,&p->hfi,3); GmuHfiDiag(Diag,&p->hfi); }
    if (s->Smmu!=NULL)
    {
        for (ULONG i=0;i<s->Count;++i)
        {
            GMU_REGION* r=&s->Regions[i];
            if (r->Mapped)
            {
                st=EpiSmmuUnmap(s->Smmu,r->Iova,r->Size);
                if (!NT_SUCCESS(st)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
            }
        }
        st=EpiSmmuDestroy(s->Smmu);
        if (!NT_SUCCESS(st)) { result=EPI_GMU_E_TEARDOWN; goto keep; }
        s->Smmu=NULL;
    }
    for (ULONG i=0;i<s->Count;++i)
    { if (!s->Regions[i].External && s->Regions[i].Va!=NULL) { MmFreeContiguousMemorySpecifyCache(s->Regions[i].Va,s->Regions[i].Size,MmNonCached); } }
    for (ULONG i=0;i<RTL_NUMBER_OF(s->Maps);++i)
    { if (s->Maps[i]!=NULL) { MmUnmapIoSpace(s->Maps[i],GmuMapLength(i)); } }
    ExFreePoolWithTag(s,EPI_GMU_TAG);
    EpiSetDword(Diag,L"GpuGmuStatus",result); GmuText(Text,TextCch,L"gmu_status",result);
    if (P1) { GmuFinalizeSession(Params,Diag,&p->p1,result,FALSE,P2 ? &p->p2 : NULL); }
    ExFreePoolWithTag(p,EPI_GMU_TAG);
    return result;
keep:
    if (W2b && !detached)
    {
        // Abort stack-backed waits only after blocking fence retirement. Keep owner copies,
        // roots, mappings and the in-flight DMA slot quarantined until reboot.
        InterlockedExchange(&g_GpuQuarantined,1);
        if (W3a) { EpiW3Close(); }
        EpiW2bClose();
        if (W3cFill) { EpiW3cClose(); }
        if (W4a) { EpiW4aClose(); }
        if (W5Ib) { EpiW5Close(); }
    }
    if (G3c) { EpiSetValue(Diag,L"GpuGmuG3c",REG_BINARY,&p->g3c,sizeof(p->g3c)); }
    if (G4) { EpiSetValue(Diag,L"GpuGmuG4",REG_BINARY,&p->g4,sizeof(p->g4)); }
    if (G5) { EpiSetValue(Diag,L"GpuGmuG5",REG_BINARY,&p->g5,sizeof(p->g5)); }
    if (G5b) { EpiSetValue(Diag,L"GpuGmuG5b",REG_BINARY,&p->g5b,sizeof(p->g5b)); }
    if (Z1) { EpiSetValue(Diag,L"GpuGmuZ1",REG_BINARY,&p->z1,sizeof(p->z1)); }
    if (S1) { EpiSetValue(Diag,L"GpuGmuS1",REG_BINARY,&p->s1,sizeof(p->s1)); }
    if (R1) { EpiSetValue(Diag,L"GpuGmuR1",REG_BINARY,&p->r1,sizeof(p->r1)); }
    if (D1) { EpiSetValue(Diag,L"GpuGmuD1",REG_BINARY,&p->d1,sizeof(p->d1)); }
    if (V1) { EpiSetValue(Diag,L"GpuGmuV1",REG_BINARY,&p->v1,sizeof(p->v1)); }
    if (A1) { EpiSetValue(Diag,L"GpuGmuA1",REG_BINARY,&p->a1,sizeof(p->a1)); }
    if (T1) { EpiSetValue(Diag,L"GpuGmuT1",REG_BINARY,&p->t1,sizeof(p->t1)); }
    if (W1) { EpiSetValue(Diag,L"GpuGmuW1",REG_BINARY,&p->w1,sizeof(p->w1)); }
    if (M1) { EpiSetValue(Diag,L"GpuGmuM1",REG_BINARY,&p->m1,sizeof(p->m1)); }
    if (Q1) { EpiSetValue(Diag,L"GpuGmuQ1",REG_BINARY,&p->q1,sizeof(p->q1)); }
    if (H1) { EpiSetValue(Diag,L"GpuGmuH1",REG_BINARY,&p->h1,sizeof(p->h1)); }
    if (B1) { EpiSetValue(Diag,L"GpuGmuB1",REG_BINARY,&p->b1,sizeof(p->b1)); }
    if (G3b) { EpiSetValue(Diag,L"GpuGmuG3b",REG_BINARY,&p->g3b,sizeof(p->g3b)); }
    if (G3) { EpiSetValue(Diag,L"GpuGmuG3",REG_BINARY,&p->g3,sizeof(p->g3)); }
    if (G2) { EpiSetValue(Diag,L"GpuGmuG2",REG_BINARY,&p->g2,sizeof(p->g2)); }
    if (G1) { GmuG1Diag(s,Diag,&p->g1); }
    if (StageF) { EpiSetValue(Diag,L"GpuGmuGxStageF",REG_BINARY,&p->gxStageF,sizeof(p->gxStageF)); }
    if (StageE) { EpiSetValue(Diag,L"GpuGmuGxStageE",REG_BINARY,&p->gxStageE,sizeof(p->gxStageE)); }
    if (GxCfg) { EpiSetValue(Diag,L"GpuGmuGxCfg",REG_BINARY,&p->gxCfg,sizeof(p->gxCfg)); }
    if (Hwcg) { EpiSetValue(Diag,L"GpuGmuGxHwcg",REG_BINARY,&p->gxHwcg,sizeof(p->gxHwcg)); }
    if (Secvid) { EpiSetValue(Diag,L"GpuGmuGxInit",REG_BINARY,&p->gxInit,sizeof(p->gxInit)); }
    if (ClearHalt) { EpiSetValue(Diag,L"GpuGmuGxHalt",REG_BINARY,&p->gxHalt,sizeof(p->gxHalt)); }
    if (GxReg) { EpiSetValue(Diag,L"GpuGmuGxReg",REG_BINARY,&p->gxReg,sizeof(p->gxReg)); }
    if (GxOn) { EpiSetValue(Diag,L"GpuSmmuCbar",REG_BINARY,s->SmmuCbar,sizeof(s->SmmuCbar)); }
    if (GxOn) { EpiSetValue(Diag,L"GpuGmuGx",REG_BINARY,&p->gx,sizeof(p->gx)); }
    if (p->clocks.Attempted) { GmuClockDiag(Diag,&p->clocks); }
    if (p->gbif.Attempted) { GmuGbifDiag(Diag,&p->gbif); }
    if (p->hfi.Attempted) { GmuHfiDiag(Diag,&p->hfi); }
    GmuW3cDiag(s,Diag);
    GmuW4aDiag(s,Diag);
    g_KeptGmu=s; *KeepCx=TRUE;
    if (W3a)
    {
        p->w3.State=4; GmuW3Diag(Diag,&p->w3,TRUE);
        s->W3=NULL; // traces are freed below; the quarantined fence page remains in s->Regions
    }
    EpiSetDword(Diag,L"GpuGmuStatus",result); EpiSetDword(Diag,L"GpuGmuKeepCx",1);
    GmuText(Text,TextCch,L"gmu_keep_cx",1);
    if (P1) { GmuFinalizeSession(Params,Diag,&p->p1,result,TRUE,P2 ? &p->p2 : NULL); }
    ExFreePoolWithTag(p,EPI_GMU_TAG);
    return result;
}
