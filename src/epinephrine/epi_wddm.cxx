// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - WDDM driver entry, shared state and DDI registration.
//
// Portions derived from the render-only sample (roskmd: RosKmdGlobal.cpp, RosKmdAdapter.cpp, RosKmdDevice.cpp,
// RosKmdContext.cpp) and the compute-only sample (coskmd: CosKmdAdapter.cpp, CosKmdGlobal.cpp; the WDDM 2.x caps,
// QUERYSEGMENT4 and the GpuMmu DDI shapes) in microsoft/graphics-driver-samples (commit de4a216):
//   Copyright (c) Microsoft Corporation. MIT License (full text in LICENSE-ROS-MIT.txt).
// Changes from ROS: VC4 hardware, WPP tracing, ACPI and power components removed; one adapter object (the
// existing BASIC_DISPLAY_DRIVER) keeps the display side; private data checked before use; the CPU engine
// reports preemption at DMA buffer boundaries; a flip is shown by copying the primary to the UEFI framebuffer.
// W-1b: profiles (EpiWddmProfile); paging operations are recorded as variable-length records and run in order by
// the worker, including page table updates; profile 2 supports CPU walks of GPU page tables.
//
// GPU MMIO stays on the GPU owner thread; W-2b and W-3c borrow resident paging roots and data.

#include "BDD.hxx"
#include "epi_smmu.hxx"
#include "epi_wddm.hxx"

#define EPI_WDDM_TAG 'dWpE'
// Expose 2 execution nodes (0=3D+Paging, 1=Copy) so dxgmms2 sees PhysicalNodes=2 (!= 1) and avoids a Windows 11
// dxgmms2!VidSchiSelectContext bug where PhysicalNodes==1 skips the ready bitmap while VidSchiReadyToRun checks
// TotalNodes==2 (physical + software node), livelocking under SchedulerLock (+0x6C0) until BugCheck 0x133.
#define EPI_WDDM_NODES 2u

// ntifs.h (documented; not declared by the headers this driver includes)
extern "C" NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(_In_ HANDLE Handle, _In_ BOOLEAN Alertable,
                                                          _In_opt_ PLARGE_INTEGER Timeout);

// ---- driver private objects ----

#define EPI_DMABUF_MAGIC 0x42445045u   // 'EPDB'
#define EPI_DMA_RENDER   1
#define EPI_DMA_PAGING   2
#define EPI_DMA_PRESENT  3
// DMA buffer private data (DmaBufferPrivateDataSize of every context and PagingBufferPrivateDataSize).
typedef struct _EPI_DMABUF_INFO
{
    ULONG  Magic;
    ULONG  Kind;                 // EPI_DMA_*
    PUCHAR Buffer;               // CPU address of the start of the DMA buffer
    ULONG  Size;
} EPI_DMABUF_INFO;

#include "wddm/paging_store.inc"

typedef struct _EPI_DMA_SUB
{
    LIST_ENTRY Entry;
    PUCHAR     Buffer;
    ULONG      Size;
    ULONG      Start, End;
    ULONGLONG  DmaVa;            // W-5a: virtual command buffer GPU VA (SubmitCommandVirtual, !Paging)
    UINT       Fence;
    UINT       Node;
    ULONG      Kind;
    BOOLEAN    Paging;
    EPI_PAGING_SLOT* Slot;
    ULONG      RangeInfo[6]; // build sequence, matching runs and first alternate
    ULONG      SubmitKind,SubmitBytes; // first record, diagnostic only
    UINT       RootSeg;          // root page table of the context (profile 2), copied at submission
    ULONGLONG  RootOffset;
    ULONGLONG  RootGeneration;
    // In the submitting context, render only. dxgkrnl destroys a context after its command buffers have completed or
    // after a reset, which waits for the worker.
    EPI_RENDER_STATE* Render;
    ULONG             ProcessId; // submitting user process PID (diagnostic)
    ULONG             ContextId; // monotonic KMD context ID (diagnostic, no pointers)
} EPI_DMA_SUB;

// Paging buffer records (written by EpiWddmBuildPagingBuffer, run by EpiWddmRunPaging). Bytes includes the
// header and is a multiple of 8.
#define EPI_PREC_OP   1          // EPI_PAGING_REC + DXGKARG_BUILDPAGINGBUFFER (FILL, TRANSFER, FILL/TRANSFER_VIRTUAL)
#define EPI_PREC_PTE  2          // EPI_PTE_REC + DXGK_PTE[Repeat ? 1 : Count], converted to descriptors when run
#include "wddm/paging_layout.inc"

#define EPI_DEV_MAGIC   0x56445045u    // 'EPDV'
#define EPI_CTX_MAGIC   0x54435045u    // 'EPCT'
#define EPI_ALLOC_OBJ   0x4F415045u    // 'EPAO'
#define EPI_PROC_MAGIC  0x52505045u    // 'EPPR'
#define EPI_DALLOC_OBJ  0x41445045u    // 'EPDA'

typedef struct _EPI_WDDM_DEVICE
{
    ULONG     Magic;
    EPI_WDDM* W;
    HANDLE    hRtDevice;
    DXGK_CREATEDEVICEFLAGS Flags;
    ULONG     ProcessId;
} EPI_WDDM_DEVICE;

typedef struct _EPI_WDDM_CONTEXT
{
    ULONG            Magic;
    EPI_WDDM_DEVICE* Dev;
    UINT             Node;
    HANDLE           hRtContext;
    DXGK_CREATECONTEXTFLAGS Flags;
    ULONG            ContextId;
    UINT             RootSeg;      // SetRootPageTable (profile 2), under QueueLock
    ULONGLONG        RootOffset;
    UINT             RootEntries;
    ULONGLONG        RootGeneration;
    EPI_RENDER_STATE Render;
} EPI_WDDM_CONTEXT;

typedef struct _EPI_PROCESS
{
    ULONG  Magic;
    HANDLE hDxgkProcess;
} EPI_PROCESS;

typedef struct _EPI_ALLOCATION
{
    ULONG          Magic;
    EPI_ALLOC_DESC Desc;
} EPI_ALLOCATION;

typedef struct _EPI_DEVICE_ALLOCATION
{
    ULONG           Magic;
    D3DKMT_HANDLE   hKm;
    EPI_ALLOCATION* Alloc;     // NULL when DxgkCbGetHandleData gave nothing (section 9.21.90)
    EPI_ALLOC_DESC  Desc;      // copy of the allocation private data
} EPI_DEVICE_ALLOCATION;

typedef struct _EPI_RESOURCE
{
    ULONG Magic;
} EPI_RESOURCE;

#define EPI_BATCH_PAGES 64UL

struct EPI_BATCH_ITEM
{
    ULONGLONG Pa;       // VidMem offset when VidMem==TRUE; page-aligned PA otherwise
    ULONG     InPage;
    ULONG     Chunk;
    ULONG     SysIdx;   // index into batch MDL when VidMem==FALSE
    BOOLEAN   VidMem;
    BOOLEAN   Valid;
    BOOLEAN   First;
    BOOLEAN   FinalWord;
};

struct _EPI_WDDM
{
    BASIC_DISPLAY_DRIVER*    Bdd;
    const DXGKRNL_INTERFACE* Dxgk;
    PDEVICE_OBJECT           Pdo;
    EPI_VSYNC*               Vsync;
    // Video memory segment
    PUCHAR           VidMem;
    PHYSICAL_ADDRESS VidMemPa;
    SIZE_T           VidMemSize;
    ULONGLONG        ZeroPagePa;                          // section 9.21.95: target of Zero PTEs (read only unless PrrActive)
    BOOLEAN          PrrActive;                           // Milestone B2b: TRUE when SMMU HW PRR write-verified on ZeroPagePa
    PFN_NUMBER*      Aperture;                            // PFN table for the aperture segment (AperturePages entries)
    SIZE_T           AperturePages;                       // 524288 (2 GB) -> 262144 (1 GB) -> 65536 (256 MB)
    ULONGLONG        ApertureSize;                        // AperturePages * PAGE_SIZE
    ULONG            Profile;                             // EPI_WDDM_PROFILE_*
    DXGK_WDDMVERSION WddmVersion;
    // MDLs to map system memory pages by PFN (worker only):
    // 0 = destination (up to EPI_BATCH_PAGES), 1 = source (up to EPI_BATCH_PAGES), 2 = single page fallback.
    PMDL             MapMdl[3];
    // Per-level page-table page cache (worker only, flushed at end of each paging submission).
    struct { PMDL Mdl; ULONGLONG Pa; PUCHAR Va; } PtCache[EPI_PT_LEVELS];
    struct {
        PFN_NUMBER     Pfns[2][EPI_BATCH_PAGES];
        EPI_BATCH_ITEM Dst[EPI_BATCH_PAGES];
        EPI_BATCH_ITEM Src[EPI_BATCH_PAGES];
    } Batch;
    EPI_PAGING_STORE PagingStore;
    ULONG PagingAmbiguous, PagingRejected;
    struct { PUCHAR At; EPI_PAGING_REC Header; ULONG Offset; } Built[128];
    ULONG BuiltNext;
    // CPU engine queue (QueueLock, <= DISPATCH_LEVEL)
    KSPIN_LOCK  QueueLock;
    LIST_ENTRY  Queue;
    LIST_ENTRY  Free;
    EPI_DMA_SUB Subs[EPI_WDDM_QUEUE_LENGTH];
    BOOLEAN     PreemptPending[EPI_WDDM_NODES];
    UINT        PreemptFence[EPI_WDDM_NODES];
    volatile LONG FaultPublished;
    ULONG FirstRange[10];
    ULONG FirstFault[12]; // site, fence, range, parser cursor, header and counters; no pointers
    volatile LONG PagingErrorMask;  // WddmPagingErrorMask, bit per site
    ULONG       PagingFails;        // worker only: paging buffers that EpiWddmRunPaging reported as failed
    NTSTATUS    PagingFirstStatus;
    UINT        PagingFirstFence;
    ULONG       ResetEpoch[EPI_WDDM_NODES];    // QueueLock
    volatile LONG ResetState;  // zero = accepting work, see wddm/reset.inc
    volatile LONG ResetNodeMask; // bit (1 << node) set while that node is resetting (scopes notification/submit gating)
    KEVENT WorkerIdle;         // notification event; transition to busy under QueueLock
    volatile LONG LastDoneFence[EPI_WDDM_NODES];
    volatile LONG LastSubmitFenceNode[EPI_WDDM_NODES];
    // Worker
    KEVENT        WorkEvent;
    PKTHREAD      Thread;
    PKTHREAD      WatchThread;   // section 9.21.93: writes the trace every second even if the worker hangs
    volatile LONG WatchExit;
    volatile LONG Exit;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Notify;   // used by the worker only
    // Flip -> CPU scanout. SetVidPnSourceAddress (any IRQL up to DIRQL) writes Flip under the FlipSeq seqlock
    // (odd while writing) and queues FlipDpc, which wakes the worker.
    KDPC          FlipDpc;
    volatile LONG FlipSeq;
    struct
    {
        UINT      Source;
        UINT      Segment;
        LONGLONG  Address;
        ULONGLONG PresentId;
        ULONG     Width, Height, Pitch;
    } Flip;
    LONG   ScanDoneSeq;
    volatile LONG ScanForce;     // copy the current primary again (mode set or visibility change)
    BOOLEAN BootStrikesCleared;  // EpiWddmMode=3: boot-strike counter cleared after 15 s healthy scanout
    EPI_W4A_WORKER_TRACE W4a;
    EPI_W4B_STATE W4b;
    EPI_W5_WORKER_TRACE W5;
    EPI_W5_RECOVERY_STATE W5Recovery;
    BOOLEAN W5YieldAfterRecover;
    volatile LONG NextContextId;
    KEVENT ScanLock;             // synchronization event used as a PASSIVE_LEVEL mutex: scanout vs CommitVidPn
    // Milestone C (W-7b-2): PASSIVE_LEVEL PoFx G0MD F-state transition worker (safe at DISPATCH_LEVEL).
    PIO_WORKITEM  PofxWorkItem;
    KEVENT        PofxWorkIdle;
    KEVENT        PofxF0Event;
    volatile LONG PofxPendingFState;
    volatile LONG PofxWorkQueued;
    // Diagnostics
    EPI_WDDM_TRACE T;
    EPI_FRAME_DIAG Frame;        // ScanLock
    EPI_WDDM_ROOT_STATE RootState; // QueueLock; generation increments on every SetRoot
    ULONGLONG W2TestedGeneration;
    volatile LONG  Changes;
    // TSENS AOSS thermal monitor (read-only MMIO pages mapped in EpiWddmStart, unmapped in EpiWddmStop)
    PUCHAR           TsensSrot;
    PUCHAR           TsensTm;
    ULONG PbltRow[PAGE_SIZE / sizeof(ULONG)];   // worker only: cached copy of up to one page of a present row
    // Section 9.21.95: the page behind Zero PTEs. The structure is larger than a page, so ExAllocatePool2 returns
    // it page aligned, and this member is page aligned inside it.
    DECLSPEC_ALIGN(PAGE_SIZE) UCHAR ZeroPage[PAGE_SIZE];
};

#include "epi_w2b_worker.inc"

// ---- Section 9.21.97 W-3b-0: ISR dispatch records and EpiWddmSyncIsr ----

// Written by the ISR only (Interlocked), read by EpiWddmWriteTrace. They live for the driver load, so a VSync ISR
// in DOD mode or before EpiWddmStart is counted as well.
static struct
{
    volatile LONG Calls, ByMessage[4], GpuOurs, VsyncOurs, Neither, Both, GpuErrors, MaxUs;
    volatile LONG LastFenceSeq, LastInt0, LastError;
} g_EpiIsr;
static PVOID volatile g_EpiIsrDxgk = NULL;   // const DXGKRNL_INTERFACE*

VOID EpiWddmSetIsrInterface(_In_opt_ const DXGKRNL_INTERFACE* Dxgk)
{
    InterlockedExchangePointer(&g_EpiIsrDxgk, const_cast<DXGKRNL_INTERFACE*>(Dxgk));
}

NTSTATUS EpiWddmSyncIsr(_In_ EPI_SYNC_ISR_FN Fn, _In_opt_ PVOID Ctx, _Out_opt_ BOOLEAN* Ret)
{
    if (Ret != NULL) { *Ret = FALSE; }
    if (Fn == NULL) { return STATUS_INVALID_PARAMETER; }
    const DXGKRNL_INTERFACE* d = static_cast<const DXGKRNL_INTERFACE*>(ReadPointerAcquire(&g_EpiIsrDxgk));
    if (d == NULL || d->DxgkCbSynchronizeExecution == NULL) { return STATUS_DEVICE_NOT_READY; }
    BOOLEAN ret = FALSE;
    // PKSYNCHRONIZE_ROUTINE and EPI_SYNC_ISR_FN have the same shape: BOOLEAN (PVOID).
    const NTSTATUS st = d->DxgkCbSynchronizeExecution(d->DeviceHandle, reinterpret_cast<PKSYNCHRONIZE_ROUTINE>(Fn),
                                                      Ctx, 0, &ret);
    if (Ret != NULL) { *Ret = ret; }
    return st;
}

static BOOLEAN EpiW3bIsr(_In_ const EPI_GPU_ISR_RESULT* R, ULONGLONG Now);   // epi_w3_worker.inc (W-3b-1)

VOID EpiWddmIsrRecord(ULONG MessageNumber, BOOLEAN Gpu, BOOLEAN Vsync, _In_ const EPI_GPU_ISR_RESULT* Result, ULONGLONG T0)
{
    InterlockedIncrement(&g_EpiIsr.Calls);
    InterlockedIncrement(&g_EpiIsr.ByMessage[MessageNumber < 3 ? MessageNumber : 3]);
    if (Gpu && Vsync) { InterlockedIncrement(&g_EpiIsr.Both); }
    if (Gpu)
    {
        InterlockedIncrement(&g_EpiIsr.GpuOurs);
        if (Result->Error) { InterlockedIncrement(&g_EpiIsr.GpuErrors); }
        InterlockedExchange(&g_EpiIsr.LastFenceSeq, (LONG)Result->FenceSeq);
        InterlockedExchange(&g_EpiIsr.LastInt0, (LONG)Result->Int0);
        InterlockedExchange(&g_EpiIsr.LastError, Result->Error ? 1 : 0);
        if (Result->Reserved[0] == 0)
        {
            EpiW3bIsr(Result, T0);   // W-3b-1: report the in-flight fence if the fence page shows it written
        }
    }
    if (Vsync) { InterlockedIncrement(&g_EpiIsr.VsyncOurs); }
    if (!Gpu && !Vsync) { InterlockedIncrement(&g_EpiIsr.Neither); }
    ULONG64 qpc = 0;
    const ULONGLONG us = (KeQueryInterruptTimePrecise(&qpc) - T0 + 9) / 10;
    const LONG us32 = (us > 0x7FFFFFFFULL) ? 0x7FFFFFFF : (LONG)us;
    for (LONG old = g_EpiIsr.MaxUs; us32 > old; old = g_EpiIsr.MaxUs)
    {
        if (InterlockedCompareExchange(&g_EpiIsr.MaxUs, us32, old) == old) { break; }
    }
}

static VOID EpiWddmCopyIsr(_Inout_ EPI_WDDM_TRACE* T)
{
    T->IsrCalls = (ULONG)g_EpiIsr.Calls;
    for (ULONG i = 0; i < 4; ++i) { T->IsrByMessage[i] = (ULONG)g_EpiIsr.ByMessage[i]; }
    T->IsrGpuOurs = (ULONG)g_EpiIsr.GpuOurs;
    T->IsrVsyncOurs = (ULONG)g_EpiIsr.VsyncOurs;
    T->IsrNeither = (ULONG)g_EpiIsr.Neither;
    T->IsrBoth = (ULONG)g_EpiIsr.Both;
    T->IsrGpuErrors = (ULONG)g_EpiIsr.GpuErrors;
    T->IsrMaxUs = (ULONG)g_EpiIsr.MaxUs;
    T->IsrLastGpu.FenceSeq = (ULONG)g_EpiIsr.LastFenceSeq;
    T->IsrLastGpu.Int0 = (ULONG)g_EpiIsr.LastInt0;
    T->IsrLastGpu.Error = g_EpiIsr.LastError ? TRUE : FALSE;
}

NTSTATUS EpiWddmQueryRoot(EPI_WDDM* W,EPI_WDDM_ROOT_STATE* State)
{
    if (W==NULL || State==NULL) { return STATUS_INVALID_PARAMETER; }
    KIRQL irql; KeAcquireSpinLock(&W->QueueLock,&irql);
    *State=W->RootState; KeReleaseSpinLock(&W->QueueLock,irql);
    return State->RootPa!=0 ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

// VidMm's CPU_VIRTUAL page tables remain cached. Flush their nonpaged mapping
// after descriptor writes; never create a conflicting NC alias of it.
static VOID EpiW2Cache(PVOID Va,ULONG Bytes,BOOLEAN Read)
{
    if (Bytes==0) { return; }
    DECLSPEC_ALIGN(8) UCHAR storage[sizeof(MDL)+2*sizeof(PFN_NUMBER)];
    PMDL mdl=reinterpret_cast<PMDL>(storage);
    NT_ASSERT(Bytes<=PAGE_SIZE);
    MmInitializeMdl(mdl,Va,Bytes); MmBuildMdlForNonPagedPool(mdl);
    KeFlushIoBuffers(mdl,Read,TRUE); KeMemoryBarrier();
}

// ---- diagnostics helpers (any IRQL) ----

#define EPI_T(W, f)   (*(volatile LONG*)&(W)->T.f)
static __forceinline VOID EpiCnt(_Inout_ volatile LONG* p, _Inout_ EPI_WDDM* W)
{
    InterlockedIncrement(p);
    InterlockedIncrement(&W->Changes);
}
#define EPI_COUNT(W, f) EpiCnt(&EPI_T(W, f), (W))
static __forceinline VOID EpiDdi(_Inout_ EPI_WDDM* W, ULONG Id)
{
    EpiCnt((volatile LONG*)&W->T.Ddi[Id], W);
}
static VOID EpiFail(_Inout_ EPI_WDDM* W, ULONG Id, NTSTATUS St)
{
    InterlockedIncrement(&EPI_T(W, FailCount));
    InterlockedExchange(&EPI_T(W, LastFailDdi), (LONG)Id);
    InterlockedExchange(&EPI_T(W, LastFailStatus), (LONG)St);
    InterlockedIncrement(&W->Changes);
}

static __forceinline EPI_WDDM* EpiW(_In_opt_ HANDLE hAdapter)
{
    return hAdapter ? reinterpret_cast<BASIC_DISPLAY_DRIVER*>(hAdapter)->m_Wddm : NULL;
}
static __forceinline EPI_WDDM_DEVICE* EpiDev(_In_opt_ HANDLE hDevice)
{
    EPI_WDDM_DEVICE* d = static_cast<EPI_WDDM_DEVICE*>(hDevice);
    return (d != NULL && d->Magic == EPI_DEV_MAGIC) ? d : NULL;
}
static __forceinline EPI_WDDM_CONTEXT* EpiCtx(_In_opt_ HANDLE hContext)
{
    EPI_WDDM_CONTEXT* c = static_cast<EPI_WDDM_CONTEXT*>(hContext);
    return (c != NULL && c->Magic == EPI_CTX_MAGIC) ? c : NULL;
}
static __forceinline EPI_ALLOCATION* EpiAlloc(_In_opt_ HANDLE hAllocation)
{
    EPI_ALLOCATION* a = static_cast<EPI_ALLOCATION*>(hAllocation);
    return (a != NULL && a->Magic == EPI_ALLOC_OBJ) ? a : NULL;
}

static __forceinline BOOLEAN EpiIs32bpp(D3DDDIFORMAT f)
{
    return (f == D3DDDIFMT_A8R8G8B8 || f == D3DDDIFMT_X8R8G8B8 || f == D3DDDIFMT_A8B8G8R8 || f == D3DDDIFMT_X8B8G8R8)
        ? TRUE : FALSE;
}

// DRIVERCAPS.WDDMVersion (sections 9.21.81 to 9.21.86). Profiles 1 and 2 default to WDDM 2.4 (0x2400) so dxcore
// exposes AdapterTemperatureInCelsius (gated on DRIVERVERSION >= 2400) and dxgkrnl enables ADAPTERPERFDATA_CAPS.
// At WDDM >= 2.4 dxgkrnl propagates STATUS_NOT_SUPPORTED from DxgkDdiUpdateMonitorLinkInfo and aborts StartDevice, and
// at WDDM >= 2.3 DisableMPOPlanes calls DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 without a NULL check;
// registering MPO3 moves flips to MPO3 and completion to PresentId in CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2.
// Overriding EpiWddmVersion=0x2200 disables MPO3 and keeps the exact WDDM 2.2 legacy flip/VSync path.
static DXGK_WDDMVERSION EpiWddmVersionFor(ULONG Profile)
{
    if (g_EpiWddmVersionOverride != 0) { return (DXGK_WDDMVERSION)g_EpiWddmVersionOverride; }
    return (Profile == EPI_WDDM_PROFILE_V13) ? DXGKDDI_WDDMv1_3 : DXGKDDI_WDDMv2_4;
}

// DDI interface version given to DxgkInitialize (section 9.21.75). v86/v87 gave the build's latest (WDDM 3.2)
// and dxgkrnl failed the device right after DRIVERCAPS in every profile. ROS gives 1.3, COS gives 2.6.
static ULONG EpiWddmDdiVersionFor(ULONG Profile)
{
    if (g_EpiWddmDdiVersionOverride != 0) { return g_EpiWddmDdiVersionOverride; }
    return (Profile == EPI_WDDM_PROFILE_V13) ? DXGKDDI_INTERFACE_VERSION_WDDM1_3 : DXGKDDI_INTERFACE_VERSION_WDDM2_6;
}

// QueryAdapterInfo before StartDevice (no EPI_WDDM yet); moved into the trace by EpiWddmStart.
static volatile LONG g_EpiPreQaiMask = 0;
static volatile LONG g_EpiPreQaiLast = -1;

// ---- DDI declarations (the typedefs check the signatures) ----

DXGKDDI_QUERYADAPTERINFO               EpiWddmQueryAdapterInfo;
DXGKDDI_CREATEDEVICE                   EpiWddmCreateDevice;
DXGKDDI_DESTROYDEVICE                  EpiWddmDestroyDevice;
DXGKDDI_CREATECONTEXT                  EpiWddmCreateContext;
DXGKDDI_DESTROYCONTEXT                 EpiWddmDestroyContext;
DXGKDDI_CREATEALLOCATION               EpiWddmCreateAllocation;
DXGKDDI_DESTROYALLOCATION              EpiWddmDestroyAllocation;
DXGKDDI_DESCRIBEALLOCATION             EpiWddmDescribeAllocation;
DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA EpiWddmGetStandardAllocationDriverData;
DXGKDDI_OPENALLOCATIONINFO             EpiWddmOpenAllocation;
DXGKDDI_CLOSEALLOCATION                EpiWddmCloseAllocation;
DXGKDDI_RENDER                         EpiWddmRender;
DXGKDDI_RENDERKM                       EpiWddmRenderKm;
DXGKDDI_PRESENT                        EpiWddmPresent;
DXGKDDI_PATCH                          EpiWddmPatch;
DXGKDDI_SUBMITCOMMAND                  EpiWddmSubmitCommand;
DXGKDDI_BUILDPAGINGBUFFER              EpiWddmBuildPagingBuffer;
DXGKDDI_PREEMPTCOMMAND                 EpiWddmPreemptCommand;
DXGKDDI_QUERYCURRENTFENCE              EpiWddmQueryCurrentFence;
DXGKDDI_RESETFROMTIMEOUT               EpiWddmResetFromTimeout;
DXGKDDI_RESTARTFROMTIMEOUT             EpiWddmRestartFromTimeout;
DXGKDDI_ESCAPE                         EpiWddmEscape;
DXGKDDI_COLLECTDBGINFO                 EpiWddmCollectDbgInfo;
DXGKDDI_SETVIDPNSOURCEADDRESS          EpiWddmSetVidPnSourceAddress;
DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY  EpiWddmSetVidPnSourceAddressMpo;
DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2 EpiWddmSetVidPnSourceAddressMpo2;
DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 EpiWddmSetVidPnSourceAddressMpo3;
DXGKDDI_UPDATEMONITORLINKINFO                       EpiWddmUpdateMonitorLinkInfo;
DXGKDDI_SETPALETTE                     EpiWddmSetPalette;
DXGKDDI_GETNODEMETADATA                EpiWddmGetNodeMetadata;
DXGKDDI_COMMITVIDPN                    EpiWddmCommitVidPn;
DXGKDDI_QUERYDEPENDENTENGINEGROUP      EpiWddmQueryDependentEngineGroup;
DXGKDDI_QUERYENGINESTATUS              EpiWddmQueryEngineStatus;
DXGKDDI_RESETENGINE                    EpiWddmResetEngine;
DXGKDDI_CANCELCOMMAND                  EpiWddmCancelCommand;
DXGKDDISETPOWERCOMPONENTFSTATE         EpiWddmSetPowerComponentFState;
DXGKDDIPOWERRUNTIMECONTROLREQUEST      EpiWddmPowerRuntimeControlRequest;
DXGKDDI_CALIBRATEGPUCLOCK              EpiWddmCalibrateGpuClock;
DXGKDDI_SETSTABLEPOWERSTATE            EpiWddmSetStablePowerState;
DXGKDDI_NOTIFY_ACPI_EVENT              EpiWddmNotifyAcpiEvent;
DXGKDDI_CONTROL_ETW_LOGGING            EpiWddmControlEtwLogging;
DXGKDDI_FORMATHISTORYBUFFER            EpiWddmFormatHistoryBuffer;
DXGKDDI_CREATEPROCESS                  EpiWddmCreateProcess;
DXGKDDI_DESTROYPROCESS                 EpiWddmDestroyProcess;
DXGKDDI_GETROOTPAGETABLESIZE           EpiWddmGetRootPageTableSize;
DXGKDDI_SETROOTPAGETABLE               EpiWddmSetRootPageTable;
DXGKDDI_SUBMITCOMMANDVIRTUAL           EpiWddmSubmitCommandVirtual;

// ---- worker ----

#include "wddm/fence_report.inc"

static BOOLEAN EpiWddmNotifySync(_In_opt_ PVOID Context)   // DIRQL, synchronized with the ISR
{
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    const UINT node = (W->Notify.InterruptType == DXGK_INTERRUPT_DMA_PREEMPTED)
        ? W->Notify.DmaPreempted.NodeOrdinal
        : W->Notify.DmaCompleted.NodeOrdinal;
    if (node < EPI_WDDM_NODES && (InterlockedCompareExchange(&W->ResetNodeMask, 0, 0) & (LONG)(1u << node)))
    {
        return FALSE;
    }
    EpiFenceFinalize(W);
    W->Dxgk->DxgkCbNotifyInterrupt(W->Dxgk->DeviceHandle, &W->Notify);
    return W->Dxgk->DxgkCbQueueDpc(W->Dxgk->DeviceHandle);
}

static VOID EpiWddmNotify(_Inout_ EPI_WDDM* W)
{
    BOOLEAN ret = FALSE;
    const NTSTATUS st = W->Dxgk->DxgkCbSynchronizeExecution(W->Dxgk->DeviceHandle, EpiWddmNotifySync, W, 0, &ret);
    if (!NT_SUCCESS(st)) { EPI_COUNT(W, NotifyFail); }
}

static BOOLEAN EpiWorkerCannotRecover(_In_ const EPI_WDDM* W)
{
    if (InterlockedCompareExchange(const_cast<volatile LONG*>(&W->Exit), 0, 0) != 0) { return TRUE; }
    if (W->Bdd != NULL)
    {
        const EPI_POFX_STATE* pofx = &W->Bdd->EpiDsiMut()->Pofx;
        if (pofx->FState[EPI_POFX_COMP_G0MD] != 0u || pofx->TeardownPrepared != 0u) { return TRUE; }
    }
    return FALSE;
}

static BOOLEAN EpiW5CanAutoRecover(_In_ const EPI_WDDM* W)
{
    return (InterlockedCompareExchange(const_cast<volatile LONG*>(&W->ResetState), 0, 0) == EpiRunning &&
            !EpiWorkerCannotRecover(W)) ? TRUE : FALSE;
}

#define EPI_WORKER_CANNOT_RECOVER(W) EpiWorkerCannotRecover((W))
static NTSTATUS EpiWarmRestartFromWorker(_Inout_ EPI_WDDM* W, _Out_opt_ NTSTATUS* OutWarmStatus);

#include "wddm/paging.inc"
#include "wddm/queue.inc"
#include "wddm/scanout_worker.inc"
#include "wddm/lifecycle.inc"
#include "wddm/adapter.inc"
#include "wddm/objects.inc"
#include "wddm/submission.inc"
#include "wddm/reset.inc"
#include "wddm/control.inc"
#include "wddm/process.inc"
#include "wddm/display.inc"
// ---- DriverEntry (RosKmdGlobal.cpp) ----

#pragma code_seg(push)
#pragma code_seg("PAGE")

NTSTATUS EpiWddmDriverEntry(_In_ DRIVER_OBJECT* pDriverObject, _In_ UNICODE_STRING* pRegistryPath)
{
    PAGED_CODE();
    DRIVER_INITIALIZATION_DATA d;
    RtlZeroMemory(&d, sizeof(d));
    d.Version = EpiWddmDdiVersionFor(g_EpiWddmProfile);
    g_EpiUseMpo3 = (EpiWddmVersionFor(g_EpiWddmProfile) >= DXGKDDI_WDDMv2_3) ? TRUE : FALSE;

    // Shared with the display-only mode (bdd_ddi.cxx).
    d.DxgkDdiAddDevice = BddDdiAddDevice;
    d.DxgkDdiStartDevice = BddDdiStartDevice;
    d.DxgkDdiStopDevice = BddDdiStopDevice;
    d.DxgkDdiRemoveDevice = BddDdiRemoveDevice;
    d.DxgkDdiDispatchIoRequest = BddDdiDispatchIoRequest;
    d.DxgkDdiInterruptRoutine = BddDdiInterruptRoutine;
    d.DxgkDdiDpcRoutine = BddDdiDpcRoutine;
    d.DxgkDdiQueryChildRelations = EpiWddmQueryChildRelations;
    d.DxgkDdiQueryChildStatus = EpiWddmQueryChildStatus;
    d.DxgkDdiQueryDeviceDescriptor = EpiWddmQueryDeviceDescriptor;
    d.DxgkDdiSetPowerState = EpiWddmSetPowerState;
    d.DxgkDdiResetDevice = BddDdiResetDevice;
    d.DxgkDdiUnload = BddDdiUnload;
    d.DxgkDdiQueryInterface = BddDdiQueryInterface;
    d.DxgkDdiControlInterrupt = EpiWddmControlInterrupt;   // CRTC_VSYNC / CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 in full mode
    d.DxgkDdiSetPointerPosition = EpiWddmSetPointerPosition;
    d.DxgkDdiSetPointerShape = EpiWddmSetPointerShape;
    d.DxgkDdiIsSupportedVidPn = EpiWddmIsSupportedVidPn;
    d.DxgkDdiRecommendFunctionalVidPn = EpiWddmRecommendFunctionalVidPn;
    d.DxgkDdiEnumVidPnCofuncModality = EpiWddmEnumVidPnCofuncModality;
    d.DxgkDdiSetVidPnSourceVisibility = EpiWddmSetVidPnSourceVisibility;
    d.DxgkDdiUpdateActiveVidPnPresentPath = EpiWddmUpdateActiveVidPnPresentPath;
    d.DxgkDdiRecommendMonitorModes = EpiWddmRecommendMonitorModes;
    d.DxgkDdiGetScanLine = EpiWddmGetScanLine;
    d.DxgkDdiQueryVidPnHWCapability = EpiWddmQueryVidPnHWCapability;
    d.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = BddDdiStopDeviceAndReleasePostDisplayOwnership;
    d.DxgkDdiSystemDisplayEnable = BddDdiSystemDisplayEnable;
    d.DxgkDdiSystemDisplayWrite = BddDdiSystemDisplayWrite;

    // Full driver (this file).
    d.DxgkDdiQueryAdapterInfo = EpiWddmQueryAdapterInfo;
    d.DxgkDdiCreateDevice = EpiWddmCreateDevice;
    d.DxgkDdiDestroyDevice = EpiWddmDestroyDevice;
    d.DxgkDdiCreateContext = EpiWddmCreateContext;
    d.DxgkDdiDestroyContext = EpiWddmDestroyContext;
    d.DxgkDdiCreateAllocation = EpiWddmCreateAllocation;
    d.DxgkDdiDestroyAllocation = EpiWddmDestroyAllocation;
    d.DxgkDdiDescribeAllocation = EpiWddmDescribeAllocation;
    d.DxgkDdiGetStandardAllocationDriverData = EpiWddmGetStandardAllocationDriverData;
    d.DxgkDdiOpenAllocation = EpiWddmOpenAllocation;
    d.DxgkDdiCloseAllocation = EpiWddmCloseAllocation;
    d.DxgkDdiRender = EpiWddmRender;
    d.DxgkDdiRenderKm = EpiWddmRenderKm;
    d.DxgkDdiPresent = EpiWddmPresent;
    d.DxgkDdiPatch = EpiWddmPatch;
    d.DxgkDdiSubmitCommand = EpiWddmSubmitCommand;
    d.DxgkDdiBuildPagingBuffer = EpiWddmBuildPagingBuffer;
    d.DxgkDdiPreemptCommand = EpiWddmPreemptCommand;
    d.DxgkDdiQueryCurrentFence = EpiWddmQueryCurrentFence;
    d.DxgkDdiResetFromTimeout = EpiWddmResetFromTimeout;
    d.DxgkDdiRestartFromTimeout = EpiWddmRestartFromTimeout;
    d.DxgkDdiEscape = EpiWddmEscape;
    d.DxgkDdiCollectDbgInfo = EpiWddmCollectDbgInfo;
    d.DxgkDdiGetNodeMetadata = EpiWddmGetNodeMetadata;
    d.DxgkDdiSetPalette = EpiWddmSetPalette;
    d.DxgkDdiSetVidPnSourceAddress = EpiWddmSetVidPnSourceAddress;
    d.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay = EpiWddmSetVidPnSourceAddressMpo;    // section 9.21.94
    d.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay2 = EpiWddmSetVidPnSourceAddressMpo2;
    if (g_EpiUseMpo3 && d.Version >= DXGKDDI_INTERFACE_VERSION_WDDM2_1)
    {
        d.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 = EpiWddmSetVidPnSourceAddressMpo3;
    }
    d.DxgkDdiCommitVidPn = EpiWddmCommitVidPn;

    // W-1b: the rest of the ROS table (section 9.21.74).
    d.DxgkDdiNotifyAcpiEvent = EpiWddmNotifyAcpiEvent;
    d.DxgkDdiControlEtwLogging = EpiWddmControlEtwLogging;
    d.DxgkDdiQueryDependentEngineGroup = EpiWddmQueryDependentEngineGroup;
    d.DxgkDdiQueryEngineStatus = EpiWddmQueryEngineStatus;
    d.DxgkDdiResetEngine = EpiWddmResetEngine;
    d.DxgkDdiCancelCommand = EpiWddmCancelCommand;
    d.DxgkDdiSetPowerComponentFState = EpiWddmSetPowerComponentFState;
    d.DxgkDdiPowerRuntimeControlRequest = EpiWddmPowerRuntimeControlRequest;
    d.DxgkDdiSubmitCommandVirtual = EpiWddmSubmitCommandVirtual;
    d.DxgkDdiCreateProcess = EpiWddmCreateProcess;
    d.DxgkDdiDestroyProcess = EpiWddmDestroyProcess;
    d.DxgkDdiCalibrateGpuClock = EpiWddmCalibrateGpuClock;
    d.DxgkDdiSetStablePowerState = EpiWddmSetStablePowerState;
    d.DxgkDdiQueryDiagnosticTypesSupport = EpiWddmQueryDiagnosticTypesSupport;   // WDDM 2.4 (section 9.21.81)
    d.DxgkDdiControlDiagnosticReporting = EpiWddmControlDiagnosticReporting;
    d.DxgkDdiBeginExclusiveAccess = EpiWddmBeginExclusiveAccess;                 // WDDM 2.4 (section 9.21.83)
    d.DxgkDdiEndExclusiveAccess = EpiWddmEndExclusiveAccess;
    d.DxgkDdiSetVirtualMachineData = EpiWddmSetVirtualMachineData;               // WDDM 2.4 (section 9.21.84)
    if (g_EpiWddmProfile != EPI_WDDM_PROFILE_V13)
    {
        d.DxgkDdiFormatHistoryBuffer = EpiWddmFormatHistoryBuffer;   // COS
        if (d.Version >= DXGKDDI_INTERFACE_VERSION_WDDM2_1)
        {
            d.DxgkDdiUpdateMonitorLinkInfo = EpiWddmUpdateMonitorLinkInfo;
        }
    }
    if (g_EpiWddmProfile == EPI_WDDM_PROFILE_GPUMMU)
    {
        d.DxgkDdiGetRootPageTableSize = EpiWddmGetRootPageTableSize; // COS with COS_GPUVA_SUPPORT
        d.DxgkDdiSetRootPageTable = EpiWddmSetRootPageTable;
    }

    return DxgkInitialize(pDriverObject, pRegistryPath, &d);
}

#pragma code_seg(pop)
