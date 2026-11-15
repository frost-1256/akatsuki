// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - W-1: full WDDM driver mode (G0_GPU_SURVEY sections 9.21.72 and 9.21.74).
//
// Portions derived from the render-only sample (roskmd: RosKmdGlobal.cpp, RosKmdAdapter.cpp, RosKmdDevice.cpp,
// RosKmdContext.cpp) and the compute-only sample (coskmd: CosKmdAdapter.cpp, CosKmdGlobal.cpp; the WDDM 2.x caps,
// QUERYSEGMENT4 and the GpuMmu DDI shapes) in microsoft/graphics-driver-samples (commit de4a216):
//   Copyright (c) Microsoft Corporation. MIT License (full text in LICENSE-ROS-MIT.txt).
// Changes from ROS: VC4 hardware, WPP tracing, ACPI and power components removed; one adapter object (the
// existing BASIC_DISPLAY_DRIVER) keeps the display side; private data checked before use; the CPU engine
// reports preemption at DMA buffer boundaries; a flip is shown by copying the primary to the UEFI framebuffer.
// W-1b: profiles (EpiWddmProfile); paging operations are recorded as variable-length records and run in order by
// the worker, including page table updates; the GpuMmu of profile 2 is walked by the CPU (driver-private format).
//
// GPU MMIO stays on the GPU owner thread; opt-in W-2b requests borrow this worker's resident root/data.

#include "BDD.hxx"
#include "epi_wddm.hxx"

#define EPI_WDDM_TAG 'dWpE'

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

typedef struct _EPI_DMA_SUB
{
    LIST_ENTRY Entry;
    PUCHAR     Buffer;
    ULONG      Size;
    ULONG      Start, End;
    UINT       Fence;
    ULONG      Kind;
    BOOLEAN    Paging;
    UINT       RootSeg;          // root page table of the context (profile 2), copied at submission
    ULONGLONG  RootOffset;
    ULONGLONG  RootGeneration;
} EPI_DMA_SUB;

// Paging buffer records (written by EpiWddmBuildPagingBuffer, run by EpiWddmRunPaging). Bytes includes the
// header and is a multiple of 8.
#define EPI_PREC_OP   1          // EPI_PAGING_REC + DXGKARG_BUILDPAGINGBUFFER (FILL, TRANSFER, FILL/TRANSFER_VIRTUAL)
#define EPI_PREC_PTE  2          // EPI_PTE_REC + DXGK_PTE[Repeat ? 1 : Count], converted to descriptors when run
typedef struct _EPI_PAGING_REC
{
    ULONG Kind;
    ULONG Bytes;
} EPI_PAGING_REC;

typedef struct _EPI_PTE_REC
{
    EPI_PAGING_REC H;
    ULONGLONG*     Table;        // CPU address of the page table (CPU_VIRTUAL update mode), 8-byte descriptors
    ULONG          Start, Count;
    ULONG          Repeat, Level;
} EPI_PTE_REC;

#define EPI_PREC_ALIGN(n) (((n) + 7u) & ~7u)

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
} EPI_WDDM_DEVICE;

typedef struct _EPI_WDDM_CONTEXT
{
    ULONG            Magic;
    EPI_WDDM_DEVICE* Dev;
    UINT             Node;
    HANDLE           hRtContext;
    DXGK_CREATECONTEXTFLAGS Flags;
    UINT             RootSeg;      // SetRootPageTable (profile 2), under QueueLock
    ULONGLONG        RootOffset;
    UINT             RootEntries;
    ULONGLONG        RootGeneration;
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
    ULONGLONG        ZeroPagePa;                          // section 9.21.95: target of Zero PTEs (read only)
    PFN_NUMBER       Aperture[EPI_WDDM_APERTURE_PAGES];   // DMA buffers are used by CPU address; GpuMmu PTEs use it
    ULONG            Profile;                             // EPI_WDDM_PROFILE_*
    DXGK_WDDMVERSION WddmVersion;
    // One-page MDLs to map system memory pages by PFN (worker only): 0 = destination, 1 = source, 2 = page table.
    PMDL             MapMdl[3];
    // Paging buffers seen by BuildPagingBuffer, by GPU VA (section 9.21.77): SubmitCommandVirtual gives no private
    // data for them, only the GPU VA. Under QueueLock.
    struct { ULONGLONG Gva; PUCHAR Cpu; ULONG Size; } PagingVa[8];
    ULONG            PagingVaNext;
    // CPU engine queue (QueueLock, <= DISPATCH_LEVEL)
    KSPIN_LOCK  QueueLock;
    LIST_ENTRY  Queue;
    LIST_ENTRY  Free;
    EPI_DMA_SUB Subs[EPI_WDDM_QUEUE_LENGTH];
    BOOLEAN     PreemptPending;
    UINT        PreemptFence;
    LONG        ResetEpoch;
    volatile LONG LastDoneFence;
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
        UINT     Source;
        UINT     Segment;
        LONGLONG Address;
        ULONG    Width, Height, Pitch;
    } Flip;
    LONG   ScanDoneSeq;
    KEVENT ScanLock;             // synchronization event used as a PASSIVE_LEVEL mutex: scanout vs CommitVidPn
    // Diagnostics
    EPI_WDDM_TRACE T;
    EPI_WDDM_ROOT_STATE RootState; // QueueLock; generation increments on every SetRoot
    ULONGLONG W2TestedGeneration;
    volatile LONG  Changes;
    // Section 9.21.95: the page behind Zero PTEs. The structure is larger than a page, so ExAllocatePool2 returns
    // it page aligned, and this member is page aligned inside it.
    DECLSPEC_ALIGN(PAGE_SIZE) UCHAR ZeroPage[PAGE_SIZE];
};

// One serialized WDDM worker submits; the GPU owner polls in its P-1/P-2 loop.
// Holding the worker keeps paging updates/fences behind this job until GPU detach.
static KSPIN_LOCK g_W2Lock=0;
static BOOLEAN g_W2Open=FALSE, g_W2Taken=FALSE;
struct EPI_W2_REQUEST { EPI_W2B_JOB Job; KEVENT Done; };
static EPI_W2_REQUEST* g_W2Request=NULL;
VOID EpiW2bOpen()
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    g_W2Open=TRUE; KeReleaseSpinLock(&g_W2Lock,irql);
}
BOOLEAN EpiW2bTake(EPI_W2B_JOB* Job)
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    const BOOLEAN take=g_W2Open && g_W2Request!=NULL && !g_W2Taken;
    if (take) { *Job=g_W2Request->Job; g_W2Taken=TRUE; }
    KeReleaseSpinLock(&g_W2Lock,irql); return take;
}
VOID EpiW2bComplete(const EPI_W2B_JOB* Job)
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    if (g_W2Request!=NULL && g_W2Taken)
    {
        g_W2Request->Job=*Job;
        KeSetEvent(&g_W2Request->Done,0,FALSE);
        g_W2Request=NULL; g_W2Taken=FALSE;
    }
    KeReleaseSpinLock(&g_W2Lock,irql);
}
VOID EpiW2bClose()
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    g_W2Open=FALSE;
    if (g_W2Request!=NULL)
    {
        g_W2Request->Job.Status=STATUS_DEVICE_NOT_READY;
        KeSetEvent(&g_W2Request->Done,0,FALSE);
        g_W2Request=NULL; g_W2Taken=FALSE;
    }
    KeReleaseSpinLock(&g_W2Lock,irql);
}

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
        EpiW3bIsr(Result, T0);   // W-3b-1: report the in-flight fence if the fence page shows it written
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

// DRIVERCAPS.WDDMVersion (sections 9.21.81 to 9.21.86). With 2.4 or later, dxgkrnl ends StartDevice with
// STATUS_NOT_SUPPORTED after the monitor arrives, before GPU virtualization, with no DDI called and no triage reason
// (v96 to v101). 2.3 with the 2.6 DDI table starts and publishes the adapter, so profiles 1 and 2 report 2.3 for now.
static DXGK_WDDMVERSION EpiWddmVersionFor(ULONG Profile)
{
    if (g_EpiWddmVersionOverride != 0) { return (DXGK_WDDMVERSION)g_EpiWddmVersionOverride; }
    return (Profile == EPI_WDDM_PROFILE_V13) ? DXGKDDI_WDDMv1_3 : DXGKDDI_WDDMv2_3;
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

static BOOLEAN EpiWddmNotifySync(_In_opt_ PVOID Context)   // DIRQL, synchronized with the ISR
{
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    W->Dxgk->DxgkCbNotifyInterrupt(W->Dxgk->DeviceHandle, &W->Notify);
    return W->Dxgk->DxgkCbQueueDpc(W->Dxgk->DeviceHandle);
}

static VOID EpiWddmNotify(_Inout_ EPI_WDDM* W)
{
    BOOLEAN ret = FALSE;
    const NTSTATUS st = W->Dxgk->DxgkCbSynchronizeExecution(W->Dxgk->DeviceHandle, EpiWddmNotifySync, W, 0, &ret);
    if (!NT_SUCCESS(st)) { EPI_COUNT(W, NotifyFail); }
}

// Section 9.21.93: maps [Offset, Offset + Size) of the aperture segment through its PFN table (MAP_APERTURE_SEGMENT).
// Returns NULL when out of range or a page is not mapped; otherwise *pMdl and *pBase are freed by EpiUnmapAperture.
static PUCHAR EpiMapAperture(_In_ EPI_WDDM* W, LONGLONG Offset, SIZE_T Size, _Out_ PMDL* pMdl, _Out_ PVOID* pBase)
{
    *pMdl = NULL;
    *pBase = NULL;
    const ULONGLONG total = (ULONGLONG)EPI_WDDM_APERTURE_PAGES * PAGE_SIZE;
    if (Offset < 0 || Size == 0 || (ULONGLONG)Offset > total || Size > total - (ULONGLONG)Offset) { return NULL; }
    const SIZE_T first = (SIZE_T)Offset / PAGE_SIZE;
    const SIZE_T inPage = (SIZE_T)Offset % PAGE_SIZE;
    PMDL mdl = IoAllocateMdl(NULL, (ULONG)(inPage + Size), FALSE, FALSE, NULL);
    if (mdl == NULL) { return NULL; }
    const SIZE_T pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(0, inPage + Size);
    PPFN_NUMBER pfn = MmGetMdlPfnArray(mdl);
    for (SIZE_T i = 0; i < pages; ++i)
    {
        pfn[i] = W->Aperture[first + i];
        if (pfn[i] == 0) { IoFreeMdl(mdl); EPI_COUNT(W, ApMapFail); return NULL; }
    }
    mdl->MdlFlags |= MDL_PAGES_LOCKED;   // VidMm keeps resident aperture pages locked
    PVOID va = MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE, HighPagePriority | MdlMappingNoExecute);
    if (va == NULL) { IoFreeMdl(mdl); EPI_COUNT(W, ApMapFail); return NULL; }
    EPI_COUNT(W, ApMapOk);
    *pMdl = mdl;
    *pBase = va;
    return static_cast<PUCHAR>(va) + inPage;
}

static VOID EpiUnmapAperture(_In_opt_ PMDL Mdl, _In_opt_ PVOID Base)
{
    if (Mdl == NULL) { return; }
    MmUnmapLockedPages(Base, Mdl);
    IoFreeMdl(Mdl);
}

// One side of a paging TRANSFER: video memory segment, aperture segment or system memory (MDL). Returns NULL when
// out of range. *pApMdl / *pApBase are set for the aperture (EpiUnmapAperture).
static PUCHAR EpiWddmXferSide(_In_ EPI_WDDM* W, UINT Segment, LONGLONG Address, _In_opt_ MDL* Mdl, UINT MdlOffset,
                              SIZE_T Size, _Inout_ PMDL* pUnmapMdl, _Inout_ PVOID* pUnmapVa, _Inout_ PMDL* pApMdl,
                              _Inout_ PVOID* pApBase)
{
    if (Segment == EPI_WDDM_SEG_VIDMEM)
    {
        if (Address < 0 || (ULONGLONG)Address > W->VidMemSize || Size > W->VidMemSize - (SIZE_T)Address) { return NULL; }
        return W->VidMem + Address;
    }
    if (Segment == EPI_WDDM_SEG_APERTURE) { return EpiMapAperture(W, Address, Size, pApMdl, pApBase); }
    if (Segment != 0 || Mdl == NULL) { return NULL; }
    const SIZE_T off = (SIZE_T)MdlOffset * PAGE_SIZE;
    const SIZE_T bytes = MmGetMdlByteCount(Mdl);
    if (off > bytes || Size > bytes - off) { return NULL; }
    const BOOLEAN wasMapped = (Mdl->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)) ? TRUE : FALSE;
    PUCHAR va = static_cast<PUCHAR>(MmGetSystemAddressForMdlSafe(Mdl, HighPagePriority | MdlMappingNoExecute));
    if (va == NULL) { return NULL; }
    if (!wasMapped) { *pUnmapMdl = Mdl; *pUnmapVa = va; }
    return va + off;
}

// ---- emulated GpuMmu (profile 2): CPU access to the pages a DXGK_PTE points at ----

// Maps one page. Segment 0: system memory, Address is the physical address. Aperture: offset into the aperture
// (its PFN table). Video memory: offset into the segment. *pMapped is TRUE when EpiUnmapPage must be called.
static PUCHAR EpiMapPage(_Inout_ EPI_WDDM* W, ULONG Slot, UINT Segment, ULONGLONG Address, _Out_ BOOLEAN* pMapped)
{
    *pMapped = FALSE;
    const ULONGLONG page = Address & ~(ULONGLONG)(PAGE_SIZE - 1);
    PFN_NUMBER pfn = 0;
    if (Segment == EPI_WDDM_SEG_VIDMEM)
    {
        if (page >= W->VidMemSize) { return NULL; }
        return W->VidMem + page;
    }
    if (Segment == EPI_WDDM_SEG_APERTURE)
    {
        const ULONGLONG idx = page / PAGE_SIZE;
        if (idx >= EPI_WDDM_APERTURE_PAGES) { return NULL; }
        pfn = W->Aperture[idx];
    }
    else if (Segment == 0)
    {
        pfn = (PFN_NUMBER)(page / PAGE_SIZE);
    }
    if (pfn == 0 || Slot >= RTL_NUMBER_OF(W->MapMdl) || W->MapMdl[Slot] == NULL) { return NULL; }
    PMDL mdl = W->MapMdl[Slot];
    MmInitializeMdl(mdl, NULL, PAGE_SIZE);
    MmGetMdlPfnArray(mdl)[0] = pfn;
    mdl->MdlFlags |= MDL_PAGES_LOCKED;   // VidMm keeps page tables and resident allocations locked
    PUCHAR va = static_cast<PUCHAR>(MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE,
                                                                  HighPagePriority | MdlMappingNoExecute));
    if (va == NULL) { return NULL; }
    *pMapped = TRUE;
    return va;
}

static VOID EpiUnmapPage(_Inout_ EPI_WDDM* W, ULONG Slot, _In_ PUCHAR Va, BOOLEAN Mapped)
{
    if (Mapped) { MmUnmapLockedPages(reinterpret_cast<PVOID>(reinterpret_cast<ULONG_PTR>(Va)&~(ULONG_PTR)(PAGE_SIZE-1)), W->MapMdl[Slot]); }
}

// Section 9.21.95: maps the page of a physical address (the video memory segment through its own mapping).
// Returns the page start.
static PUCHAR EpiMapPa(_Inout_ EPI_WDDM* W, ULONG Slot, ULONGLONG Pa, _Out_ BOOLEAN* pMapped)
{
    const ULONGLONG base = (ULONGLONG)W->VidMemPa.QuadPart;
    if (Pa >= base && Pa - base < W->VidMemSize) { return EpiMapPage(W, Slot, EPI_WDDM_SEG_VIDMEM, Pa - base, pMapped); }
    return EpiMapPage(W, Slot, 0, Pa, pMapped);
}

// Section 9.21.95: the physical address of a DXGK_PTE target. 0 when there is none.
static ULONGLONG EpiPtePa(_Inout_ EPI_WDDM* W, UINT Segment, ULONGLONG Address)
{
    if (Segment == 0) { EPI_COUNT(W, PtSys); return Address; }
    if (Segment == EPI_WDDM_SEG_VIDMEM)
    {
        if (Address >= W->VidMemSize) { return 0; }
        EPI_COUNT(W, PtVidMem);
        return (ULONGLONG)W->VidMemPa.QuadPart + Address;
    }
    if (Segment == EPI_WDDM_SEG_APERTURE)
    {
        const ULONGLONG idx = Address / PAGE_SIZE;
        if (idx >= EPI_WDDM_APERTURE_PAGES || W->Aperture[idx] == 0) { return 0; }
        EPI_COUNT(W, PtAperture);
        return ((ULONGLONG)W->Aperture[idx] << PAGE_SHIFT) | (Address & (PAGE_SIZE - 1));
    }
    return 0;
}

// Section 9.21.95: DXGK_PTE -> stage 1 descriptor. Level 0 is the leaf (page descriptor), the others hold tables.
static ULONGLONG EpiPteToDesc(_Inout_ EPI_WDDM* W, const DXGK_PTE& e, ULONG Level)
{
    if (!e.Valid) { EPI_COUNT(W, PtInvalid); return 0; }
    if (Level != 0)
    {   // Page tables are in system memory (PageTableSegmentId 0).
        const ULONGLONG pa = EpiPtePa(W, (UINT)e.Segment, e.PageTableAddress << PAGE_SHIFT);
        if (pa == 0 || pa>=(1ULL<<36) || (pa&(PAGE_SIZE-1))!=0) { EPI_COUNT(W, PtPaBad); return 0; }
        EPI_COUNT(W, PtTable);
        return (pa & EPI_LPAE_PA_MASK) | EPI_LPAE_VALID | EPI_LPAE_NSTABLE;
    }
    ULONGLONG pa;
    BOOLEAN readOnly = e.ReadOnly ? TRUE : FALSE;
    if (e.Zero)
    {
        EPI_COUNT(W, PtZero);
        pa = W->ZeroPagePa;
        readOnly = TRUE;
    }
    else
    {
        pa = EpiPtePa(W, (UINT)e.Segment, e.PageAddress << PAGE_SHIFT);
    }
    if (pa == 0 || pa>=(1ULL<<36) || (pa&(PAGE_SIZE-1))!=0) { EPI_COUNT(W, PtPaBad); return 0; }
    EPI_COUNT(W, PtPage);
    ULONGLONG d = (pa & EPI_LPAE_PA_MASK) | EPI_LPAE_VALID | EPI_LPAE_NS | EPI_LPAE_AP_EL0 | EPI_LPAE_SH_OUTER |
                  EPI_LPAE_AF | EPI_LPAE_NG;   // AttrIndx 0
    if (readOnly) { d |= EPI_LPAE_AP_RO; }
    if (e.NoExecute) { d |= EPI_LPAE_PXN | EPI_LPAE_UXN; }
    return d;
}

// Walks the root of the submission down to the leaf for Va and maps the data page (slot Slot). Returns the CPU
// address of Va itself.
static PUCHAR EpiVaMap(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, ULONGLONG Va, ULONG Slot,
                       _Out_ BOOLEAN* pMapped, ULONGLONG* Leaf=NULL)
{
    *pMapped = FALSE;
    // Section 9.21.95: the root is in system memory (segment 0, SegmentOffset = physical address); every level
    // below holds physical addresses, as the SMMU walks them.
    ULONGLONG pa = S->RootOffset;
    LONG level = EPI_PT_LEVELS - 1;
    if ((Va >> EPI_GPUVA_BITS) == 0 && S->RootSeg == 0 && pa != 0)
    {
        for (; level >= 0; --level)
        {
            const ULONG idx = (ULONG)(Va >> EPI_PT_SHIFT_AT(level)) & (EPI_PT_ENTRIES_AT(level) - 1);
            BOOLEAN m = FALSE;
            PUCHAR table = EpiMapPa(W, 2, pa, &m);
            if (table == NULL) { EPI_COUNT(W, VaMapFail); break; }
            const ULONGLONG e = reinterpret_cast<const ULONGLONG*>(table + (pa & (PAGE_SIZE - 1)))[idx];
            EpiUnmapPage(W, 2, table, m);
            if (e == 0) { break; }
            if ((e & 3) != EPI_LPAE_VALID) { EPI_COUNT(W, WalkBadDesc); break; }
            if (level==0 && Leaf!=NULL) { *Leaf=e; }
            pa = e & EPI_LPAE_PA_MASK;
        }
        if (level < 0)
        {
            PUCHAR page = EpiMapPa(W, Slot, pa, pMapped);
            if (page != NULL) { return page + (Va & (PAGE_SIZE - 1)); }
            EPI_COUNT(W, VaMapFail);
        }
    }
    EPI_COUNT(W, VaWalkFail);
    InterlockedExchange(&EPI_T(W, LastWalkVaLow), (LONG)(ULONG)Va);
    InterlockedExchange(&EPI_T(W, LastWalkVaHigh), (LONG)(ULONG)(Va >> 32));
    InterlockedExchange(&EPI_T(W, LastWalkLevel), level);
    return NULL;
}

// Called only by the paging worker, while S's resident root/data are still owned
// by the submission. No fence is reported until the GPU has returned/detached.
static VOID EpiW2Transaction(EPI_WDDM* W,const EPI_DMA_SUB* S,ULONGLONG Va)
{
    if (W->T.W2Disabled) { return; }
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    const BOOLEAN ready=g_W2Open && g_W2Request==NULL;
    KeReleaseSpinLock(&g_W2Lock,irql);
    if (!ready || S->RootSeg!=0 || S->RootOffset==0 || (S->RootOffset&511)!=0 ||
        S->RootOffset>=(1ULL<<36) || (Va&3)!=0 || Va>=(1ULL<<36)) { return; }
    BOOLEAN mapped=FALSE; ULONGLONG leaf=0; PUCHAR target=NULL; ULONG saved=0;
    if (Va!=0)
    {
        if (W->W2TestedGeneration==S->RootGeneration) { return; }
        target=EpiVaMap(W,S,Va,0,&mapped,&leaf);
        if (target==NULL) { return; }
        if (leaf&EPI_LPAE_AP_RO) { EpiUnmapPage(W,0,target,mapped); return; }
        saved=*reinterpret_cast<ULONG*>(target);
        // Clean the entire containing cache line/page before device ownership.
        EpiW2Cache(reinterpret_cast<PVOID>(reinterpret_cast<ULONG_PTR>(target)&~(ULONG_PTR)(PAGE_SIZE-1)),PAGE_SIZE,FALSE);
    }
    EPI_W2_REQUEST request={}; KeInitializeEvent(&request.Done,NotificationEvent,FALSE);
    request.Job.RootPa=S->RootOffset; request.Job.Generation=S->RootGeneration;
    request.Job.GpuVa=Va; request.Job.Pattern=saved^0x57324231UL;
    request.Job.Status=STATUS_PENDING;
    KeAcquireSpinLock(&g_W2Lock,&irql);
    const BOOLEAN queued=g_W2Open && g_W2Request==NULL;
    if (queued) { g_W2Request=&request; g_W2Taken=FALSE; }
    KeReleaseSpinLock(&g_W2Lock,irql);
    if (queued)
    {
        EPI_COUNT(W,W2Attempts);
        // No timeout may release a root still referenced by hardware. The GPU
        // owner bounds execution and closes pending jobs after SMMU detach.
        KeWaitForSingleObject(&request.Done,Executive,KernelMode,FALSE,NULL);
        if (target!=NULL)
        {
            EpiW2Cache(reinterpret_cast<PVOID>(reinterpret_cast<ULONG_PTR>(target)&~(ULONG_PTR)(PAGE_SIZE-1)),PAGE_SIZE,TRUE);
            if (NT_SUCCESS(request.Job.Status) && *reinterpret_cast<volatile ULONG*>(target)==request.Job.Pattern)
            { request.Job.Checks|=8; }
            else if (NT_SUCCESS(request.Job.Status)) { request.Job.Status=STATUS_DATA_ERROR; }
            *reinterpret_cast<ULONG*>(target)=saved;
            EpiW2Cache(target,sizeof(ULONG),FALSE);
        }
        W->T.W2Last=request.Job;
        if (Va!=0) { W->T.W2LastWrite=request.Job; }
        if (NT_SUCCESS(request.Job.Status))
        {
            EPI_COUNT(W,W2Good);
            if (Va!=0) { EPI_COUNT(W,W2WritesGood); W->W2TestedGeneration=S->RootGeneration; }
        }
        else { InterlockedExchange(&EPI_T(W,W2Disabled),1); }
    }
    if (target!=NULL) { EpiUnmapPage(W,0,target,mapped); }
}

static VOID EpiRunFillVirtual(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _In_ const DXGK_BUILDPAGINGBUFFER_FILLVIRTUAL* F)
{
    ULONGLONG va = F->DestinationVirtualAddress;
    ULONGLONG left = F->FillSizeInBytes;
    if ((va % sizeof(ULONG)) != 0 || (left % sizeof(ULONG)) != 0) { EPI_COUNT(W, PagingError); return; }
    while (left != 0)
    {
        const ULONG chunk = (ULONG)min(left, (ULONGLONG)(PAGE_SIZE - (va & (PAGE_SIZE - 1))));
        BOOLEAN m = FALSE;
        PUCHAR dst = EpiVaMap(W, S, va, 0, &m);
        if (dst == NULL) { EPI_COUNT(W, PagingError); return; }
        ULONG* p = reinterpret_cast<ULONG*>(dst);
        for (ULONG i = 0; i < chunk / sizeof(ULONG); ++i) { p[i] = F->FillPattern; }
        EpiUnmapPage(W, 0, dst - (va & (PAGE_SIZE - 1)), m);
        va += chunk;
        left -= chunk;
    }
    EPI_COUNT(W, VaFills);
    InterlockedExchangeAdd(&EPI_T(W, VaFillKb), (LONG)(F->FillSizeInBytes / 1024));
}

static VOID EpiRunTransferVirtual(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S,
                                  _In_ const DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL* T)
{
    ULONGLONG src = T->SourceVirtualAddress;
    ULONGLONG dst = T->DestinationVirtualAddress;
    ULONGLONG left = T->TransferSizeInBytes;
    while (left != 0)
    {
        ULONGLONG chunk = min(left, (ULONGLONG)(PAGE_SIZE - (src & (PAGE_SIZE - 1))));
        chunk = min(chunk, (ULONGLONG)(PAGE_SIZE - (dst & (PAGE_SIZE - 1))));
        BOOLEAN ms = FALSE, md = FALSE;
        PUCHAR ps = EpiVaMap(W, S, src, 1, &ms);
        PUCHAR pd = (ps != NULL) ? EpiVaMap(W, S, dst, 0, &md) : NULL;
        if (pd != NULL) { RtlCopyMemory(pd, ps, (SIZE_T)chunk); }
        if (pd != NULL) { EpiUnmapPage(W, 0, pd - (dst & (PAGE_SIZE - 1)), md); }
        if (ps != NULL) { EpiUnmapPage(W, 1, ps - (src & (PAGE_SIZE - 1)), ms); }
        if (pd == NULL) { EPI_COUNT(W, PagingError); return; }
        src += chunk;
        dst += chunk;
        left -= chunk;
    }
    EPI_COUNT(W, VaXfers);
    InterlockedExchangeAdd(&EPI_T(W, VaXferKb), (LONG)(T->TransferSizeInBytes / 1024));
}

static VOID EpiRunPteUpdate(_Inout_ EPI_WDDM* W, _In_ const EPI_PTE_REC* R)
{
    const DXGK_PTE* src = reinterpret_cast<const DXGK_PTE*>(R + 1);
    ULONGLONG* dst = R->Table + R->Start;
    if (R->Repeat)
    {
        const ULONGLONG d = EpiPteToDesc(W, src[0], R->Level);
        for (ULONG i = 0; i < R->Count; ++i) { dst[i] = d; }
    }
    else
    {
        for (ULONG i = 0; i < R->Count; ++i) { dst[i] = EpiPteToDesc(W, src[i], R->Level); }
    }
    KeMemoryBarrier();
    EpiW2Cache(R->Table,EPI_PT_BYTES_AT(R->Level),FALSE);
    EPI_COUNT(W,W2CacheCleans);
    InterlockedExchangeAdd(&EPI_T(W, PtEntries), (LONG)R->Count);
}

// Paging buffer: EPI_PAGING_REC records written by EpiWddmBuildPagingBuffer (the ROS scheme, with records).
static VOID EpiWddmRunPaging(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    if (S->End <= S->Start) { return; }   // fence only
    if (S->Kind != EPI_DMA_PAGING || S->Buffer == NULL || S->End > S->Size || (S->Start % 8) != 0)
    {
        EPI_COUNT(W, PagingError);
        const ULONG why = ((S->Kind != EPI_DMA_PAGING) ? 1u : 0u) | ((S->Buffer == NULL) ? 2u : 0u) |
                          ((S->End > S->Size) ? 4u : 0u) | (((S->Start % 8) != 0) ? 8u : 0u);
        InterlockedOr(&EPI_T(W, RunFailWhy), (LONG)why);
        InterlockedExchange(&EPI_T(W, RunFailKind), (LONG)S->Kind);
        InterlockedExchange(&EPI_T(W, RunFailSize), (LONG)S->Size);
        InterlockedExchange(&EPI_T(W, RunFailStart), (LONG)S->Start);
        InterlockedExchange(&EPI_T(W, RunFailEnd), (LONG)S->End);
        return;
    }
    EPI_COUNT(W, PagingBuffers);
    ULONG pos = S->Start;
    while (pos < S->End)
    {
        const EPI_PAGING_REC* h = reinterpret_cast<const EPI_PAGING_REC*>(S->Buffer + pos);
        if (S->End - pos < sizeof(*h) || h->Bytes < sizeof(*h) || h->Bytes > S->End - pos || (h->Bytes % 8) != 0)
        {
            EPI_COUNT(W, PagingError);
            return;
        }
        pos += h->Bytes;
        if (h->Kind == EPI_PREC_PTE)
        {
            const EPI_PTE_REC* r = reinterpret_cast<const EPI_PTE_REC*>(h);
            const ULONG n = r->Repeat ? 1 : r->Count;
            if (h->Bytes < sizeof(*r) + (SIZE_T)n * sizeof(DXGK_PTE)) { EPI_COUNT(W, PagingError); return; }
            EpiRunPteUpdate(W, r);
            continue;
        }
        if (h->Kind != EPI_PREC_OP || h->Bytes < sizeof(*h) + sizeof(DXGKARG_BUILDPAGINGBUFFER))
        {
            EPI_COUNT(W, PagingError);
            return;
        }
        const DXGKARG_BUILDPAGINGBUFFER* op = reinterpret_cast<const DXGKARG_BUILDPAGINGBUFFER*>(h + 1);
        switch (op->Operation)
        {
        case DXGK_OPERATION_FILL:
        {
            const LONGLONG addr = op->Fill.Destination.SegmentAddress.QuadPart;
            const SIZE_T size = op->Fill.FillSize;
            if (op->Fill.Destination.SegmentId == EPI_WDDM_SEG_APERTURE && (size % sizeof(ULONG)) == 0 &&
                (addr % sizeof(ULONG)) == 0)
            {   // Section 9.21.93: shared CPU-visible allocations live in the aperture
                EPI_COUNT(W, ApFill);
                PMDL apMdl;
                PVOID apBase;
                ULONG* p = reinterpret_cast<ULONG*>(EpiMapAperture(W, addr, size, &apMdl, &apBase));
                if (p == NULL) { EPI_COUNT(W, PagingError); break; }
                for (SIZE_T i = 0; i < size / sizeof(ULONG); ++i) { p[i] = op->Fill.FillPattern; }
                EpiUnmapAperture(apMdl, apBase);
                break;
            }
            if (op->Fill.Destination.SegmentId != EPI_WDDM_SEG_VIDMEM || addr < 0 || (size % sizeof(ULONG)) != 0 ||
                (ULONGLONG)addr > W->VidMemSize || size > W->VidMemSize - (SIZE_T)addr || (addr % sizeof(ULONG)) != 0)
            {
                EPI_COUNT(W, PagingError);
                break;
            }
            ULONG* p = reinterpret_cast<ULONG*>(W->VidMem + addr);
            for (SIZE_T i = 0; i < size / sizeof(ULONG); ++i) { p[i] = op->Fill.FillPattern; }
            break;
        }
        case DXGK_OPERATION_TRANSFER:
        {
            // ROS ignores TransferOffset; W-1a does the same and counts the transfers where it is not 0.
            if (op->Transfer.TransferOffset != 0) { EPI_COUNT(W, PagingXferOffset); }
            const SIZE_T size = op->Transfer.TransferSize;
            PMDL unmapMdl[2] = { NULL, NULL };
            PVOID unmapVa[2] = { NULL, NULL };
            PMDL apMdl[2] = { NULL, NULL };
            PVOID apBase[2] = { NULL, NULL };
            if (op->Transfer.Source.SegmentId == EPI_WDDM_SEG_APERTURE ||
                op->Transfer.Destination.SegmentId == EPI_WDDM_SEG_APERTURE) { EPI_COUNT(W, ApXfer); }
            PUCHAR src = EpiWddmXferSide(W, op->Transfer.Source.SegmentId, op->Transfer.Source.SegmentAddress.QuadPart,
                                         op->Transfer.Source.SegmentId == 0 ? op->Transfer.Source.pMdl : NULL,
                                         op->Transfer.MdlOffset, size, &unmapMdl[0], &unmapVa[0], &apMdl[0], &apBase[0]);
            PUCHAR dst = EpiWddmXferSide(W, op->Transfer.Destination.SegmentId,
                                         op->Transfer.Destination.SegmentAddress.QuadPart,
                                         op->Transfer.Destination.SegmentId == 0 ? op->Transfer.Destination.pMdl : NULL,
                                         op->Transfer.MdlOffset, size, &unmapMdl[1], &unmapVa[1], &apMdl[1], &apBase[1]);
            if (src != NULL && dst != NULL) { RtlCopyMemory(dst, src, size); }
            else { EPI_COUNT(W, PagingError); }
            for (ULONG i = 0; i < 2; ++i)
            {
                if (unmapMdl[i] != NULL) { MmUnmapLockedPages(unmapVa[i], unmapMdl[i]); }
                EpiUnmapAperture(apMdl[i], apBase[i]);
            }
            break;
        }
        case DXGK_OPERATION_VIRTUAL_FILL:
            EpiRunFillVirtual(W, S, &op->FillVirtual);
            if (op->FillVirtual.FillSizeInBytes>=sizeof(ULONG))
            { EpiW2Transaction(W,S,op->FillVirtual.DestinationVirtualAddress); }
            break;
        case DXGK_OPERATION_FLUSH_TLB:
        {
            EPI_DMA_SUB flush=*S;
            flush.RootSeg=op->FlushTlb.RootPageTableAddress.SegmentId;
            flush.RootOffset=op->FlushTlb.RootPageTableAddress.SegmentOffset;
            if (flush.RootSeg!=S->RootSeg || flush.RootOffset!=S->RootOffset) { flush.RootGeneration=0; }
            EpiW2Transaction(W,&flush,0);
            break;
        }
        case DXGK_OPERATION_VIRTUAL_TRANSFER:
            EpiRunTransferVirtual(W, S, &op->TransferVirtual);
            break;
        default:
            EPI_COUNT(W, PagingError);   // only the operations above are recorded
            break;
        }
    }
}

static VOID EpiWddmExecute(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    if (S->Paging) { EpiWddmRunPaging(W, S); return; }
    // W-1a: no render commands exist yet (no UMD); render and present DMA buffers complete without work.
    if (S->Kind == EPI_DMA_PRESENT) { EPI_COUNT(W, PresentDone); }
    else { EPI_COUNT(W, RenderDone); }
}

// Section 9.21.97 W-3b-1: DMA_COMPLETED reported from the ISR (DIRQL; ISR calls are serialized, so one static
// notify block is enough; the worker's W->Notify is only used inside DxgkCbSynchronizeExecution).
static DXGKARGCB_NOTIFY_INTERRUPT_DATA g_W3bNotify;
static VOID EpiW3bNotifyIsr(_Inout_ EPI_WDDM* W, UINT Fence)
{
    InterlockedExchange(&W->LastDoneFence, (LONG)Fence);
    RtlZeroMemory(&g_W3bNotify, sizeof(g_W3bNotify));
    g_W3bNotify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
    g_W3bNotify.DmaCompleted.SubmissionFenceId = Fence;
    g_W3bNotify.DmaCompleted.NodeOrdinal = 0;
    g_W3bNotify.DmaCompleted.EngineOrdinal = 0;
    W->Dxgk->DxgkCbNotifyInterrupt(W->Dxgk->DeviceHandle, &g_W3bNotify);
    W->Dxgk->DxgkCbQueueDpc(W->Dxgk->DeviceHandle);
    InterlockedExchange(&EPI_T(W, LastDoneFence), (LONG)Fence);
    EPI_COUNT(W, DmaCompleted);
}
#define EPI_W3_NOTIFY(W, Fence) EpiW3bNotifyIsr((W), (Fence))
// W-3b-2 retires outside the ISR run inside the worker's own adapter synchronization (bdd.cxx withdraws the
// EpiWddmSyncIsr interface before EpiWddmStop, while a drain may still be needed).
#define EPI_W3_SYNC(W, Fn, Ctx) EpiW3Sync((W), (Fn), (Ctx))
#define EPI_W3_WAKE_WORKER(W) KeSetEvent(&(W)->WorkEvent, 0, FALSE)
static NTSTATUS EpiW3Sync(_In_ EPI_WDDM* W, _In_ PKSYNCHRONIZE_ROUTINE Fn, _In_ PVOID Ctx)
{
    BOOLEAN ret = FALSE;
    return W->Dxgk->DxgkCbSynchronizeExecution(W->Dxgk->DeviceHandle, Fn, Ctx, 0, &ret);
}

// Section 9.21.96 W-3a / 9.21.97 W-3b: mailbox, in-flight ring and EpiW3Submit (shared with tools/smmu_test/w3_test.cxx).
#include "epi_w3_worker.inc"

// DISPATCH_LEVEL, from BASIC_DISPLAY_DRIVER::DpcRoutine after DxgkCbNotifyDpc.
VOID EpiWddmDpc()
{
    EpiW3bDpc();
}

static VOID EpiWddmRunQueue(_Inout_ EPI_WDDM* W)
{
    EpiW3Service(W);   // W-3b-2: owner failure / Close / no progress for 1 s drain the in-flight jobs
    for (;;)
    {
        KIRQL irql;
        KeAcquireSpinLock(&W->QueueLock, &irql);
        if (W->PreemptPending)
        {
            // Everything still queued was dropped by EpiWddmPreemptCommand; the buffer that was running (if any)
            // has completed and been reported, so LastDoneFence is the last completed fence.
            const UINT fence = W->PreemptFence;
            W->PreemptPending = FALSE;
            KeReleaseSpinLock(&W->QueueLock, irql);
            EpiW3Drain(W);   // W-3b-2: in-flight jobs are executed (CPU) work; report them before the preemption
            RtlZeroMemory(&W->Notify, sizeof(W->Notify));
            W->Notify.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
            W->Notify.DmaPreempted.PreemptionFenceId = fence;
            W->Notify.DmaPreempted.LastCompletedFenceId = (UINT)W->LastDoneFence;
            EpiWddmNotify(W);
            EPI_COUNT(W, Preempted);
            continue;
        }
        if (IsListEmpty(&W->Queue))
        {
            KeReleaseSpinLock(&W->QueueLock, irql);
            return;
        }
        EPI_DMA_SUB* s = CONTAINING_RECORD(RemoveHeadList(&W->Queue), EPI_DMA_SUB, Entry);
        const LONG epoch = W->ResetEpoch;
        KeReleaseSpinLock(&W->QueueLock, irql);

        EpiWddmExecute(W, s);
        // W-3 opt-in (sections 9.21.96 / 9.21.97): TRUE when the job went in flight; a retire (GPU ISR, owner
        // Complete or drain) reports the fence, not this loop.
        const BOOLEAN byIsr = EpiW3Submit(W, s);

        KeAcquireSpinLock(&W->QueueLock, &irql);
        const BOOLEAN report = (epoch == W->ResetEpoch) ? TRUE : FALSE;   // not after ResetFromTimeout
        const UINT fence = s->Fence;
        InsertTailList(&W->Free, &s->Entry);
        if (report) { InterlockedExchange(&W->LastDoneFence, (LONG)fence); }
        KeReleaseSpinLock(&W->QueueLock, irql);
        if (report && !byIsr)
        {
            RtlZeroMemory(&W->Notify, sizeof(W->Notify));
            W->Notify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
            W->Notify.DmaCompleted.SubmissionFenceId = fence;
            W->Notify.DmaCompleted.NodeOrdinal = 0;
            W->Notify.DmaCompleted.EngineOrdinal = 0;
            EpiWddmNotify(W);
            InterlockedExchange(&EPI_T(W, LastDoneFence), (LONG)fence);
            EPI_COUNT(W, DmaCompleted);
        }
    }
}

// CPU scanout: copy the flipped primary from the video memory segment to the UEFI framebuffer, then let the
// VSync report the new address (the flip completes at the next VSync after the copy).
static VOID EpiWddmScanout(_Inout_ EPI_WDDM* W)
{
    const LONG s1 = ReadAcquire(&W->FlipSeq);
    if ((s1 & 1) != 0 || s1 == W->ScanDoneSeq) { return; }   // writer active: its DPC wakes us again
    const UINT source = W->Flip.Source;
    const UINT segment = W->Flip.Segment;
    const LONGLONG address = W->Flip.Address;
    const ULONG width = W->Flip.Width, height = W->Flip.Height, pitch = W->Flip.Pitch;
    KeMemoryBarrier();
    if (ReadAcquire(&W->FlipSeq) != s1) { return; }
    W->ScanDoneSeq = s1;

    BOOLEAN copied = FALSE;
    const ULONGLONG bytes = (ULONGLONG)pitch * height;
    // Section 9.21.93: a shared CPU-visible primary lives in the aperture segment; map it through the PFN table.
    PMDL apMdl = NULL;
    PVOID apBase = NULL;
    PUCHAR apSrc = NULL;
    if (segment == EPI_WDDM_SEG_APERTURE && width != 0 && height != 0 && pitch >= width * 4ULL && bytes <= MAXULONG)
    {
        apSrc = EpiMapAperture(W, address, (SIZE_T)bytes, &apMdl, &apBase);
        if (apSrc != NULL) { EPI_COUNT(W, ApScan); } else { EPI_COUNT(W, ApScanFail); }
    }
    if (apSrc != NULL || (segment == EPI_WDDM_SEG_VIDMEM && width != 0 && height != 0 && pitch >= width * 4ULL &&
        address >= 0 && (ULONGLONG)address <= W->VidMemSize && bytes <= W->VidMemSize - (SIZE_T)address))
    {
        const LONGLONG t0 = KeQueryPerformanceCounter(NULL).QuadPart;
        KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
        CURRENT_BDD_MODE* m = W->Bdd->EpiModeMut(source);
        if (m != NULL && m->FrameBuffer.Ptr != NULL && m->Flags.FrameBufferIsActive && m->DispInfo.Pitch != 0)
        {
            const ULONG rows = min(height, m->DispInfo.Height);
            ULONG rowBytes = min(width, m->DispInfo.Width) * 4;
            rowBytes = min(rowBytes, m->DispInfo.Pitch);
            const PUCHAR src = (apSrc != NULL) ? apSrc : W->VidMem + address;
            PUCHAR dst = static_cast<PUCHAR>(m->FrameBuffer.Ptr);
            for (ULONG y = 0; y < rows; ++y)
            {
                RtlCopyMemory(dst + (SIZE_T)y * m->DispInfo.Pitch, src + (SIZE_T)y * pitch, rowBytes);
            }
            copied = TRUE;
        }
        KeSetEvent(&W->ScanLock, 0, FALSE);
        if (copied)
        {
            LARGE_INTEGER f;
            const LONGLONG t1 = KeQueryPerformanceCounter(&f).QuadPart;
            const ULONG us = f.QuadPart ? (ULONG)((t1 - t0) * 1000000 / f.QuadPart) : 0;
            if (us > W->T.ScanMaxUs) { InterlockedExchange(&EPI_T(W, ScanMaxUs), (LONG)us); }
        }
    }
    EpiUnmapAperture(apMdl, apBase);
    if (copied) { EPI_COUNT(W, ScanCopies); } else { EPI_COUNT(W, ScanSkipped); }
    InterlockedExchange64(&W->Vsync->CrtcAddress, address);
}

static VOID EpiWddmWriteTrace(_Inout_ EPI_WDDM* W)
{
    HANDLE hParams = NULL;
    HANDLE hDiag = NULL;
    if (!NT_SUCCESS(EpiOpenDiag(W->Pdo, &hParams, &hDiag))) { return; }
    W->T.Writes++;
    W->T.VsyncNotifies = (ULONG)W->Vsync->Notifies;
    EpiWddmCopyIsr(&W->T);
    EpiW3bCopy(&W->T);
    const EPI_WDDM_TRACE copy = W->T;   // counters may move while copying; one write may be slightly stale
    EpiSetValue(hDiag, L"WddmTrace", REG_BINARY, &copy, sizeof(copy));
    ZwFlushKey(hDiag);   // section 9.21.93: keep it across a forced reboot
    ZwClose(hDiag);
    ZwClose(hParams);
}

static KSTART_ROUTINE EpiWddmWorker;
static VOID EpiWddmWorker(_In_ PVOID Context)
{
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    LONG written = -1;
    ULONGLONG lastTrace = 0;
    for (;;)
    {
        LARGE_INTEGER timeout;
        timeout.QuadPart = -10000000LL;   // 1 s
        W->T.WorkerPhase = 0;
        KeWaitForSingleObject(&W->WorkEvent, Executive, KernelMode, FALSE, &timeout);
        if (W->Exit) { break; }
        W->T.WorkerLoops++;
        W->T.WorkerPhase = 1;
        EpiWddmRunQueue(W);
        W->T.WorkerPhase = 2;
        EpiWddmScanout(W);
        const ULONGLONG now = KeQueryInterruptTime();
        if (W->WatchThread == NULL && now - lastTrace >= 10000000ULL)
        {
            lastTrace = now;
            const LONG changes = W->Changes;
            if (changes != written)
            {
                written = changes;
                W->T.WorkerPhase = 3;
                EpiWddmWriteTrace(W);
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// Section 9.21.93: writes the trace once a second, independent of the worker (a hung worker stops its own writes).
static KSTART_ROUTINE EpiWddmWatch;
static VOID EpiWddmWatch(_In_ PVOID Context)
{
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    while (!W->Exit && !W->WatchExit)
    {
        LARGE_INTEGER delay;
        delay.QuadPart = -10000000LL;   // 1 s
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
        if (W->Exit || W->WatchExit) { break; }
        W->T.WatchWrites++;
        EpiWddmWriteTrace(W);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static KDEFERRED_ROUTINE EpiWddmFlipDpc;
static VOID EpiWddmFlipDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID A1, _In_opt_ PVOID A2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(A1);
    UNREFERENCED_PARAMETER(A2);
    EPI_WDDM* W = static_cast<EPI_WDDM*>(Context);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
}

// ---- start / stop ----

NTSTATUS EpiWddmStart(_In_ BASIC_DISPLAY_DRIVER* Bdd, _Outptr_ EPI_WDDM** ppW)
{
    *ppW = NULL;
    EPI_WDDM* W = static_cast<EPI_WDDM*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EPI_WDDM), EPI_WDDM_TAG));
    if (W == NULL) { return STATUS_NO_MEMORY; }
    W->Bdd = Bdd;
    W->Dxgk = Bdd->GetDxgkInterface();
    W->Pdo = Bdd->EpiPdo();
    W->Vsync = Bdd->EpiVsyncMut();
    W->T.Version = 18;
    W->T.Mode = g_EpiWddmMode;
    W->Profile = g_EpiWddmProfile;
    W->WddmVersion = EpiWddmVersionFor(W->Profile);
    W->T.Profile = W->Profile;
    W->T.WddmVersion = (ULONG)W->WddmVersion;
    W->T.PreQaiMask = (ULONG)g_EpiPreQaiMask;
    W->T.PreQaiLast = (ULONG)g_EpiPreQaiLast;
    W->T.DdiVersion = EpiWddmDdiVersionFor(W->Profile);
    const SIZE_T mdlBytes = sizeof(MDL) + sizeof(PFN_NUMBER);
    for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i)
    {
        W->MapMdl[i] = static_cast<PMDL>(ExAllocatePool2(POOL_FLAG_NON_PAGED, mdlBytes, EPI_WDDM_TAG));
        if (W->MapMdl[i] == NULL)
        {
            for (ULONG j = 0; j < i; ++j) { ExFreePoolWithTag(W->MapMdl[j], EPI_WDDM_TAG); }
            ExFreePoolWithTag(W, EPI_WDDM_TAG);
            return STATUS_NO_MEMORY;
        }
    }

    PHYSICAL_ADDRESS low, high, skip;
    low.QuadPart = 0;
    high.QuadPart = -1;
    skip.QuadPart = 0;
    for (SIZE_T size = EPI_WDDM_VIDMEM_MAX; size >= EPI_WDDM_VIDMEM_MIN; size /= 2)
    {
        W->VidMem = static_cast<PUCHAR>(MmAllocateContiguousMemorySpecifyCache(size, low, high, skip, MmCached));
        if (W->VidMem != NULL) { W->VidMemSize = size; break; }
    }
    if (W->VidMem == NULL)
    {
        for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
        ExFreePoolWithTag(W, EPI_WDDM_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(W->VidMem, W->VidMemSize);
    W->VidMemPa = MmGetPhysicalAddress(W->VidMem);
    W->ZeroPagePa = (ULONGLONG)MmGetPhysicalAddress(W->ZeroPage).QuadPart;   // ExAllocatePool2 zeroed it
    EpiW2Cache(W->ZeroPage,PAGE_SIZE,FALSE);
    W->T.ZeroPagePaLow = (ULONG)W->ZeroPagePa;
    W->T.ZeroPagePaHigh = (ULONG)(W->ZeroPagePa >> 32);
    W->T.VidMemBytes = (ULONG)W->VidMemSize;
    W->T.VidMemPaLow = W->VidMemPa.LowPart;
    W->T.VidMemPaHigh = (ULONG)W->VidMemPa.HighPart;

    KeInitializeSpinLock(&W->QueueLock);
    InitializeListHead(&W->Queue);
    InitializeListHead(&W->Free);
    for (ULONG i = 0; i < EPI_WDDM_QUEUE_LENGTH; ++i) { InsertTailList(&W->Free, &W->Subs[i].Entry); }
    KeInitializeEvent(&W->WorkEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&W->ScanLock, SynchronizationEvent, TRUE);
    KeInitializeDpc(&W->FlipDpc, EpiWddmFlipDpc, W);

    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE hThread = NULL;
    NTSTATUS st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, &oa, NULL, NULL, EpiWddmWorker, W);
    if (NT_SUCCESS(st))
    {
        st = ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                       reinterpret_cast<PVOID*>(&W->Thread), NULL);
        if (!NT_SUCCESS(st))
        {
            // The thread runs but cannot be waited for: stop it before freeing anything.
            InterlockedExchange(&W->Exit, 1);
            KeSetEvent(&W->WorkEvent, 0, FALSE);
            ZwWaitForSingleObject(hThread, FALSE, NULL);
        }
        ZwClose(hThread);
    }
    if (NT_SUCCESS(st))
    {   // Optional: without it the worker writes the trace as before.
        HANDLE hWatch = NULL;
        if (NT_SUCCESS(PsCreateSystemThread(&hWatch, THREAD_ALL_ACCESS, &oa, NULL, NULL, EpiWddmWatch, W)))
        {
            PKTHREAD t = NULL;
            if (NT_SUCCESS(ObReferenceObjectByHandle(hWatch, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                                     reinterpret_cast<PVOID*>(&t), NULL)))
            {
                W->WatchThread = t;
            }
            else
            {   // Stop could not wait for it: end it now.
                InterlockedExchange(&W->WatchExit, 1);
                ZwWaitForSingleObject(hWatch, FALSE, NULL);
            }
            ZwClose(hWatch);
        }
    }
    if (!NT_SUCCESS(st))
    {
        MmFreeContiguousMemorySpecifyCache(W->VidMem, W->VidMemSize, MmCached);
        for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
        ExFreePoolWithTag(W, EPI_WDDM_TAG);
        return st;
    }
    *ppW = W;
    InterlockedIncrement(&W->Changes);
    return STATUS_SUCCESS;
}

VOID EpiWddmStop(_Inout_ EPI_WDDM** ppW)
{
    EPI_WDDM* W = *ppW;
    if (W == NULL) { return; }
    InterlockedExchange(&W->Exit, 1);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
    KeWaitForSingleObject(W->Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(W->Thread);
    W->Thread = NULL;
    if (W->WatchThread != NULL)
    {
        KeWaitForSingleObject(W->WatchThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(W->WatchThread);
        W->WatchThread = NULL;
    }
    KeRemoveQueueDpc(&W->FlipDpc);
    KeFlushQueuedDpcs();
    EpiW3ForgetAfterStop();   // the worker is gone
    EpiWddmWriteTrace(W);
    *ppW = NULL;
    MmFreeContiguousMemorySpecifyCache(W->VidMem, W->VidMemSize, MmCached);
    for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
    ExFreePoolWithTag(W, EPI_WDDM_TAG);
}

// ---- adapter DDIs ----

#define EPI_QAI_SMALL(W) do { EpiFail((W), EpiDdiQueryAdapterInfo, STATUS_BUFFER_TOO_SMALL); return STATUS_BUFFER_TOO_SMALL; } while (0)

static VOID EpiSegmentVidMem4(_In_ const EPI_WDDM* W, _Out_ DXGK_SEGMENTDESCRIPTOR4* d)
{
    RtlZeroMemory(d, sizeof(*d));
    d->BaseAddress.QuadPart = 0;
    d->Flags.CpuVisible = TRUE;
    d->Flags.CacheCoherent = TRUE;
    d->Flags.DirectFlip = TRUE;
    d->CpuTranslatedAddress = W->VidMemPa;
    d->Size = W->VidMemSize;
}

static VOID EpiSegmentAperture4(_Out_ DXGK_SEGMENTDESCRIPTOR4* d)
{
    RtlZeroMemory(d, sizeof(*d));
    d->Flags.Aperture = TRUE;
    d->Flags.CacheCoherent = TRUE;
    d->Flags.CpuVisible = TRUE;                      // legacy requirement (ROS); never mapped
    d->BaseAddress.QuadPart = EPI_WDDM_APERTURE_BASE;
    d->CpuTranslatedAddress.QuadPart = (LONGLONG)0xFFFFFFFE00000000ULL;
    d->Size = (SIZE_T)EPI_WDDM_APERTURE_PAGES * PAGE_SIZE;
    d->CommitLimit = d->Size;
}

NTSTATUS APIENTRY EpiWddmQueryAdapterInfo(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_QUERYADAPTERINFO p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL)
    {
        // Before StartDevice (DXGKQAITYPE_WDDMDEVICECAPS is asked after AddDevice): never the display-only caps.
        if ((ULONG)p->Type < 32) { InterlockedOr(&g_EpiPreQaiMask, (LONG)(1u << (ULONG)p->Type)); }
        InterlockedExchange(&g_EpiPreQaiLast, (LONG)p->Type);
        if (p->Type == DXGKQAITYPE_WDDMDEVICECAPS && p->OutputDataSize >= sizeof(DXGK_WDDMDEVICECAPS))
        {
            static_cast<DXGK_WDDMDEVICECAPS*>(p->pOutputData)->WDDMVersion = EpiWddmVersionFor(g_EpiWddmProfile);
            return STATUS_SUCCESS;
        }
        return STATUS_NOT_SUPPORTED;
    }
    EpiDdi(W, EpiDdiQueryAdapterInfo);
    if ((ULONG)p->Type < 32) { InterlockedOr(&EPI_T(W, QaiMask), (LONG)(1u << (ULONG)p->Type)); }
    else if ((ULONG)p->Type < 64) { InterlockedOr(&EPI_T(W, QaiMaskHi), (LONG)(1u << ((ULONG)p->Type - 32))); }
    const BOOLEAN v2 = (W->Profile != EPI_WDDM_PROFILE_V13) ? TRUE : FALSE;
    const BOOLEAN gpuMmu = (W->Profile == EPI_WDDM_PROFILE_GPUMMU) ? TRUE : FALSE;

    switch (p->Type)
    {
    case DXGKQAITYPE_DRIVERCAPS:
    {
        // dxgkrnl passes the DXGK_DRIVERCAPS size of the DDI version given to DxgkInitialize (section 9.21.75),
        // which is smaller than this build's: fill a full copy and return the part that was asked for.
        InterlockedExchange(&EPI_T(W, DriverCapsSize), (LONG)p->OutputDataSize);
        if (p->OutputDataSize < FIELD_OFFSET(DXGK_DRIVERCAPS, WDDMVersion) + sizeof(DXGK_WDDMVERSION)) { EPI_QAI_SMALL(W); }
        DXGK_DRIVERCAPS caps;
        DXGK_DRIVERCAPS* c = &caps;
        RtlZeroMemory(c, sizeof(*c));
        c->HighestAcceptableAddress.QuadPart = -1;
        c->PresentationCaps.SupportSoftwareDeviceBitmaps = TRUE;
        c->PresentationCaps.NoScreenToScreenBlt = TRUE;      // ROS: screen to screen blt is slow
        c->PresentationCaps.NoOverlapScreenBlt = TRUE;
        c->PresentationCaps.MaxTextureWidthShift = 3;        // 16K x 16K redirection bitmaps
        c->PresentationCaps.MaxTextureHeightShift = 3;
        // Flip by MMIO at VSync, at most one pending (ROS). Here the "MMIO" is the CPU scanout copy, and the flip
        // completes when the VSync after the copy reports the new address.
        c->FlipCaps.FlipOnVSyncMmIo = TRUE;
        c->MaxQueuedFlipOnVSync = 1;
        c->FlipCaps.FlipOnVSyncWithNoWait = TRUE;
        c->FlipCaps.FlipIndependent = TRUE;                  // required for WDDM 1.3
        c->SchedulingCaps.MultiEngineAware = 1;
        c->SchedulingCaps.PreemptionAware = 1;
        if (gpuMmu)
        {
            c->MemoryManagementCaps.VirtualAddressingSupported = 1;   // COS with COS_GPUVA_SUPPORT
            c->MemoryManagementCaps.GpuMmuSupported = 1;
        }
        c->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
        c->WDDMVersion = W->WddmVersion;
        c->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
        c->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
        c->SupportNonVGA = TRUE;                             // DxgkDdiStopDeviceAndReleasePostDisplayOwnership
        c->SupportSmoothRotation = TRUE;
        c->SupportPerEngineTDR = TRUE;                       // ROS and COS (QueryEngineStatus, ResetEngine)
        c->SupportDirectFlip = 1;
        // EpiCapsX (section 9.21.85)
        if (g_EpiCapsX & 0x01) { c->MemoryManagementCaps.CrossAdapterResource = 1; }
        if (g_EpiCapsX & 0x02)
        {
            c->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_PRIMITIVE_BOUNDARY;
            c->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DISPATCH_BOUNDARY;
        }
        if (g_EpiCapsX & 0x04) { c->SupportDirectFlip = 0; }
        if (g_EpiCapsX & 0x08) { c->MiscCaps.SupportContextlessPresent = 1; }
        if (g_EpiCapsX & 0x10) { c->SchedulingCaps.MultiEngineAware = 0; c->SchedulingCaps.PreemptionAware = 0; }
        if (g_EpiCapsX & 0x20) { c->SupportSmoothRotation = FALSE; }
        RtlCopyMemory(p->pOutputData, c, min((SIZE_T)p->OutputDataSize, sizeof(*c)));
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_WDDMDEVICECAPS:
    {
        if (p->OutputDataSize < sizeof(DXGK_WDDMDEVICECAPS)) { EPI_QAI_SMALL(W); }
        static_cast<DXGK_WDDMDEVICECAPS*>(p->pOutputData)->WDDMVersion = W->WddmVersion;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYSEGMENT3:
    {
        if (v2) { break; }   // profiles 1 and 2 report QUERYSEGMENT4
        if (p->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT3)) { EPI_QAI_SMALL(W); }
        DXGK_QUERYSEGMENTOUT3* q = static_cast<DXGK_QUERYSEGMENTOUT3*>(p->pOutputData);
        if (q->pSegmentDescriptor == NULL)
        {
            q->NbSegment = 2;
            return STATUS_SUCCESS;
        }
        q->PagingBufferPrivateDataSize = sizeof(EPI_DMABUF_INFO);   // same as DmaBufferPrivateDataSize
        q->PagingBufferSegmentId = EPI_WDDM_SEG_APERTURE;
        q->PagingBufferSize = EPI_WDDM_PAGING_BUFFER_SIZE;
        DXGK_SEGMENTDESCRIPTOR3* d = q->pSegmentDescriptor;
        RtlZeroMemory(&d[0], sizeof(d[0]));
        d[0].Flags.Aperture = TRUE;
        d[0].Flags.CacheCoherent = TRUE;
        d[0].Flags.CpuVisible = TRUE;                      // legacy requirement (ROS); never mapped
        d[0].BaseAddress.QuadPart = EPI_WDDM_APERTURE_BASE;
        d[0].CpuTranslatedAddress.QuadPart = (LONGLONG)0xFFFFFFFE00000000ULL;
        d[0].Size = (SIZE_T)EPI_WDDM_APERTURE_PAGES * PAGE_SIZE;
        d[0].CommitLimit = d[0].Size;
        RtlZeroMemory(&d[1], sizeof(d[1]));
        d[1].BaseAddress.QuadPart = 0;
        d[1].Flags.CpuVisible = TRUE;
        d[1].Flags.CacheCoherent = TRUE;
        d[1].Flags.DirectFlip = TRUE;
        d[1].CpuTranslatedAddress = W->VidMemPa;
        d[1].Size = W->VidMemSize;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYSEGMENT4:
    {
        if (!v2) { break; }
        if (p->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT4)) { EPI_QAI_SMALL(W); }
        DXGK_QUERYSEGMENTOUT4* q = static_cast<DXGK_QUERYSEGMENTOUT4*>(p->pOutputData);
        if (q->pSegmentDescriptor == NULL)
        {
            q->NbSegment = 2;
            return STATUS_SUCCESS;
        }
        const SIZE_T stride = q->SegmentDescriptorStride ? q->SegmentDescriptorStride : sizeof(DXGK_SEGMENTDESCRIPTOR4);
        if (stride < sizeof(DXGK_SEGMENTDESCRIPTOR4) || q->NbSegment < 2) { EPI_QAI_SMALL(W); }
        q->PagingBufferPrivateDataSize = sizeof(EPI_DMABUF_INFO);
        q->PagingBufferSegmentId = 0;                      // physically contiguous system memory (COS)
        q->PagingBufferSize = EPI_WDDM_PAGING_BUFFER_SIZE;
        EpiSegmentAperture4(reinterpret_cast<DXGK_SEGMENTDESCRIPTOR4*>(q->pSegmentDescriptor));
        EpiSegmentVidMem4(W, reinterpret_cast<DXGK_SEGMENTDESCRIPTOR4*>(q->pSegmentDescriptor + stride));
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_NUMPOWERCOMPONENTS:
    {
        if (p->OutputDataSize < sizeof(UINT)) { EPI_QAI_SMALL(W); }
        *static_cast<UINT*>(p->pOutputData) = 0;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_GPUMMUCAPS:
    {
        if (!gpuMmu) { break; }
        InterlockedExchange(&EPI_T(W, GpuMmuCapsSize), (LONG)p->OutputDataSize);
        if (p->OutputDataSize < FIELD_OFFSET(DXGK_GPUMMUCAPS, PageTableLevelCount) + sizeof(UINT)) { EPI_QAI_SMALL(W); }
        DXGK_GPUMMUCAPS mmu;
        DXGK_GPUMMUCAPS* m = &mmu;
        RtlZeroMemory(m, sizeof(*m));
        m->CacheCoherentMemorySupported = 1;
        m->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
        m->VirtualAddressBitCount = EPI_GPUVA_BITS;
        m->LeafPageTableSizeFor64KPagesInBytes = 0;        // no 64 KB pages
        m->PageTableLevelCount = EPI_PT_LEVELS;
        RtlCopyMemory(p->pOutputData, m, min((SIZE_T)p->OutputDataSize, sizeof(*m)));
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_PAGETABLELEVELDESC:
    {
        if (!gpuMmu) { break; }
        if (p->InputDataSize < sizeof(DXGK_QUERYPAGETABLELEVELDESCIN) || p->pInputData == NULL)
        {
            EpiFail(W, EpiDdiQueryAdapterInfo, STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        const UINT level = static_cast<const DXGK_QUERYPAGETABLELEVELDESCIN*>(p->pInputData)->LevelIndex;
        if (level >= EPI_PT_LEVELS) { EpiFail(W, EpiDdiQueryAdapterInfo, STATUS_INVALID_PARAMETER); return STATUS_INVALID_PARAMETER; }
        if (p->OutputDataSize < sizeof(DXGK_PAGE_TABLE_LEVEL_DESC)) { EPI_QAI_SMALL(W); }
        DXGK_PAGE_TABLE_LEVEL_DESC* l = static_cast<DXGK_PAGE_TABLE_LEVEL_DESC*>(p->pOutputData);
        l->PageTableIndexBitCount = EPI_PT_INDEX_BITS_AT(level);
        l->PageTableSegmentId = 0;                         // system memory (CPU_VIRTUAL: not a local segment)
        l->PagingProcessPageTableSegmentId = 0;
        l->PageTableSizeInBytes = EPI_PT_BYTES_AT(level);
        l->PageTableAlignmentInBytes = EPI_PT_BYTES_AT(level);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_UMDRIVERPRIVATE:
    {
        if (p->OutputDataSize < sizeof(EPI_UMD_ADAPTER_INFO)) { EpiFail(W, EpiDdiQueryAdapterInfo, STATUS_BUFFER_TOO_SMALL); return STATUS_BUFFER_TOO_SMALL; }
        EPI_UMD_ADAPTER_INFO* u = static_cast<EPI_UMD_ADAPTER_INFO*>(p->pOutputData);
        u->Magic = 0x4D555045u;   // 'EPUM'
        u->Version = 1;
        u->WddmVersion = (ULONG)W->WddmVersion;
        u->VidMemBytes = (ULONG)W->VidMemSize;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_HISTORYBUFFERPRECISION:
    {
        const UINT n = p->OutputDataSize / sizeof(DXGKARG_HISTORYBUFFERPRECISION);
        for (UINT i = 0; i < n; ++i)
        {
            static_cast<DXGKARG_HISTORYBUFFERPRECISION*>(p->pOutputData)[i].PrecisionBits = 64;
        }
        return STATUS_SUCCESS;
    }
    // v95 (section 9.21.80): dxgkrnl treats STATUS_NOT_SUPPORTED from these WDDM 2.x types as an invalid
    // status and ends StartDevice with it (ETW AzureTriage "Adapter StartDevice has completed with status
    // 0xC00000BB"), so the adapter is never published to user mode. Each now answers with neutral data.
    case DXGKQAITYPE_PHYSICALADAPTERCAPS:
    {
        if (!v2 || p->OutputDataSize < FIELD_OFFSET(DXGK_PHYSICALADAPTERCAPS, Flags) + sizeof(UINT)) { break; }
        DXGK_PHYSICALADAPTERCAPS c = {};
        c.NumExecutionNodes = 1;    // one CPU-emulated 3D node (GetNodeMetadata)
        c.PagingNodeIndex = 0;
        c.DxgkPhysicalAdapterHandle = W->Dxgk->DeviceHandle;
        c.Flags.GpuMmuSupported = gpuMmu ? 1 : 0;
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        RtlCopyMemory(p->pOutputData, &c, min((SIZE_T)p->OutputDataSize, sizeof(c)));
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES:
        // No overrides: all zero (the panel's EDID stays the source).
        if (p->OutputDataSize < sizeof(DXGK_COLORIMETRY)) { break; }
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        return STATUS_SUCCESS;
    case DXGKQAITYPE_DISPLAYID_DESCRIPTOR:
        // No DisplayID block (the panel is described by the EDID of QueryDeviceDescriptor).
        if (p->OutputDataSize < sizeof(DXGK_QUERYDISPLAYIDOUT)) { break; }
        static_cast<DXGK_QUERYDISPLAYIDOUT*>(p->pOutputData)->Length = 0;
        return STATUS_SUCCESS;
    case DXGKQAITYPE_ADAPTERPERFDATA_CAPS:
    {
        // EpiQai24 bits 0-3 (section 9.21.82). 0: unknown bandwidth, no fan, no thermal limits (v95-v97).
        const ULONG mode = g_EpiQai24 & 0xF;
        if (mode == 2 || p->OutputDataSize < sizeof(DXGK_ADAPTER_PERFDATACAPS)) { break; }
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        if (mode == 1)
        {
            DXGK_ADAPTER_PERFDATACAPS* c = static_cast<DXGK_ADAPTER_PERFDATACAPS*>(p->pOutputData);
            c->MaxMemoryBandwidth = 51200000000ULL;   // LPDDR5, 4 x 16 bit at 3200 MHz
            c->TemperatureMax = 1050;                 // deci-Celsius, as DXGK_ADAPTER_PERFDATA.Temperature
            c->TemperatureWarning = 950;
        }
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_GPUVERSION:
    {
        // EpiQai24 bits 4-7 (section 9.21.82).
        const ULONG mode = (g_EpiQai24 >> 4) & 0xF;
        if (mode == 2 || p->OutputDataSize < sizeof(DXGK_GPUVERSION)) { break; }
        DXGK_GPUVERSION* g = static_cast<DXGK_GPUVERSION*>(p->pOutputData);
        RtlZeroMemory(g, sizeof(*g));
        if (mode != 3)
        {
            static const WCHAR none[] = L"none", one[] = L"1.0", arch[] = L"Adreno 635";
            static_assert(sizeof(none) <= sizeof(g->BiosVersion) && sizeof(arch) <= sizeof(g->GpuArchitecture), "name");
            if (mode == 1) { RtlCopyMemory(g->BiosVersion, one, sizeof(one)); }
            else { RtlCopyMemory(g->BiosVersion, none, sizeof(none)); }
            RtlCopyMemory(g->GpuArchitecture, arch, sizeof(arch));
        }
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_64BITONLYCAPS:
        // v96 (section 9.21.80): asked for every DDI version; the UMD exists for ARM64 only.
        if (p->OutputDataSize < sizeof(DXGK_64_BIT_ONLY_CAPS)) { break; }
        RtlZeroMemory(p->pOutputData, p->OutputDataSize);
        static_cast<DXGK_64_BIT_ONLY_CAPS*>(p->pOutputData)->SupportsOnly64Bit = 1;
        return STATUS_SUCCESS;
    case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
        return BddDdiQueryAdapterInfo(hAdapter, p);
    default:
        break;
    }
    InterlockedIncrement(&EPI_T(W, QaiUnknownCount));
    InterlockedExchange(&EPI_T(W, QaiUnknownLast), (LONG)p->Type);
    return STATUS_NOT_SUPPORTED;
}

// ---- device / context (RosKmdDevice.cpp, RosKmdContext.cpp) ----

NTSTATUS APIENTRY EpiWddmCreateDevice(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEDEVICE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiCreateDevice);
    EPI_WDDM_DEVICE* d = static_cast<EPI_WDDM_DEVICE*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d), EPI_WDDM_TAG));
    if (d == NULL) { EpiFail(W, EpiDdiCreateDevice, STATUS_NO_MEMORY); return STATUS_NO_MEMORY; }
    d->Magic = EPI_DEV_MAGIC;
    d->W = W;
    d->hRtDevice = p->hDevice;
    d->Flags = p->Flags;
    p->hDevice = d;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDestroyDevice(IN_CONST_HANDLE hDevice)
{
    EPI_WDDM_DEVICE* d = EpiDev(hDevice);
    if (d == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDdi(d->W, EpiDdiDestroyDevice);
    d->Magic = 0;
    ExFreePoolWithTag(d, EPI_WDDM_TAG);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmCreateContext(IN_CONST_HANDLE hDevice, INOUT_PDXGKARG_CREATECONTEXT p)
{
    EPI_WDDM_DEVICE* d = EpiDev(hDevice);
    if (d == NULL) { return STATUS_INVALID_PARAMETER; }
    EPI_WDDM* W = d->W;
    EpiDdi(W, EpiDdiCreateContext);
    if (p->NodeOrdinal != 0) { EpiFail(W, EpiDdiCreateContext, STATUS_INVALID_PARAMETER); return STATUS_INVALID_PARAMETER; }
    EPI_WDDM_CONTEXT* c = static_cast<EPI_WDDM_CONTEXT*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), EPI_WDDM_TAG));
    if (c == NULL) { EpiFail(W, EpiDdiCreateContext, STATUS_NO_MEMORY); return STATUS_NO_MEMORY; }
    c->Magic = EPI_CTX_MAGIC;
    c->Dev = d;
    c->Node = p->NodeOrdinal;
    c->hRtContext = p->hContext;
    c->Flags = p->Flags;
    c->RootSeg = 0;
    c->RootOffset = 0;
    c->RootEntries = 0;

    DXGK_CONTEXTINFO* ci = &p->ContextInfo;
    ci->DmaBufferSegmentSet = 1 << (EPI_WDDM_SEG_APERTURE - 1);
    ci->DmaBufferSize = EPI_WDDM_DMA_BUFFER_SIZE;
    ci->DmaBufferPrivateDataSize = sizeof(EPI_DMABUF_INFO);
    if (p->Flags.GdiContext)
    {
        ci->AllocationListSize = DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
        ci->PatchLocationListSize = DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
    }
    else
    {
        ci->AllocationListSize = EPI_WDDM_ALLOCATION_LIST;
        ci->PatchLocationListSize = EPI_WDDM_PATCH_LIST;
    }
    p->hContext = c;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDestroyContext(IN_CONST_HANDLE hContext)
{
    EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    if (c == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDdi(c->Dev->W, EpiDdiDestroyContext);
    c->Magic = 0;
    ExFreePoolWithTag(c, EPI_WDDM_TAG);
    return STATUS_SUCCESS;
}

// ---- allocations (RosKmdAdapter.cpp) ----

NTSTATUS APIENTRY EpiWddmCreateAllocation(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEALLOCATION p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiCreateAllocation);

    EPI_RESOURCE* newRes = NULL;
    if (p->Flags.Resource && p->hResource == NULL)
    {
        newRes = static_cast<EPI_RESOURCE*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*newRes), EPI_WDDM_TAG));
        if (newRes == NULL) { EpiFail(W, EpiDdiCreateAllocation, STATUS_NO_MEMORY); return STATUS_NO_MEMORY; }
        newRes->Magic = EPI_RES_MAGIC;
    }

    NTSTATUS st = STATUS_SUCCESS;
    UINT done = 0;
    for (; done < p->NumAllocations; ++done)
    {
        DXGK_ALLOCATIONINFO* info = &p->pAllocationInfo[done];
        info->hAllocation = NULL;
        if (info->pPrivateDriverData == NULL || info->PrivateDriverDataSize != sizeof(EPI_ALLOC_DESC))
        {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        const EPI_ALLOC_DESC desc = *static_cast<const EPI_ALLOC_DESC*>(info->pPrivateDriverData);
        if (desc.Magic != EPI_ALLOC_MAGIC || desc.SizeBytes == 0 || desc.SizeBytes > W->VidMemSize)
        {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        EPI_ALLOCATION* a = static_cast<EPI_ALLOCATION*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*a), EPI_WDDM_TAG));
        if (a == NULL) { st = STATUS_NO_MEMORY; break; }
        a->Magic = EPI_ALLOC_OBJ;
        a->Desc = desc;

        info->hAllocation = a;
        info->Alignment = PAGE_SIZE;
        info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
        info->EvictionSegmentSet = 0;                       // do not evict into the aperture
        info->Flags.Value = 0;
        // ROS: shared allocations (including the primary) are not CPU visible unless they live only in an
        // aperture segment; allocations that are flipped are not cached.
        // Section 9.21.91: the CPU-emulated UMD writes its presented surfaces with Lock2 and asks for EPI_ALLOC_CPUVIS;
        // those stay uncached (they are flipped).
        const BOOLEAN sharedOrPrimary = (desc.Flags & (EPI_ALLOC_SHARED | EPI_ALLOC_PRIMARY)) ? TRUE : FALSE;
        info->Flags.CpuVisible = (!sharedOrPrimary || (desc.Flags & EPI_ALLOC_CPUVIS)) ? 1 : 0;
        // Section 9.21.93 (v112 ETW): "Cached CPUVisible allocations must have an aperture segment in their supported
        // segment set to be locked" -> uncached; "Shareable can only be used in combination with CpuVisible if the
        // supported segment set contains exclusively aperture segment" -> shared CPU-visible allocations live only in
        // the aperture. That includes the shadow surface: v113 ETW shows CDD's CreateDeviceBitmap failing the same
        // check for it, then DWM's flip is denied (0xC01E0005) and the device is removed.
        info->Flags.Cached = 0;
        const BOOLEAN inAperture = (info->Flags.CpuVisible && (desc.Flags & EPI_ALLOC_SHARED)) ? TRUE : FALSE;
        const UINT segment = inAperture ? EPI_WDDM_SEG_APERTURE : EPI_WDDM_SEG_VIDMEM;
        info->HintedBank.Value = 0;
        info->MaximumRenamingListLength = 0;
        info->pAllocationUsageHint = NULL;
        info->PhysicalAdapterIndex = 0;
        info->PitchAlignedSize = 0;
        info->PreferredSegment.Value = 0;
        info->PreferredSegment.SegmentId0 = segment;
        info->Size = desc.SizeBytes;
        info->SupportedReadSegmentSet = 1 << (segment - 1);
        info->SupportedWriteSegmentSet = 1 << (segment - 1);

        const LONG live = InterlockedIncrement(&EPI_T(W, AllocLive));
        if (live > (LONG)W->T.AllocMax) { InterlockedExchange(&EPI_T(W, AllocMax), live); }
        InterlockedExchangeAdd(&EPI_T(W, AllocBytesLive), (LONG)desc.SizeBytes);
        if (desc.Flags & EPI_ALLOC_PRIMARY) { EPI_COUNT(W, AllocPrimary); }
        if (desc.Flags & EPI_ALLOC_SHADOW) { EPI_COUNT(W, AllocShadow); }
        if (desc.Flags & EPI_ALLOC_STAGING) { EPI_COUNT(W, AllocStaging); }
    }
    if (!NT_SUCCESS(st))
    {
        if (st == STATUS_INVALID_PARAMETER) { EPI_COUNT(W, AllocBadData); }
        for (UINT i = 0; i < done; ++i)
        {
            EPI_ALLOCATION* a = EpiAlloc(p->pAllocationInfo[i].hAllocation);
            if (a == NULL) { continue; }
            InterlockedDecrement(&EPI_T(W, AllocLive));
            InterlockedExchangeAdd(&EPI_T(W, AllocBytesLive), -(LONG)a->Desc.SizeBytes);
            a->Magic = 0;
            ExFreePoolWithTag(a, EPI_WDDM_TAG);
            p->pAllocationInfo[i].hAllocation = NULL;
        }
        if (newRes != NULL) { ExFreePoolWithTag(newRes, EPI_WDDM_TAG); }
        EpiFail(W, EpiDdiCreateAllocation, st);
        return st;
    }
    if (newRes != NULL) { p->hResource = newRes; }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDestroyAllocation(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_DESTROYALLOCATION p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiDestroyAllocation);
    for (UINT i = 0; i < p->NumAllocations; ++i)
    {
        EPI_ALLOCATION* a = EpiAlloc(p->pAllocationList[i]);
        if (a == NULL) { continue; }
        InterlockedDecrement(&EPI_T(W, AllocLive));
        InterlockedExchangeAdd(&EPI_T(W, AllocBytesLive), -(LONG)a->Desc.SizeBytes);
        a->Magic = 0;
        ExFreePoolWithTag(a, EPI_WDDM_TAG);
    }
    if (p->Flags.DestroyResource && p->hResource != NULL)
    {
        EPI_RESOURCE* r = static_cast<EPI_RESOURCE*>(p->hResource);
        if (r->Magic == EPI_RES_MAGIC)
        {
            r->Magic = 0;
            ExFreePoolWithTag(r, EPI_WDDM_TAG);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDescribeAllocation(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_DESCRIBEALLOCATION p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiDescribeAllocation);
    EPI_ALLOCATION* a = EpiAlloc(p->hAllocation);
    if (a == NULL) { EpiFail(W, EpiDdiDescribeAllocation, STATUS_INVALID_PARAMETER); return STATUS_INVALID_PARAMETER; }
    p->Width = a->Desc.Width;
    p->Height = a->Desc.Height;
    p->Format = a->Desc.Format;
    p->MultisampleMethod.NumSamples = 1;
    p->MultisampleMethod.NumQualityLevels = 0;
    p->RefreshRate = a->Desc.RefreshRate;
    return STATUS_SUCCESS;
}

static NTSTATUS EpiStdSurface(_Out_ EPI_ALLOC_DESC* d, ULONG Flags, UINT Width, UINT Height, D3DDDIFORMAT Format)
{
    if (Width == 0 || Height == 0 || Width > 16384 || Height > 16384 || !EpiIs32bpp(Format))
    {
        return STATUS_INVALID_PARAMETER;
    }
    d->Magic = EPI_ALLOC_MAGIC;
    d->Flags = Flags;
    d->Width = Width;
    d->Height = Height;
    d->Pitch = Width * 4;
    d->Format = Format;
    d->SizeBytes = d->Pitch * Height;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmGetStandardAllocationDriverData(IN_CONST_HANDLE hAdapter,
                                                         INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiGetStandardAllocationDriverData);
    if (p->pAllocationPrivateDriverData == NULL || p->pResourcePrivateDriverData == NULL)
    {
        // First call: sizes only. ResourcePrivateDriverDataSize goes to CreateAllocation as PrivateDriverDataSize,
        // AllocationPrivateDriverDataSize as pAllocationInfo->PrivateDriverDataSize.
        p->ResourcePrivateDriverDataSize = sizeof(EPI_RES_DESC);
        p->AllocationPrivateDriverDataSize = sizeof(EPI_ALLOC_DESC);
        return STATUS_SUCCESS;
    }
    if (p->AllocationPrivateDriverDataSize < sizeof(EPI_ALLOC_DESC) || p->ResourcePrivateDriverDataSize < sizeof(EPI_RES_DESC))
    {
        EpiFail(W, EpiDdiGetStandardAllocationDriverData, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    EPI_ALLOC_DESC* d = static_cast<EPI_ALLOC_DESC*>(p->pAllocationPrivateDriverData);
    RtlZeroMemory(d, sizeof(*d));
    static_cast<EPI_RES_DESC*>(p->pResourcePrivateDriverData)->Magic = EPI_RES_MAGIC;

    NTSTATUS st;
    switch (p->StandardAllocationType)
    {
    case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
    {
        const D3DKMDT_SHAREDPRIMARYSURFACEDATA* s = p->pCreateSharedPrimarySurfaceData;
        st = EpiStdSurface(d, EPI_ALLOC_PRIMARY | EPI_ALLOC_SHARED, s->Width, s->Height, s->Format);
        if (NT_SUCCESS(st))
        {
            d->SourceId = s->VidPnSourceId;
            d->RefreshRate = s->RefreshRate;
        }
        break;
    }
    case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
    {
        D3DKMDT_SHADOWSURFACEDATA* s = p->pCreateShadowSurfaceData;
        // Section 9.21.92: dxgkrnl requires the shadow surface to be CPU visible (v109 ETW AzureTriage "Driver did
        // not create CPUVisible allocation for standard allocation type 2", 0xC000000D) and stops the mode set.
        st = EpiStdSurface(d, EPI_ALLOC_SHADOW | EPI_ALLOC_SHARED | EPI_ALLOC_CPUVIS, s->Width, s->Height, s->Format);
        if (NT_SUCCESS(st)) { s->Pitch = d->Pitch; }
        break;
    }
    case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
    {
        D3DKMDT_STAGINGSURFACEDATA* s = p->pCreateStagingSurfaceData;
        st = EpiStdSurface(d, EPI_ALLOC_STAGING, s->Width, s->Height, D3DDDIFMT_A8R8G8B8);
        if (NT_SUCCESS(st)) { s->Pitch = d->Pitch; }
        break;
    }
    case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
    {
        // Section 9.21.92: dxgkrnl asks for GDI surfaces in WDDM 2.x even without GDI hardware acceleration, and
        // takes STATUS_NOT_SUPPORTED as an invalid NTSTATUS (v110 ETW AzureTriage "Driver failed to generate
        // pPrivateDriverData buffer"). Textures and staging surfaces become CPU-visible VidMem allocations; an
        // existing system-memory surface (no aperture segment for it) and lookup tables are refused.
        D3DKMDT_GDISURFACEDATA* s = p->pCreateGdiSurfaceData;
        switch (s->Type)
        {
        case D3DKMDT_GDISURFACE_TEXTURE:
        case D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE:
        case D3DKMDT_GDISURFACE_STAGING:
        case D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE:
            st = EpiStdSurface(d, EPI_ALLOC_CPUVIS, s->Width, s->Height, s->Format);
            if (NT_SUCCESS(st)) { s->Pitch = d->Pitch; }
            break;
        default:
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        break;
    }
    default:
        st = STATUS_INVALID_PARAMETER;   // not STATUS_NOT_SUPPORTED: dxgkrnl reports that as an invalid NTSTATUS
        break;
    }
    if (!NT_SUCCESS(st)) { EpiFail(W, EpiDdiGetStandardAllocationDriverData, st); }
    return st;
}

NTSTATUS APIENTRY EpiWddmOpenAllocation(IN_CONST_HANDLE hDevice, IN_CONST_PDXGKARG_OPENALLOCATION p)
{
    EPI_WDDM_DEVICE* d = EpiDev(hDevice);
    if (d == NULL) { return STATUS_INVALID_PARAMETER; }
    EPI_WDDM* W = d->W;
    EpiDdi(W, EpiDdiOpenAllocation);
    const DXGKRNL_INTERFACE* dx = W->Dxgk;
    UINT i = 0;
    for (; i < p->NumAllocations; ++i)
    {
        DXGK_OPENALLOCATIONINFO* oi = p->pOpenAllocation + i;
        DXGKARGCB_GETHANDLEDATA hd = {};
        hd.hObject = oi->hAllocation;
        hd.Type = DXGK_HANDLE_ALLOCATION;
        hd.Flags.DeviceSpecific = 0;
        void* hdata = dx->DxgkCbGetHandleData(&hd);
        EPI_ALLOCATION* a = EpiAlloc(hdata);
        if (a == NULL)
        {
            // Section 9.21.90: record what dxgkrnl handed back.
            if (hdata == NULL) { EPI_COUNT(W, OpenAllocNull); }
            else
            {
                EPI_COUNT(W, OpenAllocBadMagic);
                W->T.OpenAllocLastMagic = *static_cast<const ULONG*>(hdata);
            }
            W->T.OpenAllocLastPtrLow = (ULONG)(ULONG_PTR)hdata;
            W->T.OpenAllocLastNum = p->NumAllocations;
            W->T.OpenAllocLastFlags = *reinterpret_cast<const UINT*>(&p->Flags);
            W->T.OpenAllocLastPrivSize = p->PrivateDriverSize;
            W->T.OpenAllocLastAllocPrivSize = oi->PrivateDriverDataSize;
        }
        // v107 (section 9.21.90): in profile 2 every OpenAllocation comes with Flags.Create and DxgkCbGetHandleData
        // returns NULL for it; the allocation private data is passed here as well, so the device allocation is built
        // from that copy.
        const EPI_ALLOC_DESC* desc = (a != NULL) ? &a->Desc
            : (oi->pPrivateDriverData != NULL && oi->PrivateDriverDataSize == sizeof(EPI_ALLOC_DESC) &&
               static_cast<const EPI_ALLOC_DESC*>(oi->pPrivateDriverData)->Magic == EPI_ALLOC_MAGIC)
                ? static_cast<const EPI_ALLOC_DESC*>(oi->pPrivateDriverData) : NULL;
        EPI_DEVICE_ALLOCATION* da = (desc != NULL)
            ? static_cast<EPI_DEVICE_ALLOCATION*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*da), EPI_WDDM_TAG)) : NULL;
        if (da == NULL) { break; }
        da->Magic = EPI_DALLOC_OBJ;
        da->hKm = oi->hAllocation;
        da->Alloc = a;
        da->Desc = *desc;
        oi->hDeviceSpecificAllocation = da;
    }
    if (i == p->NumAllocations) { return STATUS_SUCCESS; }
    const NTSTATUS fail = (i < p->NumAllocations && p->pOpenAllocation[i].pPrivateDriverData != NULL)
        ? STATUS_INVALID_PARAMETER : STATUS_NO_MEMORY;
    for (UINT j = 0; j < i; ++j)
    {
        EPI_DEVICE_ALLOCATION* da = static_cast<EPI_DEVICE_ALLOCATION*>(p->pOpenAllocation[j].hDeviceSpecificAllocation);
        da->Magic = 0;
        ExFreePoolWithTag(da, EPI_WDDM_TAG);
        p->pOpenAllocation[j].hDeviceSpecificAllocation = NULL;
    }
    EpiFail(W, EpiDdiOpenAllocation, fail);
    return fail;
}

NTSTATUS APIENTRY EpiWddmCloseAllocation(IN_CONST_HANDLE hDevice, IN_CONST_PDXGKARG_CLOSEALLOCATION p)
{
    EPI_WDDM_DEVICE* d = EpiDev(hDevice);
    if (d == NULL) { return STATUS_INVALID_PARAMETER; }
    EpiDdi(d->W, EpiDdiCloseAllocation);
    for (UINT i = 0; i < p->NumAllocations; ++i)
    {
        EPI_DEVICE_ALLOCATION* da = static_cast<EPI_DEVICE_ALLOCATION*>(p->pOpenHandleList[i]);
        if (da == NULL || da->Magic != EPI_DALLOC_OBJ) { continue; }
        da->Magic = 0;
        ExFreePoolWithTag(da, EPI_WDDM_TAG);
    }
    return STATUS_SUCCESS;
}

// ---- render, present, patch, submit (RosKmdContext.cpp, RosKmdAdapter.cpp) ----

static VOID EpiDmaInfo(_Out_writes_bytes_(Size) PVOID Priv, UINT Size, ULONG Kind, _In_ PVOID Buffer, UINT DmaSize)
{
    if (Priv == NULL || Size < sizeof(EPI_DMABUF_INFO)) { return; }
    EPI_DMABUF_INFO* info = static_cast<EPI_DMABUF_INFO*>(Priv);
    info->Magic = EPI_DMABUF_MAGIC;
    info->Kind = Kind;
    info->Buffer = static_cast<PUCHAR>(Buffer);
    info->Size = DmaSize;
}

NTSTATUS APIENTRY EpiWddmRender(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_RENDER p)
{
    EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    if (c == NULL) { return STATUS_INVALID_PARAMETER; }
    EPI_WDDM* W = c->Dev->W;
    EpiDdi(W, EpiDdiRender);
    // W-1a has no UMD and no render command set: nothing is written into the DMA buffer, which then completes
    // on the CPU engine without work.
    if (p->CommandLength != 0) { EPI_COUNT(W, RenderNonEmpty); }
    EpiDmaInfo(p->pDmaBufferPrivateData, p->DmaBufferPrivateDataSize, EPI_DMA_RENDER, p->pDmaBuffer, p->DmaSize);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmRenderKm(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_RENDER p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    if (c != NULL) { EpiDdi(c->Dev->W, EpiDdiRenderKm); }
    return STATUS_NOT_SUPPORTED;   // GDI contexts only (kernel-mode command buffers are not offered)
}

NTSTATUS APIENTRY EpiWddmPresent(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_PRESENT p)
{
    EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    if (c == NULL) { return STATUS_INVALID_PARAMETER; }
    EPI_WDDM* W = c->Dev->W;
    EpiDdi(W, EpiDdiPresent);
    if (p->Flags.Flip) { EPI_COUNT(W, PresentFlip); }
    else if (p->Flags.Blt) { EPI_COUNT(W, PresentBlt); }
    else if (p->Flags.ColorFill) { EPI_COUNT(W, PresentColorFill); }
    else { EPI_COUNT(W, PresentOther); }
    // Flips are shown by SetVidPnSourceAddress. Section 9.21.92: dxgkrnl asserts that a present advances
    // pDmaBuffer (v110 ETW "pPresentDdiArg->pDmaBuffer > pDmaBuffer", "DMABufferLength > 0"), so one 8-byte
    // no-op word is written; the CPU engine completes present buffers without work (blt contents: W-5).
    // Section 9.21.94: DWM's flips on its virtual (GpuMmu) context arrive with no DMA buffer; v116 answered
    // STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER (0xC01E0001) and every DWM flip failed.
    InterlockedExchange(&EPI_T(W, PresentLastDmaSize), (LONG)p->DmaSize);
    if (p->pDmaBuffer == NULL || p->DmaSize == 0) { EPI_COUNT(W, PresentNoDma); return STATUS_SUCCESS; }
    if (p->DmaSize < 8) { return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER; }
    EpiDmaInfo(p->pDmaBufferPrivateData, p->DmaBufferPrivateDataSize, EPI_DMA_PRESENT, p->pDmaBuffer, p->DmaSize);
    *static_cast<ULONGLONG*>(p->pDmaBuffer) = 0;
    p->pDmaBuffer = static_cast<PUCHAR>(p->pDmaBuffer) + 8;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmPatch(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_PATCH p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiPatch);
    return STATUS_SUCCESS;   // no command refers to an allocation address yet
}

// Queues one DMA buffer for the CPU engine (SubmitCommand and SubmitCommandVirtual).
static VOID EpiWddmQueue(_Inout_ EPI_WDDM* W, _In_opt_ HANDLE hContext, _In_opt_ const VOID* Priv, UINT PrivSize,
                         ULONG Start, ULONG End, UINT Fence, BOOLEAN Paging, ULONG Ddi)
{
    const EPI_DMABUF_INFO* info = static_cast<const EPI_DMABUF_INFO*>(Priv);
    const BOOLEAN infoOk = (info != NULL && PrivSize >= sizeof(*info) && info->Magic == EPI_DMABUF_MAGIC) ? TRUE : FALSE;
    const EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    InterlockedExchange(&EPI_T(W, SubmitPrivSize), (LONG)PrivSize);
    if (!infoOk) { EPI_COUNT(W, SubmitPrivBad); }

    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    if (IsListEmpty(&W->Free))
    {
        KeReleaseSpinLock(&W->QueueLock, irql);
        EPI_COUNT(W, QueueFull);   // the fence never comes back: dxgkrnl recovers with a timeout
        EpiFail(W, Ddi, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    EPI_DMA_SUB* s = CONTAINING_RECORD(RemoveHeadList(&W->Free), EPI_DMA_SUB, Entry);
    s->Buffer = infoOk ? info->Buffer : NULL;
    s->Size = infoOk ? info->Size : 0;
    s->Kind = infoOk ? info->Kind : 0;
    s->Paging = Paging;
    s->Start = Start;
    s->End = End;
    s->Fence = Fence;
    s->RootSeg = (c != NULL) ? c->RootSeg : 0;
    s->RootOffset = (c != NULL) ? c->RootOffset : 0;
    s->RootGeneration = (c != NULL) ? c->RootGeneration : 0;
    InsertTailList(&W->Queue, &s->Entry);
    InterlockedExchange(&EPI_T(W, LastSubmitFence), (LONG)Fence);
    KeReleaseSpinLock(&W->QueueLock, irql);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
}

NTSTATUS APIENTRY EpiWddmSubmitCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUBMITCOMMAND p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSubmitCommand);
    if (p->DmaBufferPhysicalAddress.QuadPart == 0 && p->DmaBufferSubmissionStartOffset == 0 &&
        p->DmaBufferSubmissionEndOffset == 0)
    {
        EPI_COUNT(W, PrepError);   // preparation error: the buffer is to be discarded (ROS)
    }
    EpiWddmQueue(W, p->hContext, p->pDmaBufferPrivateData, p->DmaBufferPrivateDataSize,
                 p->DmaBufferSubmissionStartOffset, p->DmaBufferSubmissionEndOffset, p->SubmissionFenceId,
                 p->Flags.Paging ? TRUE : FALSE, EpiDdiSubmitCommand);
    return STATUS_SUCCESS;
}

// GPU VA submission (COS): the whole buffer. Paging buffers carry their CPU address in the private data; UMD
// buffers (none yet) complete without work.
// Remembers where a paging buffer is, by its GPU VA (called by BuildPagingBuffer).
static VOID EpiPagingVaRecord(_Inout_ EPI_WDDM* W, ULONGLONG Gva, _In_ PUCHAR Cpu, ULONG Size)
{
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    ULONG i = 0;
    for (; i < RTL_NUMBER_OF(W->PagingVa); ++i)
    {
        if (W->PagingVa[i].Gva == Gva) { break; }
    }
    if (i == RTL_NUMBER_OF(W->PagingVa))
    {
        i = W->PagingVaNext;
        W->PagingVaNext = (W->PagingVaNext + 1) % RTL_NUMBER_OF(W->PagingVa);
        EPI_COUNT(W, PagingVaRecords);
    }
    W->PagingVa[i].Gva = Gva;
    W->PagingVa[i].Cpu = Cpu;
    W->PagingVa[i].Size = Size;
    KeReleaseSpinLock(&W->QueueLock, irql);
}

// Finds the paging buffer that holds [Va, Va + Size). Fills Info and the submission offsets on success.
static BOOLEAN EpiPagingVaFind(_Inout_ EPI_WDDM* W, ULONGLONG Va, ULONG Size, _Out_ EPI_DMABUF_INFO* Info,
                               _Out_ ULONG* Start)
{
    BOOLEAN found = FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    for (ULONG i = 0; i < RTL_NUMBER_OF(W->PagingVa); ++i)
    {
        const ULONGLONG g = W->PagingVa[i].Gva;
        const ULONG s = W->PagingVa[i].Size;
        if (W->PagingVa[i].Cpu != NULL && Va >= g && Va - g <= s && Size <= s - (ULONG)(Va - g))
        {
            Info->Magic = EPI_DMABUF_MAGIC;
            Info->Kind = EPI_DMA_PAGING;
            Info->Buffer = W->PagingVa[i].Cpu;
            Info->Size = s;
            *Start = (ULONG)(Va - g);
            found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&W->QueueLock, irql);
    return found;
}

NTSTATUS APIENTRY EpiWddmSubmitCommandVirtual(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSubmitCommandVirtual);
    const VOID* priv = p->pDmaBufferPrivateData;
    UINT privSize = p->DmaBufferPrivateDataSize;
    ULONG start = 0;
    EPI_DMABUF_INFO found;
    if (p->Flags.Paging)
    {
        EPI_COUNT(W, SubmitVirtualPaging);
        InterlockedExchange(&EPI_T(W, LastPagingGvaLow), (LONG)(ULONG)p->DmaBufferVirtualAddress);
        InterlockedExchange(&EPI_T(W, LastPagingGvaHigh), (LONG)(ULONG)(p->DmaBufferVirtualAddress >> 32));
        // WDDM 2 paging submissions carry no private data (v90): find the buffer by its GPU VA.
        if (privSize < sizeof(EPI_DMABUF_INFO))
        {
            if (EpiPagingVaFind(W, p->DmaBufferVirtualAddress, p->DmaBufferSize, &found, &start))
            {
                EPI_COUNT(W, PagingVaHits);
                priv = &found;
                privSize = sizeof(found);
            }
            else
            {
                EPI_COUNT(W, PagingVaMiss);
            }
        }
    }
    EpiWddmQueue(W, p->hContext, priv, privSize, start, start + p->DmaBufferSize,
                 p->SubmissionFenceId, p->Flags.Paging ? TRUE : FALSE, EpiDdiSubmitCommandVirtual);
    return STATUS_SUCCESS;
}

static NTSTATUS EpiPagingNoSpace(_Inout_ EPI_WDDM* W)
{
    EPI_COUNT(W, PagingNoSpace);
    return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;   // VidMm submits this buffer and calls again with a new one
}

NTSTATUS APIENTRY EpiWddmBuildPagingBuffer(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_BUILDPAGINGBUFFER p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiBuildPagingBuffer);
    if ((ULONG)p->Operation < EPI_PAGING_OPS) { EpiCnt((volatile LONG*)&W->T.PagingOp[(ULONG)p->Operation], W); }
    PUCHAR start = static_cast<PUCHAR>(p->pDmaBuffer);
    PUCHAR pos = start;
    // Paging buffers in segment 0 have no GPU VA: DmaBufferGpuVirtualAddress is 0 and the submission's
    // DmaBufferVirtualAddress is then the offset in the buffer (v91: 0x5D0). Recorded under VA 0 as well.
    if (p->DmaBufferWriteOffset <= EPI_WDDM_PAGING_BUFFER_SIZE &&
        p->DmaSize <= EPI_WDDM_PAGING_BUFFER_SIZE - p->DmaBufferWriteOffset)
    {
        EpiPagingVaRecord(W, p->DmaBufferGpuVirtualAddress, start - p->DmaBufferWriteOffset,
                          p->DmaBufferWriteOffset + p->DmaSize);
    }

    switch (p->Operation)
    {
    case DXGK_OPERATION_MAP_APERTURE_SEGMENT:
    {
        EPI_COUNT(W, PagingMap);
        if (p->MapApertureSegment.SegmentId != EPI_WDDM_SEG_APERTURE) { break; }
        const SIZE_T first = p->MapApertureSegment.OffsetInPages;
        const SIZE_T count = p->MapApertureSegment.NumberOfPages;
        PMDL mdl = p->MapApertureSegment.pMdl;
        const SIZE_T mdlPages = (mdl != NULL)
            ? ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(mdl), MmGetMdlByteCount(mdl)) : 0;
        if (first > EPI_WDDM_APERTURE_PAGES || count > EPI_WDDM_APERTURE_PAGES - first ||
            p->MapApertureSegment.MdlOffset > mdlPages || count > mdlPages - p->MapApertureSegment.MdlOffset)
        {
            EPI_COUNT(W, PagingError);
            break;
        }
        // Applied now (ROS); the aperture is only read by the CPU engine through GpuMmu PTEs.
        const PPFN_NUMBER pfn = MmGetMdlPfnArray(mdl);
        for (SIZE_T i = 0; i < count; ++i) { W->Aperture[first + i] = pfn[p->MapApertureSegment.MdlOffset + i]; }
        break;
    }
    case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
    {
        EPI_COUNT(W, PagingUnmap);
        if (p->UnmapApertureSegment.SegmentId != EPI_WDDM_SEG_APERTURE) { break; }
        const SIZE_T first = p->UnmapApertureSegment.OffsetInPages;
        const SIZE_T count = p->UnmapApertureSegment.NumberOfPages;
        if (first > EPI_WDDM_APERTURE_PAGES || count > EPI_WDDM_APERTURE_PAGES - first)
        {
            EPI_COUNT(W, PagingError);
            break;
        }
        for (SIZE_T i = 0; i < count; ++i) { W->Aperture[first + i] = 0; }
        break;
    }
    case DXGK_OPERATION_FILL:
    case DXGK_OPERATION_TRANSFER:
    case DXGK_OPERATION_VIRTUAL_FILL:
    case DXGK_OPERATION_VIRTUAL_TRANSFER:
    case DXGK_OPERATION_FLUSH_TLB:
    {
        if (p->Operation == DXGK_OPERATION_FILL) { EPI_COUNT(W, PagingFill); }
        else if (p->Operation == DXGK_OPERATION_TRANSFER) { EPI_COUNT(W, PagingTransfer); }
        else if (p->Operation == DXGK_OPERATION_FLUSH_TLB)
        {
            EPI_COUNT(W,TlbFlushes);
            KIRQL irql; KeAcquireSpinLock(&W->QueueLock,&irql);
            ++W->RootState.FlushCount;
            W->RootState.LastFlushRootPa=p->FlushTlb.RootPageTableAddress.SegmentId==0 ?
                p->FlushTlb.RootPageTableAddress.SegmentOffset : 0;
            KeReleaseSpinLock(&W->QueueLock,irql);
        }
        const ULONG bytes = EPI_PREC_ALIGN((ULONG)(sizeof(EPI_PAGING_REC) + sizeof(DXGKARG_BUILDPAGINGBUFFER)));
        if (p->DmaSize < bytes) { return EpiPagingNoSpace(W); }
        EPI_PAGING_REC* h = reinterpret_cast<EPI_PAGING_REC*>(pos);
        h->Kind = EPI_PREC_OP;
        h->Bytes = bytes;
        *reinterpret_cast<DXGKARG_BUILDPAGINGBUFFER*>(h + 1) = *p;   // executed later by the worker (ROS)
        pos += bytes;
        break;
    }
    case DXGK_OPERATION_UPDATE_PAGE_TABLE:
    {
        // CPU_VIRTUAL: the worker writes the entries at PageTableAddress.CpuVirtual, in order with the other
        // operations of the buffer.
        const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* u = &p->UpdatePageTable;
        EPI_COUNT(W, PtUpdates);
        if (W->Profile != EPI_WDDM_PROFILE_GPUMMU || u->PageTableAddress.CpuVirtual == NULL ||
            u->pPageTableEntries == NULL || u->PageTableLevel >= EPI_PT_LEVELS ||
            u->StartIndex > EPI_PT_ENTRIES_AT(u->PageTableLevel) ||
            u->NumPageTableEntries > EPI_PT_ENTRIES_AT(u->PageTableLevel) - u->StartIndex)
        {
            EPI_COUNT(W, PtBad);
            break;
        }
        const ULONG n = u->Flags.Repeat ? 1 : u->NumPageTableEntries;
        const ULONG bytes = EPI_PREC_ALIGN((ULONG)(sizeof(EPI_PTE_REC) + n * sizeof(DXGK_PTE)));
        if (p->DmaSize < bytes) { return EpiPagingNoSpace(W); }
        EPI_PTE_REC* r = reinterpret_cast<EPI_PTE_REC*>(pos);
        r->H.Kind = EPI_PREC_PTE;
        r->H.Bytes = bytes;
        r->Table = static_cast<ULONGLONG*>(u->PageTableAddress.CpuVirtual);
        r->Start = u->StartIndex;
        r->Count = u->NumPageTableEntries;
        r->Repeat = u->Flags.Repeat ? 1 : 0;
        r->Level = u->PageTableLevel;
        RtlCopyMemory(r + 1, u->pPageTableEntries, (SIZE_T)n * sizeof(DXGK_PTE));
        pos += bytes;
        break;
    }
    case DXGK_OPERATION_DISCARD_CONTENT:
        EPI_COUNT(W, PagingDiscard);
        break;
    default:
        EPI_COUNT(W, PagingOther);   // counted per operation in PagingOp
        break;
    }
    p->pDmaBuffer = pos;
    // Record the buffer when it is new (nothing written yet). ROS takes DmaSize == PagingBufferSize as new; VidMm
    // in WDDM 2 may give another size (section 9.21.76), so a buffer is also new when the private data does not
    // describe a paging buffer that contains the current position.
    const EPI_DMABUF_INFO* old = static_cast<const EPI_DMABUF_INFO*>(p->pDmaBufferPrivateData);
    if (old == NULL || p->DmaBufferPrivateDataSize < sizeof(*old))
    {
        EPI_COUNT(W, PagingPrivBad);
        return STATUS_SUCCESS;
    }
    const BOOLEAN fresh = (p->DmaSize == EPI_WDDM_PAGING_BUFFER_SIZE || old->Magic != EPI_DMABUF_MAGIC ||
                           old->Kind != EPI_DMA_PAGING || start < old->Buffer || start > old->Buffer + old->Size)
                          ? TRUE : FALSE;
    if (fresh)
    {
        EPI_COUNT(W, PagingFresh);
        InterlockedExchange(&EPI_T(W, PagingFreshSize), (LONG)p->DmaSize);
        EpiDmaInfo(p->pDmaBufferPrivateData, p->DmaBufferPrivateDataSize, EPI_DMA_PAGING, start, p->DmaSize);
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmPreemptCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_PREEMPTCOMMAND p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiPreemptCommand);
    // DMA buffer boundary: drop what has not started; the worker reports DMA_PREEMPTED after the running buffer.
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    while (!IsListEmpty(&W->Queue)) { InsertTailList(&W->Free, RemoveHeadList(&W->Queue)); }
    W->PreemptPending = TRUE;
    W->PreemptFence = p->PreemptionFenceId;
    KeReleaseSpinLock(&W->QueueLock, irql);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmQueryCurrentFence(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYCURRENTFENCE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiQueryCurrentFence);
    p->CurrentFence = (UINT)W->LastDoneFence;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmResetFromTimeout(IN_CONST_HANDLE hAdapter)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiResetFromTimeout);
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    while (!IsListEmpty(&W->Queue)) { InsertTailList(&W->Free, RemoveHeadList(&W->Queue)); }
    W->PreemptPending = FALSE;
    W->ResetEpoch++;
    KeReleaseSpinLock(&W->QueueLock, irql);
    EpiW3bCancel();   // W-3b-1: an in-flight fence is no longer reported by the ISR
    EPI_COUNT(W, Resets);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmRestartFromTimeout(IN_CONST_HANDLE hAdapter)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiRestartFromTimeout); }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmEscape(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_ESCAPE p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiEscape); }
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY EpiWddmCollectDbgInfo(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_COLLECTDBGINFO p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiCollectDbgInfo); }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmGetNodeMetadata(IN_CONST_HANDLE hAdapter, UINT NodeOrdinal, OUT_PDXGKARG_GETNODEMETADATA p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiGetNodeMetadata); }
    RtlZeroMemory(p, sizeof(*p));
    p->EngineType = DXGK_ENGINE_TYPE_3D;
    RtlStringCbPrintfW(p->FriendlyName, sizeof(p->FriendlyName), L"3DNode%02X", NodeOrdinal);
    p->GpuMmuSupported = (W != NULL && W->Profile == EPI_WDDM_PROFILE_GPUMMU) ? TRUE : FALSE;
    return STATUS_SUCCESS;
}

// ---- W-1b: engine reset, power, clock, process and GpuMmu DDIs (ROS / COS DDI table) ----

NTSTATUS APIENTRY EpiWddmQueryDependentEngineGroup(IN_CONST_HANDLE hAdapter, INOUT_DXGKARG_QUERYDEPENDENTENGINEGROUP p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiQueryDependentEngineGroup);
    p->DependentNodeOrdinalMask = 0;   // ROS
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmQueryEngineStatus(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYENGINESTATUS p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiQueryEngineStatus);
    p->EngineStatus.Responsive = 1;    // the CPU engine always runs (ROS, COS)
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmResetEngine(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_RESETENGINE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiResetEngine);
    // As ResetFromTimeout; everything submitted counts as done (COS).
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    while (!IsListEmpty(&W->Queue)) { InsertTailList(&W->Free, RemoveHeadList(&W->Queue)); }
    W->PreemptPending = FALSE;
    W->ResetEpoch++;
    const LONG last = EPI_T(W, LastSubmitFence);
    InterlockedExchange(&W->LastDoneFence, last);
    KeReleaseSpinLock(&W->QueueLock, irql);
    EpiW3bCancel();   // W-3b-1
    p->LastAbortedFenceId = (UINT)last;
    EPI_COUNT(W, EngineResets);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmCancelCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_CANCELCOMMAND p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiCancelCommand); }
    return STATUS_NOT_IMPLEMENTED;     // CancelCommandAware is not set (ROS)
}

NTSTATUS APIENTRY EpiWddmSetPowerComponentFState(IN_CONST_HANDLE DriverContext, UINT ComponentIndex, UINT FState)
{
    UNREFERENCED_PARAMETER(ComponentIndex);
    UNREFERENCED_PARAMETER(FState);
    EPI_WDDM* W = EpiW(DriverContext);
    if (W != NULL) { EpiDdi(W, EpiDdiSetPowerComponentFState); }
    return STATUS_SUCCESS;             // no power components (NUMPOWERCOMPONENTS = 0)
}

NTSTATUS APIENTRY EpiWddmPowerRuntimeControlRequest(IN_CONST_HANDLE DriverContext, IN LPCGUID PowerControlCode,
                                                    IN OPTIONAL PVOID InBuffer, IN SIZE_T InBufferSize,
                                                    OUT OPTIONAL PVOID OutBuffer, IN SIZE_T OutBufferSize,
                                                    OUT OPTIONAL PSIZE_T BytesReturned)
{
    UNREFERENCED_PARAMETER(PowerControlCode);
    UNREFERENCED_PARAMETER(InBuffer);
    UNREFERENCED_PARAMETER(InBufferSize);
    UNREFERENCED_PARAMETER(OutBuffer);
    UNREFERENCED_PARAMETER(OutBufferSize);
    if (BytesReturned != NULL) { *BytesReturned = 0; }
    EPI_WDDM* W = EpiW(DriverContext);
    if (W != NULL) { EpiDdi(W, EpiDdiPowerRuntimeControlRequest); }
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY EpiWddmCalibrateGpuClock(IN_CONST_HANDLE hAdapter, IN UINT32 NodeOrdinal, IN UINT32 EngineOrdinal,
                                           OUT_PDXGKARG_CALIBRATEGPUCLOCK p)
{
    UNREFERENCED_PARAMETER(NodeOrdinal);
    UNREFERENCED_PARAMETER(EngineOrdinal);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiCalibrateGpuClock); }
    // The CPU engine's clock is the CPU performance counter.
    LARGE_INTEGER f;
    const LARGE_INTEGER t = KeQueryPerformanceCounter(&f);
    RtlZeroMemory(p, sizeof(*p));
    p->GpuFrequency = (ULONGLONG)f.QuadPart;
    p->GpuClockCounter = (ULONGLONG)t.QuadPart;
    p->CpuClockCounter = (ULONGLONG)t.QuadPart;
    return STATUS_SUCCESS;
}

VOID APIENTRY EpiWddmSetStablePowerState(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiSetStablePowerState); }
}

NTSTATUS EpiWddmNotifyAcpiEvent(IN_CONST_PVOID MiniportDeviceContext, IN_DXGK_EVENT_TYPE EventType, IN_ULONG Event,
                                IN_PVOID Argument, OUT_PULONG AcpiFlags)
{
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(Event);
    UNREFERENCED_PARAMETER(Argument);
    *AcpiFlags = 0;
    EPI_WDDM* W = EpiW(const_cast<PVOID>(MiniportDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiNotifyAcpiEvent); }
    return STATUS_SUCCESS;
}

// WDDM 2.4 display diagnostics (section 9.21.81). Registered in v97 on the guess that they caused the WDDM 2.4
// StartDevice failure; they are never called (v97 and v98 still fail). No diagnostic types are offered and every
// reporting request is accepted as a no-op.
NTSTATUS APIENTRY EpiWddmQueryDiagnosticTypesSupport(IN_CONST_PVOID MiniportDeviceContext,
                                                     INOUT_PDXGKARG_QUERYDIAGNOSTICTYPESSUPPORT p)
{
    RtlZeroMemory(&p->NoninvasiveTypes, sizeof(p->NoninvasiveTypes));
    RtlZeroMemory(&p->InvasiveTypes, sizeof(p->InvasiveTypes));
    EPI_WDDM* W = EpiW(const_cast<PVOID>(MiniportDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryDiagnosticTypesSupport); }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmControlDiagnosticReporting(IN_CONST_PVOID MiniportDeviceContext,
                                                    IN_PDXGKARG_CONTROLDIAGNOSTICREPORTING p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(const_cast<PVOID>(MiniportDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiControlDiagnosticReporting); }
    return STATUS_SUCCESS;
}

// WDDM 2.4 exclusive access (section 9.21.83). Microsoft's IOMMU-based GPU isolation page says a WDDM 2.4 KMD must
// implement this pair; dxgkrnl calls it around an IOMMU domain switch, with the scheduler suspended, and the GPU must
// not touch system memory in between. The v98 split test showed that DRIVERCAPS.WDDMVersion >= 2.4 (not the DDI
// version) makes StartDevice fail with no DDI called, and these two were still NULL.
// W-1 submits nothing to the GPU (the CP is not started), so there is nothing to quiesce and both are no-ops. Once GPU
// work runs, Begin must wait for the GPU to be idle and stop its DMA; that part belongs to the GPU code, not here.
NTSTATUS APIENTRY EpiWddmBeginExclusiveAccess(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_BEGINEXCLUSIVEACCESS p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiBeginExclusiveAccess); }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmEndExclusiveAccess(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_ENDEXCLUSIVEACCESS p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiEndExclusiveAccess); }
    return STATUS_SUCCESS;
}

// WDDM 2.4 virtual machine data (section 9.21.84). v99 still failed with ExclusiveAccess registered (never called).
// The compute-only sample (COS, WDDM 2.6) registers exactly one WDDM 2.4 DDI, this one, and fails it; the WDDM 2.4
// StartDevice failure comes right before "GPU virtualization initialization". Epinephrine has no GPU
// paravirtualization, so a call is recorded and refused.
NTSTATUS APIENTRY EpiWddmSetVirtualMachineData(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETVIRTUALMACHINEDATA p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiSetVirtualMachineData); }
    return STATUS_NOT_SUPPORTED;
}

VOID EpiWddmControlEtwLogging(IN_BOOLEAN Enable, IN_ULONG Flags, IN_UCHAR Level)
{
    UNREFERENCED_PARAMETER(Enable);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Level);
}

NTSTATUS APIENTRY EpiWddmFormatHistoryBuffer(IN_CONST_HANDLE hContext, IN DXGKARG_FORMATHISTORYBUFFER* p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    if (c != NULL) { EpiDdi(c->Dev->W, EpiDdiFormatHistoryBuffer); }
    return STATUS_NOT_SUPPORTED;       // no history buffers are written
}

NTSTATUS APIENTRY EpiWddmCreateProcess(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEPROCESS p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiCreateProcess);
    EPI_PROCESS* pr = static_cast<EPI_PROCESS*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*pr), EPI_WDDM_TAG));
    if (pr == NULL) { EpiFail(W, EpiDdiCreateProcess, STATUS_NO_MEMORY); return STATUS_NO_MEMORY; }
    pr->Magic = EPI_PROC_MAGIC;
    pr->hDxgkProcess = p->hDxgkProcess;
    p->hKmdProcess = pr;
    const LONG live = InterlockedIncrement(&EPI_T(W, ProcLive));
    if (live > (LONG)W->T.ProcMax) { InterlockedExchange(&EPI_T(W, ProcMax), live); }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmDestroyProcess(IN_CONST_HANDLE hAdapter, IN_CONST_HANDLE hKmdProcess)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiDestroyProcess); }
    EPI_PROCESS* pr = static_cast<EPI_PROCESS*>(hKmdProcess);
    if (pr == NULL || pr->Magic != EPI_PROC_MAGIC) { return STATUS_INVALID_PARAMETER; }
    pr->Magic = 0;
    ExFreePoolWithTag(pr, EPI_WDDM_TAG);
    if (W != NULL) { InterlockedDecrement(&EPI_T(W, ProcLive)); }
    return STATUS_SUCCESS;
}

SIZE_T APIENTRY EpiWddmGetRootPageTableSize(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_GETROOTPAGETABLESIZE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiGetRootPageTableSize); }
    p->NumberOfPte = EPI_PT_ENTRIES_AT(EPI_PT_LEVELS - 1);   // the root has a fixed size (L1, 64 entries)
    return EPI_PT_BYTES_AT(EPI_PT_LEVELS - 1);
}

VOID APIENTRY EpiWddmSetRootPageTable(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETROOTPAGETABLE p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    EPI_WDDM_CONTEXT* c = EpiCtx(p->hContext);
    if (W == NULL || c == NULL) { return; }
    EpiDdi(W, EpiDdiSetRootPageTable);
    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    c->RootSeg = p->Address.SegmentId;
    c->RootOffset = p->Address.SegmentOffset;
    c->RootEntries = p->NumEntries;
    c->RootGeneration=++W->RootState.Generation;
    W->RootState.RootPa=p->Address.SegmentId==0 ? p->Address.SegmentOffset : 0;
    KeReleaseSpinLock(&W->QueueLock, irql);
    EPI_COUNT(W, RootSets);
    InterlockedExchange(&EPI_T(W, LastRootSeg), (LONG)p->Address.SegmentId);
    InterlockedExchange(&EPI_T(W, LastRootLow), (LONG)(ULONG)p->Address.SegmentOffset);
    InterlockedExchange(&EPI_T(W, LastRootHigh), (LONG)(ULONG)(p->Address.SegmentOffset >> 32));
}

// ---- display DDIs that are new in full mode ----

// Up to DIRQL: only interlocked writes and KeInsertQueueDpc.
static VOID EpiWddmFlipTo(EPI_WDDM* W, UINT Source, UINT Segment, PHYSICAL_ADDRESS Address, HANDLE hAllocation)
{
    const EPI_ALLOCATION* a = EpiAlloc(hAllocation);
    if (a == NULL) { EPI_COUNT(W, FlipNoAlloc); }
    InterlockedIncrement(&W->FlipSeq);   // odd: writing
    W->Flip.Source = Source;
    W->Flip.Segment = Segment;
    W->Flip.Address = Address.QuadPart;
    W->Flip.Width = a ? a->Desc.Width : 0;
    W->Flip.Height = a ? a->Desc.Height : 0;
    W->Flip.Pitch = a ? a->Desc.Pitch : 0;
    InterlockedIncrement(&W->FlipSeq);   // even: done
    InterlockedExchange(&EPI_T(W, LastFlipSeg), (LONG)Segment);
    InterlockedExchange(&EPI_T(W, LastFlipAddr), (LONG)Address.LowPart);
    EPI_COUNT(W, Flips);
    KeInsertQueueDpc(&W->FlipDpc, NULL, NULL);
}

NTSTATUS APIENTRY EpiWddmSetVidPnSourceAddress(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSetVidPnSourceAddress);
    if (p->VidPnSourceId >= MAX_VIEWS) { return STATUS_INVALID_PARAMETER; }
    EpiWddmFlipTo(W, p->VidPnSourceId, p->PrimarySegment, p->PrimaryAddress, p->hAllocation);
    return STATUS_SUCCESS;
}

// Section 9.21.94: dxgkrnl calls these at DIRQL for flips even though no overlay planes are reported. There is one
// plane (the primary): show the lowest enabled layer the same way as SetVidPnSourceAddress.
template <typename PLANE>
static NTSTATUS EpiWddmFlipPlanes(EPI_WDDM* W, UINT Source, UINT Count, const PLANE* Planes)
{
    InterlockedExchange(&EPI_T(W, FlipMpoLastPlanes), (LONG)Count);
    if (Source >= MAX_VIEWS) { return STATUS_INVALID_PARAMETER; }
    const PLANE* pick = NULL;
    for (UINT i = 0; Planes != NULL && i < Count; ++i)
    {
        if (Planes[i].Enabled && (pick == NULL || Planes[i].LayerIndex < pick->LayerIndex)) { pick = &Planes[i]; }
    }
    if (pick == NULL) { EPI_COUNT(W, FlipMpoNoPlane); return STATUS_SUCCESS; }
    EpiWddmFlipTo(W, Source, pick->AllocationSegment, pick->AllocationAddress, pick->hAllocation);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY EpiWddmSetVidPnSourceAddressMpo(IN_CONST_HANDLE hAdapter,
                                                  IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSetVidPnSourceAddress);
    EPI_COUNT(W, FlipMpo);
    return EpiWddmFlipPlanes(W, p->VidPnSourceId, p->PlaneCount, p->pPlanes);
}

NTSTATUS APIENTRY EpiWddmSetVidPnSourceAddressMpo2(IN_CONST_HANDLE hAdapter,
                                                   IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2 p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSetVidPnSourceAddress);
    EPI_COUNT(W, FlipMpo2);
    return EpiWddmFlipPlanes(W, p->VidPnSourceId, p->PlaneCount, p->pPlanes);
}

NTSTATUS APIENTRY EpiWddmSetPalette(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETPALETTE p)
{
    UNREFERENCED_PARAMETER(p);
    EPI_WDDM* W = EpiW(hAdapter);
    if (W != NULL) { EpiDdi(W, EpiDdiSetPalette); }
    return STATUS_SUCCESS;   // 32 bpp only
}

NTSTATUS APIENTRY EpiWddmCommitVidPn(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_COMMITVIDPN_CONST p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return BddDdiCommitVidPn(hAdapter, p); }
    EpiDdi(W, EpiDdiCommitVidPn);
    // The commit maps and unmaps the framebuffer: keep the CPU scanout out while it runs.
    KeWaitForSingleObject(&W->ScanLock, Executive, KernelMode, FALSE, NULL);
    const NTSTATUS st = BddDdiCommitVidPn(hAdapter, p);
    KeSetEvent(&W->ScanLock, 0, FALSE);
    if (!NT_SUCCESS(st)) { EpiFail(W, EpiDdiCommitVidPn, st); }
    return st;
}


// ---- display DDIs counted, then handled by the display-only code (section 9.21.78) ----

static NTSTATUS APIENTRY EpiWddmQueryChildRelations(
    VOID* pDeviceContext,
    DXGK_CHILD_DESCRIPTOR* pChildRelations,
    ULONG ChildRelationsSize)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(pDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryChildRelations); }
    const NTSTATUS st = BddDdiQueryChildRelations(pDeviceContext, pChildRelations, ChildRelationsSize);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiQueryChildRelations, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmQueryChildStatus(
    VOID* pDeviceContext,
    DXGK_CHILD_STATUS* pChildStatus,
    BOOLEAN NonDestructiveOnly)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(pDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryChildStatus); }
    const NTSTATUS st = BddDdiQueryChildStatus(pDeviceContext, pChildStatus, NonDestructiveOnly);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiQueryChildStatus, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmQueryDeviceDescriptor(
    VOID* pDeviceContext,
    ULONG ChildUid,
    DXGK_DEVICE_DESCRIPTOR* pDeviceDescriptor)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(pDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryDeviceDescriptor); }
    const NTSTATUS st = BddDdiQueryDeviceDescriptor(pDeviceContext, ChildUid, pDeviceDescriptor);
    if (W != NULL && !NT_SUCCESS(st) && st != STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA) { EpiFail(W, EpiDdiQueryDeviceDescriptor, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmSetPowerState(
    VOID* pDeviceContext,
    ULONG HardwareUid,
    DEVICE_POWER_STATE DevicePowerState,
    POWER_ACTION ActionType)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(pDeviceContext));
    if (W != NULL) { EpiDdi(W, EpiDdiSetPowerState); }
    const NTSTATUS st = BddDdiSetPowerState(pDeviceContext, HardwareUid, DevicePowerState, ActionType);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiSetPowerState, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmControlInterrupt(
    CONST HANDLE hAdapter,
    CONST DXGK_INTERRUPT_TYPE InterruptType,
    BOOLEAN EnableInterrupt)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiControlInterrupt); }
    const NTSTATUS st = BddDdiControlInterrupt(hAdapter, InterruptType, EnableInterrupt);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiControlInterrupt, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmSetPointerPosition(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETPOINTERPOSITION* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiSetPointerPosition); }
    const NTSTATUS st = BddDdiSetPointerPosition(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiSetPointerPosition, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmSetPointerShape(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETPOINTERSHAPE* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiSetPointerShape); }
    const NTSTATUS st = BddDdiSetPointerShape(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiSetPointerShape, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmIsSupportedVidPn(
    CONST HANDLE hAdapter,
    DXGKARG_ISSUPPORTEDVIDPN* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiIsSupportedVidPn); }
    const NTSTATUS st = BddDdiIsSupportedVidPn(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiIsSupportedVidPn, st); }
    if (W != NULL && NT_SUCCESS(st) && !p->IsVidPnSupported) { EPI_COUNT(W, VidPnUnsupported); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmRecommendFunctionalVidPn(
    CONST HANDLE hAdapter,
    CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN* CONST p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiRecommendFunctionalVidPn); }
    const NTSTATUS st = BddDdiRecommendFunctionalVidPn(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiRecommendFunctionalVidPn, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmEnumVidPnCofuncModality(
    CONST HANDLE hAdapter,
    CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY* CONST p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiEnumVidPnCofuncModality); }
    const NTSTATUS st = BddDdiEnumVidPnCofuncModality(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiEnumVidPnCofuncModality, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmSetVidPnSourceVisibility(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETVIDPNSOURCEVISIBILITY* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiSetVidPnSourceVisibility); }
    const NTSTATUS st = BddDdiSetVidPnSourceVisibility(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiSetVidPnSourceVisibility, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmUpdateActiveVidPnPresentPath(
    CONST HANDLE hAdapter,
    CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH* CONST p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiUpdateActiveVidPnPresentPath); }
    const NTSTATUS st = BddDdiUpdateActiveVidPnPresentPath(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiUpdateActiveVidPnPresentPath, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmRecommendMonitorModes(
    CONST HANDLE hAdapter,
    CONST DXGKARG_RECOMMENDMONITORMODES* CONST p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiRecommendMonitorModes); }
    const NTSTATUS st = BddDdiRecommendMonitorModes(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiRecommendMonitorModes, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmGetScanLine(
    CONST HANDLE hAdapter,
    DXGKARG_GETSCANLINE* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiGetScanLine); }
    const NTSTATUS st = BddDdiGetScanLine(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiGetScanLine, st); }
    return st;
}

static NTSTATUS APIENTRY EpiWddmQueryVidPnHWCapability(
    CONST HANDLE hAdapter,
    DXGKARG_QUERYVIDPNHWCAPABILITY* p)
{
    EPI_WDDM* W = EpiW(const_cast<HANDLE>(hAdapter));
    if (W != NULL) { EpiDdi(W, EpiDdiQueryVidPnHWCapability); }
    const NTSTATUS st = BddDdiQueryVidPnHWCapability(hAdapter, p);
    if (W != NULL && !NT_SUCCESS(st)) { EpiFail(W, EpiDdiQueryVidPnHWCapability, st); }
    return st;
}

// ---- DriverEntry (RosKmdGlobal.cpp) ----

#pragma code_seg(push)
#pragma code_seg("PAGE")

NTSTATUS EpiWddmDriverEntry(_In_ DRIVER_OBJECT* pDriverObject, _In_ UNICODE_STRING* pRegistryPath)
{
    PAGED_CODE();
    DRIVER_INITIALIZATION_DATA d;
    RtlZeroMemory(&d, sizeof(d));
    d.Version = EpiWddmDdiVersionFor(g_EpiWddmProfile);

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
    d.DxgkDdiControlInterrupt = EpiWddmControlInterrupt;   // CRTC_VSYNC in full mode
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
    }
    if (g_EpiWddmProfile == EPI_WDDM_PROFILE_GPUMMU)
    {
        d.DxgkDdiGetRootPageTableSize = EpiWddmGetRootPageTableSize; // COS with COS_GPUVA_SUPPORT
        d.DxgkDdiSetRootPageTable = EpiWddmSetRootPageTable;
    }

    return DxgkInitialize(pDriverObject, pRegistryPath, &d);
}

#pragma code_seg(pop)
