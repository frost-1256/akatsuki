// SPDX-License-Identifier: MIT
#ifdef EPI_GPU_IRQ_HOST_TEST
#include "irq_shim.hxx"
#else
#include "BDD.hxx"
#endif
#include "epi_gpu_irq.hxx"

// Explicit default code section: ISR and synchronize callbacks must never inherit PAGE.
#pragma code_seg(push)
#pragma code_seg()
struct EPI_GPU_IRQ_STATE {
    volatile LONG Armed,Isrs,StormTrips,Streak,LastInt0,AfterClear;
    volatile LONG FaultMask,FirstFault; // sticky from arm to arm
    volatile LONG64 FirstIsrAt;
    volatile ULONG* Gpu;
    volatile ULONG* Fence;
    volatile ULONG *Gdscr, *GxHm;
};
// Default .data/.bss (nonpaged), independent of the pageable session allocation.
EPI_GPU_IRQ_STATE g_EpiGpuIrqState={};
#ifndef EPI_GPU_IRQ_HOST_TEST
static KEVENT g_EpiW5IrqEvent;
static KDPC g_EpiW5IrqDpc;
static volatile LONG g_EpiW5IrqInit=0;
#endif
static volatile LONG g_EpiW5IrqArmed=0;
static volatile LONG g_EpiW5IrqWakes=0;
struct EPI_GPU_IRQ_ARM { volatile ULONG* Gpu; volatile ULONG* Fence; volatile ULONG *Gdscr, *GxHm; };
struct EPI_GPU_IRQ_DISARM { BOOLEAN Live; ULONG Mask; };
#ifndef EPI_GPU_IRQ_HOST_TEST
__declspec(noinline) static VOID EpiGpuW5DpcRoutine(PKDPC,PVOID,PVOID,PVOID)
{
    InterlockedIncrement(&g_EpiW5IrqWakes);
    KeSetEvent(&g_EpiW5IrqEvent,IO_NO_INCREMENT,FALSE);
}
#endif
// Records the error bits of a status before it is cleared. The owner polls the register and then this mask (GmuP1Live), so
// it finds an error in one or the other.
static __forceinline ULONG EpiGpuIrqLatchFaults(ULONG Status)
{
    auto& s=g_EpiGpuIrqState;
    const ULONG faults=Status&EPI_GPU_IRQ_FAULT_BITS;
    if (faults!=0)
    {
        InterlockedCompareExchange(&s.FirstFault,static_cast<LONG>(Status),0);
        InterlockedOr(&s.FaultMask,static_cast<LONG>(faults));
        KeMemoryBarrier();
    }
    return faults;
}
// Caller: GX is live and no ISR call can use the registers.
static __forceinline ULONG EpiGpuIrqQuiesce(volatile ULONG* Gpu)
{
    WRITE_REGISTER_ULONG(Gpu+0x38,0);
    const ULONG mask=READ_REGISTER_ULONG(Gpu+0x38);
    EpiGpuIrqLatchFaults(READ_REGISTER_ULONG(Gpu+0x201));
    WRITE_REGISTER_ULONG(Gpu+0x37,EPI_GPU_IRQ_BIT);
    return mask;
}
__declspec(noinline) BOOLEAN EpiGpuIrqReadyFn(PVOID) { return TRUE; }
__declspec(noinline) BOOLEAN EpiGpuIrqArmFn(PVOID Context)
{
    EPI_GPU_IRQ_ARM* a=static_cast<EPI_GPU_IRQ_ARM*>(Context);
    auto& s=g_EpiGpuIrqState;
    s.Gpu=a->Gpu; s.Fence=a->Fence; s.Gdscr=a->Gdscr; s.GxHm=a->GxHm;
    InterlockedExchange(&s.Isrs,0); InterlockedExchange(&s.StormTrips,0);
    InterlockedExchange(&s.Streak,0); InterlockedExchange(&s.LastInt0,0);
    InterlockedExchange(&s.AfterClear,0); InterlockedExchange64(&s.FirstIsrAt,0);
    InterlockedExchange(&s.FaultMask,0); InterlockedExchange(&s.FirstFault,0);
    KeMemoryBarrier(); InterlockedExchange(&s.Armed,1);
    return TRUE;
}
// DIRQL equivalent of GmuGxRegReady under the OOB lease. No pageable owner context.
static __forceinline BOOLEAN EpiGpuIrqLive(const EPI_GPU_IRQ_STATE& s)
{
    return s.Gdscr && s.GxHm && (READ_REGISTER_ULONG(s.Gdscr)&0x80000000UL) &&
           !(READ_REGISTER_ULONG(s.GxHm)&0xC0);
}
__declspec(noinline) BOOLEAN EpiGpuIrqDisarmFn(PVOID Context)
{
    EPI_GPU_IRQ_DISARM* d=static_cast<EPI_GPU_IRQ_DISARM*>(Context);
    auto& s=g_EpiGpuIrqState;
    InterlockedExchange(&g_EpiW5IrqArmed,0);
    InterlockedExchange(&s.Armed,0); KeMemoryBarrier();
    // Masked in here: once Armed is 0 the ISR no longer claims a pending interrupt, which would then storm.
    d->Live=EpiGpuIrqLive(s);
    if (d->Live && s.Gpu!=NULL) { d->Mask=EpiGpuIrqQuiesce(s.Gpu); }
    s.Gpu=NULL; s.Fence=NULL; s.Gdscr=NULL; s.GxHm=NULL; return TRUE;
}
__declspec(noinline) BOOLEAN EpiGpuIsr(EPI_GPU_ISR_RESULT* Result)
{
    auto& s=g_EpiGpuIrqState;
    if (InterlockedCompareExchange(&s.Armed,0,0)==0) { return FALSE; }
    if (!EpiGpuIrqLive(s)) { return FALSE; }
    volatile ULONG* gpu=s.Gpu;
    const ULONG status=READ_REGISTER_ULONG(gpu+0x201);
    if (status==0) { return FALSE; }
    const ULONG faults=EpiGpuIrqLatchFaults(status); // before the clear below erases them
    WRITE_REGISTER_ULONG(gpu+0x37,status);
    const ULONG after=READ_REGISTER_ULONG(gpu+0x201);
    const BOOLEAN w5=(InterlockedCompareExchange(&g_EpiW5IrqArmed,0,0)!=0) ? TRUE : FALSE;
    Result->FenceSeq=*s.Fence; Result->Int0=status; Result->Error=(faults!=0) ? TRUE : FALSE;
    Result->Reserved[0]=w5 ? 1UL : 0UL; Result->Reserved[1]=Result->Reserved[2]=0;
#ifndef EPI_GPU_IRQ_HOST_TEST
    if (w5) { KeInsertQueueDpc(&g_EpiW5IrqDpc,NULL,NULL); }
#else
    if (w5) { InterlockedIncrement(&g_EpiW5IrqWakes); }
#endif
    InterlockedExchange(&s.LastInt0,static_cast<LONG>(status));
    InterlockedExchange(&s.AfterClear,static_cast<LONG>(after));
    ULONGLONG qpc=0;
    InterlockedCompareExchange64(&s.FirstIsrAt,static_cast<LONG64>(KeQueryInterruptTimePrecise(&qpc)),0);
    InterlockedIncrement(&s.Isrs);
    if (after==0) { InterlockedExchange(&s.Streak,0); }
    else if (InterlockedIncrement(&s.Streak)>EPI_GPU_IRQ_STORM_LIMIT)
    {
        WRITE_REGISTER_ULONG(gpu+0x38,0);
        InterlockedExchange(&s.Armed,0); InterlockedIncrement(&s.StormTrips);
    }
    return TRUE;
}
#pragma code_seg(pop)

ULONG EpiGpuIrqExpectedMask()
{ return InterlockedCompareExchange(&g_EpiGpuIrqState.Armed,0,0) ? EPI_GPU_IRQ_BIT : 0; }
static VOID EpiGpuIrqSuspend()
{
    InterlockedExchange(&g_EpiW5IrqArmed,0);
    InterlockedExchange(&g_EpiGpuIrqState.Armed,0);
}
ULONG EpiGpuIrqFaultMask(ULONG* First)
{
    if (First!=NULL) { *First=static_cast<ULONG>(InterlockedCompareExchange(&g_EpiGpuIrqState.FirstFault,0,0)); }
    return static_cast<ULONG>(InterlockedCompareExchange(&g_EpiGpuIrqState.FaultMask,0,0));
}
VOID EpiGpuIrqSnapshot(EPI_GPU_IRQ_TRACE* T)
{
    auto& s=g_EpiGpuIrqState;
    T->Isrs=InterlockedCompareExchange(&s.Isrs,0,0);
    T->StormTrips=InterlockedCompareExchange(&s.StormTrips,0,0);
    T->Streak=InterlockedCompareExchange(&s.Streak,0,0);
    T->LastInt0=InterlockedCompareExchange(&s.LastInt0,0,0);
    T->AfterClear=InterlockedCompareExchange(&s.AfterClear,0,0);
    T->Armed=InterlockedCompareExchange(&s.Armed,0,0);
    T->FirstIsrAt=InterlockedCompareExchange64(&s.FirstIsrAt,0,0);
    if (T->SubmittedAt && T->FirstIsrAt>=T->SubmittedAt)
    { T->FirstIsrUs=static_cast<ULONG>((T->FirstIsrAt-T->SubmittedAt+9)/10); }
}
NTSTATUS EpiGpuIrqTryArm(volatile ULONG* Gpu,volatile ULONG* Fence,volatile ULONG* Unmasked,
                        EPI_GPU_IRQ_LIVE_FN Live,PVOID Ctx,EPI_GPU_IRQ_TRACE* T, volatile ULONG* Gdscr, volatile ULONG* GxHm)
{
    ++T->ArmAttempts;
    BOOLEAN ret=FALSE;
    NTSTATUS st=EpiWddmSyncIsr(EpiGpuIrqReadyFn,NULL,&ret);
    if (NT_SUCCESS(st) && !ret) { st=STATUS_UNSUCCESSFUL; }
    if (!NT_SUCCESS(st)) { T->ArmStatus=st; return st; }
    if (!Live(Ctx)) { T->ArmStatus=STATUS_INVALID_DEVICE_STATE; return T->ArmStatus; }
    T->StatusBefore=READ_REGISTER_ULONG(Gpu+0x201);
    T->UnmaskedBefore=READ_REGISTER_ULONG(Unmasked);
    WRITE_REGISTER_ULONG(Gpu+0x37,EPI_GPU_IRQ_BIT);
    T->StatusAfter=READ_REGISTER_ULONG(Gpu+0x201);
    T->UnmaskedAfter=READ_REGISTER_ULONG(Unmasked);
    EPI_GPU_IRQ_ARM a={Gpu,Fence,Gdscr,GxHm};
#ifndef EPI_GPU_IRQ_HOST_TEST
    if (InterlockedCompareExchange(&g_EpiW5IrqInit,1,0)==0)
    {
        KeInitializeEvent(&g_EpiW5IrqEvent,SynchronizationEvent,FALSE);
        KeInitializeDpc(&g_EpiW5IrqDpc,EpiGpuW5DpcRoutine,NULL);
        InterlockedExchange(&g_EpiW5IrqInit,2);
    }
#endif
    ret=FALSE; st=EpiWddmSyncIsr(EpiGpuIrqArmFn,&a,&ret);
    if (NT_SUCCESS(st) && !ret) { st=STATUS_UNSUCCESSFUL; }
    if (NT_SUCCESS(st))
    {
        WRITE_REGISTER_ULONG(Gpu+0x38,EPI_GPU_IRQ_BIT);
        T->MaskReadback=READ_REGISTER_ULONG(Gpu+0x38);
        if (T->MaskReadback!=EPI_GPU_IRQ_BIT) { st=STATUS_IO_DEVICE_ERROR; }
    }
    T->ArmStatus=st; EpiGpuIrqSnapshot(T); return st;
}
NTSTATUS EpiGpuIrqDisarm(EPI_GPU_IRQ_TRACE* T)
{
    volatile ULONG* gpu=g_EpiGpuIrqState.Gpu;
    if (gpu==NULL) { T->DisarmStatus=STATUS_SUCCESS; return STATUS_SUCCESS; }
    EPI_GPU_IRQ_DISARM d={};
    BOOLEAN ret=FALSE;
    NTSTATUS st=EpiWddmSyncIsr(EpiGpuIrqDisarmFn,&d,&ret);
    if (NT_SUCCESS(st) && !ret) { st=STATUS_UNSUCCESSFUL; }
    T->KeepCx=NT_SUCCESS(st) ? 0 : 1;
    if (!NT_SUCCESS(st))
    {
        // Not synchronized: an ISR call may still be running, so the pointers stay. Later calls do nothing.
        EpiGpuIrqSuspend(); KeMemoryBarrier();
    }
    else if (!d.Live) { st=STATUS_INVALID_DEVICE_STATE; }
    else if (d.Mask!=0) { st=STATUS_IO_DEVICE_ERROR; }
    T->DisarmStatus=st;
    EpiGpuIrqSnapshot(T); return st;
}
NTSTATUS EpiGpuIrqWaitDelivery(EPI_GPU_IRQ_TRACE* T,ULONG Baseline)
{
    ULONGLONG qpc=0;
    const ULONGLONG begin=KeQueryInterruptTimePrecise(&qpc);
    do {
        EpiGpuIrqSnapshot(T);
        if (T->StormTrips) { T->TrialStatus=STATUS_IO_DEVICE_ERROR; break; }
        if (T->Isrs>Baseline) { T->TrialDone=1; T->TrialStatus=STATUS_SUCCESS; return STATUS_SUCCESS; }
        if (KeQueryInterruptTimePrecise(&qpc)-begin>=100000) { T->TrialStatus=STATUS_IO_TIMEOUT; break; }
        KeStallExecutionProcessor(20);
    } while (TRUE);
    EpiGpuIrqDisarm(T); return T->TrialStatus;
}
VOID EpiGpuIrqW5Arm()
{
#ifndef EPI_GPU_IRQ_HOST_TEST
    if (InterlockedCompareExchange(&g_EpiW5IrqInit,0,0)==2)
    {
        KeClearEvent(&g_EpiW5IrqEvent);
        InterlockedExchange(&g_EpiW5IrqArmed,1);
    }
#else
    InterlockedExchange(&g_EpiW5IrqArmed,1);
#endif
}
VOID EpiGpuIrqW5Disarm()
{
    InterlockedExchange(&g_EpiW5IrqArmed,0);
}
VOID EpiGpuIrqW5Wait(ULONG TimeoutMs)
{
#ifndef EPI_GPU_IRQ_HOST_TEST
    if (InterlockedCompareExchange(&g_EpiW5IrqInit,0,0)==2)
    {
        LARGE_INTEGER timeout;
        timeout.QuadPart=-static_cast<LONGLONG>(TimeoutMs)*10000LL;
        KeWaitForSingleObject(&g_EpiW5IrqEvent,Executive,KernelMode,FALSE,&timeout);
        return;
    }
#endif
    (void)TimeoutMs;
    KeStallExecutionProcessor(20);
}
