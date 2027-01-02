// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - W-1: full WDDM driver mode (G0_GPU_SURVEY sections 9.21.72 and 9.21.74).
//
// Portions of epi_wddm.cxx are derived from the render-only sample (roskmd) and the compute-only sample (coskmd)
// in microsoft/graphics-driver-samples (commit de4a216): Copyright (c) Microsoft Corporation, MIT License (full
// text in LICENSE-ROS-MIT.txt).
// The VC4 hardware parts, WPP tracing and power components were removed; the rest was adapted to Epinephrine.
//
// GPU access is confined to opt-in W-2b / W-3a jobs on the GPU owner thread. The render engine is emulated on the CPU
// and a flip copies the primary from the video memory segment to the UEFI framebuffer (CPU scanout).
#pragma once
#include "epi_w2b.hxx"
#include "epi_w3.hxx"
#include "epi_w3b.hxx"
#include "epi_w3c.hxx"
#include "epi_w4a.hxx"
#include "epi_w4b.hxx"
#include "epi_w5.hxx"
#include "epi_pblt.hxx"
#include "epi_surface.hxx"
#include "epi_soc_profile.hxx"
#include "epi_tsens.hxx"
#include "epi_panel_profile.hxx"
#include "epi_profile_select.hxx"
#include "epi_pofx.hxx"

extern EPI_ACTIVE_PROFILES g_EpiActiveProfiles;
// Include after BDD.hxx.

// Segments (same layout as ROS): 1 = aperture (DMA and paging buffers), 2 = video memory (physically contiguous
// system memory allocated at StartDevice, CPU visible, cached; explicit cache handoff for W-2b).
#define EPI_WDDM_SEG_APERTURE        1
#define EPI_WDDM_SEG_VIDMEM          2
#define EPI_WDDM_APERTURE_BASE       0x80000000ULL   // 2 GB-aligned, stays within [2 GB, 4 GB)
#define EPI_WDDM_APERTURE_MAX_PAGES  524288u         // 2 GB (4 MiB PFN table)
#define EPI_WDDM_APERTURE_MIN_PAGES  65536u          // 256 MB fallback (512 KiB PFN table)
#define EPI_WDDM_VIDMEM_MAX          (128u * 1024 * 1024)
#define EPI_WDDM_VIDMEM_MIN          (32u * 1024 * 1024)
#define EPI_WDDM_DMA_BUFFER_SIZE     PAGE_SIZE
#define EPI_WDDM_PAGING_BUFFER_SIZE  (64u * 1024)    // variable-length records (EPI_PAGING_REC in epi_wddm.cxx)
#define EPI_WDDM_ALLOCATION_LIST     64
#define EPI_WDDM_PATCH_LIST          128
#define EPI_WDDM_QUEUE_LENGTH        64

// Profiles (Services\Epinephrine\EpiWddmProfile, section 9.21.74).
#define EPI_WDDM_PROFILE_V13         0             // WDDM 1.3 caps, QUERYSEGMENT3 (W-1a plus the ROS DDI table)
#define EPI_WDDM_PROFILE_V26         1             // WDDM 2.6, QUERYSEGMENT4, physical addressing (as COS ships)
#define EPI_WDDM_PROFILE_GPUMMU      2             // WDDM 2.6 with GpuMmu emulated by the CPU engine

// GpuMmu (profile 2), section 9.21.95 W-2a: the page tables are ARMv8 stage 1 (VMSAv8-64, 4 KB granule)
// descriptors, the format the adreno SMMU walks (T0SZ 28). The CPU engine walks the same tables.
// Level 0 is the leaf (L3), level 1 is L2, level 2 is the root (L1). VA 36 bit = 12 + 9 + 9 + 6.
// L3 / L2: 512 entries, 4096 bytes. Root: 64 entries, 512 bytes. All in system memory (segment 0).
#define EPI_GPUVA_BITS               36
#define EPI_PT_LEVELS                3
#define EPI_PT_LEAF_BITS             9
#define EPI_PT_ROOT_BITS             6
#define EPI_PT_INDEX_BITS_AT(l)      ((l) == EPI_PT_LEVELS - 1 ? EPI_PT_ROOT_BITS : EPI_PT_LEAF_BITS)
#define EPI_PT_ENTRIES_AT(l)         (1u << EPI_PT_INDEX_BITS_AT(l))
#define EPI_PT_BYTES_AT(l)           (EPI_PT_ENTRIES_AT(l) * 8u)
#define EPI_PT_SHIFT_AT(l)           (12u + EPI_PT_LEAF_BITS * (ULONG)(l))
// Descriptor bits, as epi_smmu.cxx builds its own pages: AttrIndx 0 = Normal non-cacheable (MAIR 0x44), NS,
// outer shareable, AF, nG; table descriptors set NSTable.
#define EPI_LPAE_VALID               3ULL
#define EPI_LPAE_NS                  (1ULL << 5)
#define EPI_LPAE_AP_EL0              (1ULL << 6)      // AP[1]: unprivileged access
#define EPI_LPAE_AP_RO               (1ULL << 7)      // AP[2]: read only
#define EPI_LPAE_SH_OUTER            (2ULL << 8)
#define EPI_LPAE_AF                  (1ULL << 10)
#define EPI_LPAE_NG                  (1ULL << 11)
#define EPI_LPAE_PXN                 (1ULL << 53)
#define EPI_LPAE_UXN                 (1ULL << 54)
#define EPI_LPAE_NSTABLE             (1ULL << 63)
#define EPI_LPAE_PA_MASK             0x0000FFFFFFFFF000ULL
#define EPI_PAGING_OPS               26            // DXGK_OPERATION_* counted per value (0..25)

// Allocation private data (DXGK_ALLOCATIONINFO.pPrivateDriverData). Written by GetStandardAllocationDriverData;
// W-1a has no UMD, so every other caller of CreateAllocation is refused.
#define EPI_ALLOC_MAGIC     0x43415045u   // 'EPAC'
#define EPI_ALLOC_PRIMARY   0x1           // shared primary (scanned out by a flip)
#define EPI_ALLOC_SHADOW    0x2
#define EPI_ALLOC_STAGING   0x4
#define EPI_ALLOC_SHARED    0x8
#define EPI_ALLOC_CPUVIS    0x10          // UMD (section 9.21.91): CPU visible even if shared / primary (CPU-emulated UMD)
#define EPI_ALLOC_CACHED    0x20          // with CPUVIS: cached system memory behind the aperture (read and written by the CPU only)
#define EPI_ALLOC_APERTURE  0x40          // with CPUVIS: uncached aperture segment (GPU BOs without contiguous VidMem pressure)
typedef struct _EPI_ALLOC_DESC
{
    ULONG          Magic;
    ULONG          Flags;              // EPI_ALLOC_*
    ULONG          Width, Height;      // pixels
    ULONG          Pitch;              // bytes
    D3DDDIFORMAT   Format;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    D3DDDI_RATIONAL RefreshRate;
    ULONG          SizeBytes;
} EPI_ALLOC_DESC;

#define EPI_RES_MAGIC 0x53455045u        // 'EPES'
typedef struct _EPI_RES_DESC
{
    ULONG Magic;
} EPI_RES_DESC;

// DXGKQAITYPE_UMDRIVERPRIVATE (for the future UMD).
typedef struct _EPI_UMD_ADAPTER_INFO
{
    ULONG Magic;                         // 'EPUM'
    ULONG Version;                       // 1
    ULONG WddmVersion;
    ULONG VidMemBytes;
} EPI_UMD_ADAPTER_INFO;

// D3DKMTEscape (D3DKMT_ESCAPE_DRIVERPRIVATE, no flags) with hContext set: what the context's render work came to.
// Also defined in Turnip's tu_knl_epinephrine.cc.
#define EPI_ESCAPE_MAGIC          0x43534550u     // 'PESC'
#define EPI_ESCAPE_CONTEXT_STATUS 1
#define EPI_ESCAPE_WARM_RESTART   2      // Admin-only (SE_LOAD_DRIVER_PRIVILEGE): graceful live GPU warm restart
#define EPI_ESCAPE_PANEL_HBM      3      // Reserved for Milestone C0 FOD HBM control
#define EPI_ESCAPE_QUERY_GPU_INFO 4      // Read-only hardware capabilities (any process, incl. AppContainer/LPAC)
typedef struct _EPI_ESCAPE
{
    ULONG    Magic;                      // in
    ULONG    Op;                         // in: EPI_ESCAPE_*
    ULONG    Dropped;                    // out: command buffers whose fence completed although they did not run
    NTSTATUS LastStatus;                 // out: why the last one did not run
} EPI_ESCAPE;

// Read-only GPU/SoC/Panel capability handshake returned by EPI_ESCAPE_QUERY_GPU_INFO (Op = 4).
// Fixed-size ABI mirrored in Turnip's tu_knl_epinephrine.cc and host profile_test.cxx.
#define EPI_ESCAPE_GPU_INFO_VERSION 1u
#define EPI_ESCAPE_ADAPTER_NAME_LEN 64u
typedef struct _EPI_ESCAPE_GPU_INFO
{
    ULONG     Magic;                                // +0x00 in:  EPI_ESCAPE_MAGIC ('PESC')
    ULONG     Op;                                   // +0x04 in:  EPI_ESCAPE_QUERY_GPU_INFO (4)
    ULONG     StructVersion;                        // +0x08 in/out: EPI_ESCAPE_GPU_INFO_VERSION (1)
    ULONG     StructBytes;                          // +0x0C in/out: sizeof(EPI_ESCAPE_GPU_INFO) (128)
    ULONG     ChipId;                               // +0x10 out: Freedreno chip_id (e.g. 0x06030500)
    ULONG     GpuId;                                // +0x14 out: Freedreno gpu_id (e.g. 635)
    ULONG     GmemSizeBytes;                        // +0x18 out: GMEM size in bytes (e.g. 524288)
    ULONG     CcuCount;                             // +0x1C out: CCU count (e.g. 2)
    ULONGLONG GmemBase;                             // +0x20 out: GMEM base address (e.g. 0x01000000)
    ULONG     VaBits;                               // +0x28 out: GPU VA width in bits (e.g. 36)
    ULONG     MaxFreqHz;                            // +0x2C out: Max GX clock in Hz (e.g. 550000000)
    ULONG     Features;                             // +0x30 out: EPI_GPU_FEAT_* bitmask
    ULONG     SocId;                                // +0x34 out: EPI_SOC_ID
    ULONG     PanelId;                              // +0x38 out: EPI_PANEL_ID
    ULONG     Reserved;                             // +0x3C out: 0
    CHAR      AdapterName[EPI_ESCAPE_ADAPTER_NAME_LEN]; // +0x40..+0x7F out: NUL-terminated ASCII name
} EPI_ESCAPE_GPU_INFO;
static_assert(sizeof(EPI_ESCAPE_GPU_INFO) == 128, "EPI_ESCAPE_GPU_INFO ABI v1 size");
static_assert(FIELD_OFFSET(EPI_ESCAPE_GPU_INFO, ChipId) == 0x10 &&
              FIELD_OFFSET(EPI_ESCAPE_GPU_INFO, GmemBase) == 0x20 &&
              FIELD_OFFSET(EPI_ESCAPE_GPU_INFO, VaBits) == 0x28 &&
              FIELD_OFFSET(EPI_ESCAPE_GPU_INFO, AdapterName) == 0x40,
              "EPI_ESCAPE_GPU_INFO ABI v1 field offsets");

// DDI call counters in the WddmTrace diagnostic (index into EPI_WDDM_TRACE.Ddi).
enum EPI_WDDM_DDI
{
    EpiDdiQueryAdapterInfo, EpiDdiCreateDevice, EpiDdiDestroyDevice, EpiDdiCreateContext, EpiDdiDestroyContext,
    EpiDdiCreateAllocation, EpiDdiDestroyAllocation, EpiDdiDescribeAllocation, EpiDdiGetStandardAllocationDriverData,
    EpiDdiOpenAllocation, EpiDdiCloseAllocation, EpiDdiRender, EpiDdiPresent, EpiDdiPatch, EpiDdiSubmitCommand,
    EpiDdiBuildPagingBuffer, EpiDdiPreemptCommand, EpiDdiQueryCurrentFence, EpiDdiResetFromTimeout,
    EpiDdiRestartFromTimeout, EpiDdiEscape, EpiDdiCollectDbgInfo, EpiDdiSetVidPnSourceAddress, EpiDdiSetPalette,
    EpiDdiGetNodeMetadata, EpiDdiRenderKm, EpiDdiCommitVidPn,
    // W-1b
    EpiDdiQueryDependentEngineGroup, EpiDdiQueryEngineStatus, EpiDdiResetEngine, EpiDdiCancelCommand,
    EpiDdiSetPowerComponentFState, EpiDdiPowerRuntimeControlRequest, EpiDdiCalibrateGpuClock,
    EpiDdiSetStablePowerState, EpiDdiNotifyAcpiEvent, EpiDdiControlEtwLogging, EpiDdiFormatHistoryBuffer,
    EpiDdiCreateProcess, EpiDdiDestroyProcess, EpiDdiGetRootPageTableSize, EpiDdiSetRootPageTable,
    EpiDdiSubmitCommandVirtual,
    // section 9.21.78: display DDIs (trace version 7)
    EpiDdiQueryChildRelations, EpiDdiQueryChildStatus, EpiDdiQueryDeviceDescriptor, EpiDdiSetPowerState, EpiDdiControlInterrupt, EpiDdiSetPointerPosition, EpiDdiSetPointerShape, EpiDdiIsSupportedVidPn, EpiDdiRecommendFunctionalVidPn, EpiDdiEnumVidPnCofuncModality, EpiDdiSetVidPnSourceVisibility, EpiDdiUpdateActiveVidPnPresentPath, EpiDdiRecommendMonitorModes, EpiDdiGetScanLine, EpiDdiQueryVidPnHWCapability,
    // Version 8 (section 9.21.81): WDDM 2.4 display diagnostics
    EpiDdiQueryDiagnosticTypesSupport, EpiDdiControlDiagnosticReporting,
    // Version 9 (section 9.21.83): WDDM 2.4 exclusive access
    EpiDdiBeginExclusiveAccess, EpiDdiEndExclusiveAccess,
    // Version 10 (section 9.21.84)
    EpiDdiSetVirtualMachineData,
    EpiDdiCount
};

// EpiDiag WddmTrace (REG_BINARY): all ULONG, written by the worker every second when something changed and at
// StopDevice. The decoder (tools/decw1.py) must follow this order.
typedef struct _EPI_WDDM_TRACE
{
    ULONG Version;            // 10
    ULONG Mode;               // EpiWddmMode used by DriverEntry (1 or 2)
    ULONG StartStatus;        // EpiWddmStart NTSTATUS
    ULONG VidMemBytes;
    ULONG VidMemPaLow, VidMemPaHigh;
    ULONG Writes;
    ULONG Ddi[EpiDdiCount];
    ULONG FailCount, LastFailDdi, LastFailStatus;
    ULONG QaiMask;            // bit n: DXGKQAITYPE n (< 32) was asked
    ULONG QaiUnknownCount, QaiUnknownLast;
    ULONG PresentBlt, PresentFlip, PresentColorFill, PresentOther, PresentDone;
    ULONG RenderDone, RenderNonEmpty;
    ULONG PagingBuffers, PagingFill, PagingTransfer, PagingXferOffset, PagingDiscard, PagingMap, PagingUnmap,
          PagingOther, PagingError;
    ULONG AllocLive, AllocMax, AllocBytesLive, AllocPrimary, AllocShadow, AllocStaging, AllocBadData;
    ULONG LastSubmitFence, LastDoneFence, DmaCompleted, Preempted, QueueFull, NotifyFail, PrepError, Resets;
    ULONG Flips, FlipNoAlloc, ScanCopies, ScanSkipped, ScanMaxUs, LastFlipSeg, LastFlipAddr;
    ULONG VsyncNotifies;
    // Version 2 (W-1b)
    ULONG Profile, WddmVersion;
    ULONG PreQaiMask;         // bit n: DXGKQAITYPE n (< 32) was asked before StartDevice
    ULONG PreQaiLast;         // last type asked before StartDevice
    ULONG QaiMaskHi;          // bit n: DXGKQAITYPE 32 + n was asked
    ULONG PagingOp[EPI_PAGING_OPS];   // BuildPagingBuffer calls per DXGK_OPERATION_* value
    ULONG PagingNoSpace;      // STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER returned
    ULONG ProcLive, ProcMax, RootSets, LastRootSeg, LastRootLow, LastRootHigh;
    ULONG PtUpdates, PtEntries, PtBad, TlbFlushes;
    ULONG VaFills, VaFillKb, VaXfers, VaXferKb, VaWalkFail, VaMapFail, LastWalkVaLow, LastWalkVaHigh, LastWalkLevel;
    ULONG EngineResets, SubmitVirtualPaging;
    // Version 3 (section 9.21.75)
    ULONG DdiVersion;         // DRIVER_INITIALIZATION_DATA Version given to DxgkInitialize
    // Version 4
    ULONG DriverCapsSize, GpuMmuCapsSize;   // OutputDataSize of the last DRIVERCAPS / GPUMMUCAPS query
    // Version 5 (section 9.21.76): paging buffer bookkeeping
    ULONG PagingFresh, PagingFreshSize, PagingPrivBad;  // new paging buffers, last DmaSize of one, bad private data
    ULONG SubmitPrivSize, SubmitPrivBad;                 // last submit private data size, submits without our info
    ULONG RunFailWhy;         // OR of 1 kind, 2 no buffer, 4 end > size, 8 start not aligned
    ULONG RunFailKind, RunFailSize, RunFailStart, RunFailEnd;
    // Version 6 (section 9.21.77): paging buffers found by GPU VA
    ULONG PagingVaRecords, PagingVaHits, PagingVaMiss, LastPagingGvaLow, LastPagingGvaHigh;
    // Version 7 (section 9.21.78)
    ULONG VidPnUnsupported;   // IsSupportedVidPn answered "not supported"
    // Version 11 (section 9.21.90): why OpenAllocation fails (DxgkCbGetHandleData result of the last failure)
    ULONG OpenAllocNull, OpenAllocBadMagic;                  // handle data NULL / not an EPI_ALLOCATION
    ULONG OpenAllocLastPtrLow, OpenAllocLastMagic;           // low 32 bits of the pointer, its first ULONG
    ULONG OpenAllocLastNum, OpenAllocLastFlags, OpenAllocLastPrivSize, OpenAllocLastAllocPrivSize;
    // Version 12 (section 9.21.93): aperture segment use and a hang locator. A watch thread writes the trace every
    // second (and flushes the key), so the values survive a display hang that needs a forced reboot.
    ULONG WorkerPhase;        // 0 waiting, 1 RunQueue, 2 Scanout, 3 WriteTrace
    ULONG WorkerLoops;
    ULONG ApMapOk, ApMapFail; // EpiMapAperture results
    ULONG ApFill, ApXfer;     // paging FILL / TRANSFER with an aperture side
    ULONG ApScan, ApScanFail; // scanout from an aperture primary: copied / map failed
    ULONG WatchWrites;
    // Version 13
    ULONG PresentNoDma;       // section 9.21.94: presents on virtual contexts come without a DMA buffer
    ULONG PresentLastDmaSize;
    // Version 14 (section 9.21.94): dxgkrnl flips through the multiplane overlay DDIs at DIRQL. A NULL entry there
    // was the DRIVER_IRQL_NOT_LESS_OR_EQUAL (0xD1, execute address 0 at IRQL 0xB).
    ULONG FlipMpo, FlipMpo2;  // flips that came through ...WithMultiPlaneOverlay / ...WithMultiPlaneOverlay2
    ULONG FlipMpoNoPlane;     // no enabled plane: nothing to show
    ULONG FlipMpoLastPlanes;  // PlaneCount of the last one
    // Version 15 (section 9.21.95 W-2a): stage 1 descriptors written by UPDATE_PAGE_TABLE
    ULONG PtTable, PtPage, PtInvalid, PtZero;   // table / page / invalid descriptors, Zero PTEs (zero page)
    ULONG PtSys, PtAperture, PtVidMem, PtPaBad; // where descriptors point; PtPaBad: no physical address
    ULONG WalkBadDesc;                          // EpiVaMap met a descriptor that is not 0b11
    ULONG ZeroPagePaLow, ZeroPagePaHigh;
    // Version 16: W-2b opt-in transactions. Status/checks describe the last job.
    ULONG W2Attempts, W2Good, W2CacheCleans;
    EPI_W2B_JOB W2Last;
    ULONG W2WritesGood;
    EPI_W2B_JOB W2LastWrite; // retained when later TLB-only jobs overwrite W2Last
    ULONG W2Disabled; // first failed transaction disables further W-2b jobs on this adapter
    // Version 17 (section 9.21.96 W-3a): fences completed by the CP after the CPU did the work.
    ULONG W3Jobs, W3Good;        // jobs published / completed with the expected fence value
    ULONG W3Fallback;            // fences notified by the CPU engine after the mailbox was first opened
    ULONG W3Disabled;            // first failed or timed out job: CPU engine for the rest of this adapter
    ULONG W3SumUs, W3MaxUs;      // worker: publish to completion event
    ULONG W3GpuSumUs, W3GpuMaxUs; // owner: GpuUs
    ULONG W3Reserved;            // 0; keeps W3Last 8-byte aligned
    EPI_W3_JOB W3Last;
    EPI_W3_JOB W3LastBad;        // first failed job, retained
    // Version 18 (section 9.21.97 W-3b). ISR calls since driver load (copied from the ISR counters when written).
    ULONG IsrCalls;
    ULONG IsrByMessage[4];       // by MessageNumber (3 = 3 or more)
    ULONG IsrGpuOurs, IsrVsyncOurs, IsrNeither, IsrBoth; // EpiGpuIsr TRUE / VSync TRUE / neither / both
    ULONG IsrGpuErrors;          // EpiGpuIsr TRUE with Result.Error
    ULONG IsrMaxUs;              // longest InterruptRoutine (EpiGpuIsr + VSync ISR)
    EPI_GPU_ISR_RESULT IsrLastGpu; // last Result of an EpiGpuIsr TRUE
    // W-3b-1 / W-3b-2 (zero until then)
    ULONG W3bIrqFences, W3bIsrDup, W3bIsrUnknown, W3bLastIrqFence;
    ULONG W3bInFlightMax, W3bDrainFences;
    ULONG W3bSubmitToIrqSumUs, W3bSubmitToIrqMaxUs;
    // Version 19 (section 9.21.98 W-3c): paging VIRTUAL_FILL / VIRTUAL_TRANSFER on the CP.
    ULONG W3cJobs, W3cGood;      // jobs published / completed by the CP and verified
    ULONG W3cCpu;                // ops run on the CPU after the mailbox was first opened (closed, disabled, not eligible)
    ULONG W3cRedo;               // jobs redone on the CPU (failed status or mismatch)
    ULONG W3cDisabled;           // first redo disables W-3c for this adapter
    ULONG W3cVerifyFail;         // CP reported success but the CPU sample did not match
    ULONG W3cKb;                 // KB done by the CP (verified)
    ULONG W3cSumUs, W3cMaxUs;    // worker: publish to completion event
    ULONG W3cCacheUs;            // worker: cache clean before + invalidate/verify after
    EPI_W3C_JOB W3cLast;
    EPI_W3C_JOB W3cLastBad;      // first redone job, retained
} EPI_WDDM_TRACE;
// No implicit padding in the version 17/18 tails (tools/decw1.py reads them by position).
static_assert(FIELD_OFFSET(EPI_WDDM_TRACE, W3Last) == FIELD_OFFSET(EPI_WDDM_TRACE, W2Disabled) + 40, "WddmTrace v17 layout");
static_assert(FIELD_OFFSET(EPI_WDDM_TRACE, IsrCalls) == FIELD_OFFSET(EPI_WDDM_TRACE, W3LastBad) + sizeof(EPI_W3_JOB), "WddmTrace v18 layout");
static_assert(FIELD_OFFSET(EPI_WDDM_TRACE, W3cJobs) == FIELD_OFFSET(EPI_WDDM_TRACE, W3bSubmitToIrqMaxUs) + sizeof(ULONG), "WddmTrace v18 size");
static_assert(FIELD_OFFSET(EPI_WDDM_TRACE, W3cLast) == FIELD_OFFSET(EPI_WDDM_TRACE, W3cJobs) + 40, "WddmTrace v19 layout");
static_assert(sizeof(EPI_WDDM_TRACE) == FIELD_OFFSET(EPI_WDDM_TRACE, W3cLastBad) + sizeof(EPI_W3C_JOB), "WddmTrace v19 size");

// Section 9.21.97 W-3b-0. bdd.cxx publishes its DXGKRNL_INTERFACE for EpiWddmSyncIsr at the end of a successful
// StartDevice and withdraws it (NULL) in StopDevice after the GPU session has stopped.
VOID EpiWddmSetIsrInterface(_In_opt_ const DXGKRNL_INTERFACE* Dxgk);
// Called by BASIC_DISPLAY_DRIVER::InterruptRoutine (DIRQL) after both ISRs ran. T0 = KeQueryInterruptTimePrecise.
VOID EpiWddmIsrRecord(ULONG MessageNumber, BOOLEAN Gpu, BOOLEAN Vsync, _In_ const EPI_GPU_ISR_RESULT* Result, ULONGLONG T0);
// Called by BASIC_DISPLAY_DRIVER::DpcRoutine (DISPATCH_LEVEL) after DxgkCbNotifyDpc. W-3b-1: wakes the worker whose
// fence the ISR reported.
VOID EpiWddmDpc();

typedef struct _EPI_WDDM EPI_WDDM;
struct EPI_WDDM_ROOT_STATE {
    ULONGLONG RootPa, Generation, FlushCount, LastFlushRootPa;
};
// <= DISPATCH_LEVEL, software snapshot under QueueLock. W must remain alive.
NTSTATUS EpiWddmQueryRoot(EPI_WDDM* W, EPI_WDDM_ROOT_STATE* State);

// DriverEntry for EpiWddmMode 1/2: registers the full driver (DxgkInitialize).
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS EpiWddmDriverEntry(_In_ DRIVER_OBJECT* pDriverObject, _In_ UNICODE_STRING* pRegistryPath);

// W-4a: optional pre-allocation of VidMem before EpiGpuWddmProbe so the SMMU boot root can map it RO.
// EpiWddmFreeVidMem frees only when EpiGpuSessionQuiesced() is TRUE (never while KeepCx quarantines the GPU).
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS EpiWddmAllocVidMem(_Outptr_ PUCHAR* ppVidMem, _Out_ PHYSICAL_ADDRESS* pPa, _Out_ SIZE_T* pSize,
                            BOOLEAN PreferLow4G = FALSE);
_IRQL_requires_(PASSIVE_LEVEL)
VOID EpiWddmFreeVidMem(_Inout_ PUCHAR* ppVidMem, _Inout_ SIZE_T* pSize);

// StartDevice (full mode only, after the VSync start): video memory segment, DMA queue, worker thread.
// Optional PreVidMem transfers ownership to EPI_WDDM only when EpiWddmStart returns STATUS_SUCCESS.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS EpiWddmStart(_In_ BASIC_DISPLAY_DRIVER* Bdd, _Outptr_ EPI_WDDM** ppW,
                      _In_opt_ PUCHAR PreVidMem = NULL, PHYSICAL_ADDRESS PreVidMemPa = {}, SIZE_T PreVidMemSize = 0,
                      _In_opt_ const EPI_HW_RESOURCES* Res = NULL, BOOLEAN W4bFlip = FALSE);
// StopDevice: stops the worker, writes the last WddmTrace, frees everything. Idempotent.
_IRQL_requires_(PASSIVE_LEVEL)
#ifndef EPI_RESET_STATES_DEFINED
#define EPI_RESET_STATES_DEFINED
enum { EpiRunning=0, EpiStopping, EpiAwaitRestart, EpiResetFailed, EpiRestarting, EpiSuspended };
#endif

VOID EpiWddmStop(_Inout_ EPI_WDDM** ppW);

// Milestone C (W-7b-2): synchronize SetPowerState(D3->D0) wake with async PoFx G0MD F1->F0 completion.
VOID EpiWddmResetPofxF0(_In_opt_ EPI_WDDM* W);
_IRQL_requires_(PASSIVE_LEVEL)
BOOLEAN EpiWddmWaitPofxF0(_In_opt_ EPI_WDDM* W, ULONG TimeoutMs);
