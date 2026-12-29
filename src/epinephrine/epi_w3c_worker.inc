// SPDX-License-Identifier: MIT
// ---- Section 9.21.98 W-3c: paging VIRTUAL_FILL / VIRTUAL_TRANSFER on the CP (2D blit) ----
// Included by epi_wddm.cxx after EpiRunFillVirtual / EpiRunTransferVirtual, and by tools/smmu_test/w3c_test.cxx.
// The includer provides EPI_WDDM (trace fields W3c*, VaFills, VaFillKb, VaXfers, VaXferKb), EPI_DMA_SUB, EPI_COUNT,
// EPI_T, EpiVaMap, EpiUnmapPage, EpiW2Cache, EpiRunFillVirtual, EpiRunTransferVirtual and EpiGpuSessionWake.
//
// The paging worker runs the records of a paging buffer in order. A record handed to the CP is finished (or redone
// on the CPU) before the next record runs, so PTE updates and later records keep their order. One job at a time.

static KSPIN_LOCK g_W3cLock=0;
static ULONG g_W3cOps=0;                     // ops the owner accepts; 0 while closed
static BOOLEAN g_W3cEverOpened=FALSE, g_W3cTaken=FALSE;
struct EPI_W3C_REQUEST { EPI_W3C_JOB Job; KEVENT Done; };
static EPI_W3C_REQUEST* g_W3cRequest=NULL;

VOID EpiW3cOpen(ULONG Ops)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3cLock,&irql);
    g_W3cOps=Ops&(EPI_W3C_OP_FILL|EPI_W3C_OP_COPY|EPI_W3C_ENDPOINTS);
    g_W3cEverOpened=TRUE;
    KeReleaseSpinLock(&g_W3cLock,irql);
}
BOOLEAN EpiW3cTake(EPI_W3C_JOB* Job)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3cLock,&irql);
    const BOOLEAN take=g_W3cOps!=0 && g_W3cRequest!=NULL && !g_W3cTaken;
    if (take) { *Job=g_W3cRequest->Job; g_W3cTaken=TRUE; }
    KeReleaseSpinLock(&g_W3cLock,irql); return take;
}
BOOLEAN EpiW3cWaiting()
{
    KIRQL irql; KeAcquireSpinLock(&g_W3cLock,&irql);
    const BOOLEAN waiting=g_W3cOps!=0 && g_W3cRequest!=NULL && !g_W3cTaken;
    KeReleaseSpinLock(&g_W3cLock,irql); return waiting;
}
// Only the owner's result fields are copied back: the worker verifies against its own copy of the request.
VOID EpiW3cComplete(const EPI_W3C_JOB* Job)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3cLock,&irql);
    if (g_W3cRequest!=NULL && g_W3cTaken)
    {
        g_W3cRequest->Job.Status=(Job->Status==STATUS_PENDING) ? STATUS_UNSUCCESSFUL : Job->Status;
        g_W3cRequest->Job.GpuUs=Job->GpuUs;
        KeSetEvent(&g_W3cRequest->Done,0,FALSE);
        g_W3cRequest=NULL; g_W3cTaken=FALSE;
    }
    KeReleaseSpinLock(&g_W3cLock,irql);
}
VOID EpiW3cStopAccepting()
{
    KIRQL irql; KeAcquireSpinLock(&g_W3cLock,&irql);
    g_W3cOps=0;
    KeReleaseSpinLock(&g_W3cLock,irql);
}
VOID EpiW3cClose()
{
    KIRQL irql; KeAcquireSpinLock(&g_W3cLock,&irql);
    g_W3cOps=0;
    if (g_W3cRequest!=NULL)
    {
        g_W3cRequest->Job.Status=STATUS_CANCELLED;
        KeSetEvent(&g_W3cRequest->Done,0,FALSE);
        g_W3cRequest=NULL; g_W3cTaken=FALSE;
    }
    KeReleaseSpinLock(&g_W3cLock,irql);
}

#define EPI_W3C_MIN_BYTES  4096ULL
#define EPI_W3C_VA_LIMIT   (1ULL<<36)

// Bytes from Va to the end of its page.
static __forceinline ULONGLONG EpiW3cPageLeft(ULONGLONG Va) { return PAGE_SIZE-(Va&(PAGE_SIZE-1)); }

#ifndef EPI_W3C_BATCH_HELPERS
// Before the job: every destination page must be mapped writable and every source page mapped; all of them are
// cleaned so the GPU reads memory that holds the CPU's data, and no dirty line is written back over the GPU's data.
static BOOLEAN EpiW3cPrepare(EPI_WDDM* W,const EPI_DMA_SUB* S,ULONGLONG Va,ULONGLONG Size,BOOLEAN Dst)
{
    while (Size!=0)
    {
        const ULONG chunk=(ULONG)((Size<EpiW3cPageLeft(Va)) ? Size : EpiW3cPageLeft(Va));
        BOOLEAN m=FALSE; ULONGLONG leaf=0;
        PUCHAR p=EpiVaMap(W,S,Va,Dst ? 0 : 1,&m,&leaf);
        if (p==NULL) { return FALSE; }
        const BOOLEAN ro=(leaf&EPI_LPAE_AP_RO)!=0;
        if (!(Dst && ro)) { EpiW2Cache(p,chunk,FALSE); }
        EpiUnmapPage(W,Dst ? 0 : 1,p-(Va&(PAGE_SIZE-1)),m);
        if (Dst && ro) { return FALSE; }
        Va+=chunk; Size-=chunk;
    }
    return TRUE;
}

// After the job: invalidate the destination (the GPU wrote memory behind the cache), then compare the first and last
// DWORD of every piece (a piece ends at a destination or source page boundary) with the pattern or the source.
// Returns FALSE on a mismatch or a page that can no longer be mapped. Every piece is invalidated even after a
// mismatch, so the CPU redo starts from memory.
static BOOLEAN EpiW3cFinish(EPI_WDDM* W,const EPI_DMA_SUB* S,const EPI_W3C_JOB* J,BOOLEAN Verify,BOOLEAN Endpoints)
{
    BOOLEAN ok=TRUE;
    ULONGLONG dst=J->DstVa, src=J->SrcVa, left=J->Size;
    const BOOLEAN copy=(J->Op==EPI_W3C_OP_COPY);
    while (left!=0)
    {
        ULONGLONG c=(left<EpiW3cPageLeft(dst)) ? left : EpiW3cPageLeft(dst);
        if (copy && EpiW3cPageLeft(src)<c) { c=EpiW3cPageLeft(src); }
        const ULONG chunk=(ULONG)c;
        BOOLEAN md=FALSE, ms=FALSE;
        PUCHAR pd=EpiVaMap(W,S,dst,0,&md);
        if (pd==NULL) { ok=FALSE; }
        else
        {
            EpiW2Cache(pd,chunk,TRUE);
            // Even in endpoint mode, invalidate every byte before CPU access.
            const BOOLEAN first=!Endpoints || dst==J->DstVa;
            const BOOLEAN finalWord=!Endpoints || left==chunk;
            if (Verify && ok && (first || finalWord))
            {
                const volatile ULONG* d=reinterpret_cast<const volatile ULONG*>(pd);
                const ULONG last=chunk/sizeof(ULONG)-1;
                if (copy)
                {
                    PUCHAR ps=EpiVaMap(W,S,src,1,&ms);
                    if (ps==NULL) { ok=FALSE; }
                    else
                    {
                        const volatile ULONG* s=reinterpret_cast<const volatile ULONG*>(ps);
                        if ((first && d[0]!=s[0]) || (finalWord && d[last]!=s[last])) { ok=FALSE; }
                        EpiUnmapPage(W,1,ps-(src&(PAGE_SIZE-1)),ms);
                    }
                }
                else if ((first && d[0]!=J->Pattern) || (finalWord && d[last]!=J->Pattern)) { ok=FALSE; }
            }
            EpiUnmapPage(W,0,pd-(dst&(PAGE_SIZE-1)),md);
        }
        dst+=chunk; if (copy) { src+=chunk; } left-=chunk;
    }
    return ok;
}
#endif // !EPI_W3C_BATCH_HELPERS

// Runs the op on the CP. FALSE: not handed to the CP (closed, disabled or not eligible); the caller runs it on the
// CPU. TRUE: done, either by the CP (verified) or, after a failure or mismatch, redone here on the CPU.
static BOOLEAN EpiW3cRun(EPI_WDDM* W,const EPI_DMA_SUB* S,EPI_W3C_JOB* J,
                         const DXGK_BUILDPAGINGBUFFER_FILLVIRTUAL* F,const DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL* T)
{
    KIRQL irql; KeAcquireSpinLock(&g_W3cLock,&irql);
    const BOOLEAN open=(g_W3cOps&J->Op)!=0 && g_W3cRequest==NULL;
    const BOOLEAN ever=g_W3cEverOpened;
    KeReleaseSpinLock(&g_W3cLock,irql);
    if (!open || W->T.W3cDisabled)
    {
        if (ever) { EPI_COUNT(W,W3cCpu); }
        return FALSE;
    }
    const ULONGLONG end=J->DstVa+J->Size, srcEnd=J->SrcVa+J->Size;
    BOOLEAN eligible=S->RootSeg==0 && S->RootOffset!=0 && (S->RootOffset&511)==0 && S->RootOffset<EPI_W3C_VA_LIMIT &&
                     (J->DstVa&3)==0 && (J->Size&3)==0 && J->Size>=EPI_W3C_MIN_BYTES &&
                     J->DstVa<EPI_W3C_VA_LIMIT && J->Size<=EPI_W3C_VA_LIMIT-J->DstVa && J->DstVa!=0;
    if (eligible && J->Op==EPI_W3C_OP_COPY)
    {
        eligible=(J->SrcVa&3)==0 && J->SrcVa!=0 && J->SrcVa<EPI_W3C_VA_LIMIT && J->Size<=EPI_W3C_VA_LIMIT-J->SrcVa &&
                 (srcEnd<=J->DstVa || end<=J->SrcVa);
    }
    ULONGLONG qpc=0;
    const ULONGLONG c0=KeQueryInterruptTimePrecise(&qpc);
    if (eligible) { eligible=EpiW3cPrepare(W,S,J->DstVa,J->Size,TRUE); }
    if (eligible && J->Op==EPI_W3C_OP_COPY) { eligible=EpiW3cPrepare(W,S,J->SrcVa,J->Size,FALSE); }
    if (!eligible) { EPI_COUNT(W,W3cCpu); return FALSE; }
    J->RootPa=S->RootOffset; J->Generation=S->RootGeneration;
    J->Status=STATUS_PENDING; J->GpuUs=0; J->Reserved=0;

    EPI_W3C_REQUEST request={}; KeInitializeEvent(&request.Done,NotificationEvent,FALSE);
    request.Job=*J;
    KeAcquireSpinLock(&g_W3cLock,&irql);
    const BOOLEAN queued=(g_W3cOps&J->Op)!=0 && g_W3cRequest==NULL;
    const BOOLEAN endpoints=(g_W3cOps&EPI_W3C_ENDPOINTS)!=0;
    if (queued) { g_W3cRequest=&request; g_W3cTaken=FALSE; }
    KeReleaseSpinLock(&g_W3cLock,irql);
    if (!queued) { EPI_COUNT(W,W3cCpu); return FALSE; }   // closed since the check; nothing was handed over
    EPI_COUNT(W,W3cJobs);
    EpiGpuSessionWake();
    const ULONGLONG t0=KeQueryInterruptTimePrecise(&qpc);
    // No timeout: the GPU may reference the root and pages until the owner completes or closes the job.
    KeWaitForSingleObject(&request.Done,Executive,KernelMode,FALSE,NULL);
    const ULONGLONG t1=KeQueryInterruptTimePrecise(&qpc);
    *J=request.Job;
    if (EpiGpuQuarantined()) { return TRUE; } // suppress CPU replay on a still-attached root
    const BOOLEAN verified=EpiW3cFinish(W,S,J,NT_SUCCESS(J->Status),endpoints);
    const ULONGLONG t2=KeQueryInterruptTimePrecise(&qpc);
    const ULONG us=(ULONG)((t1-t0)/10);
    InterlockedExchangeAdd(&EPI_T(W,W3cSumUs),(LONG)us);
    if (us>W->T.W3cMaxUs) { InterlockedExchange(&EPI_T(W,W3cMaxUs),(LONG)us); }
    InterlockedExchangeAdd(&EPI_T(W,W3cCacheUs),(LONG)(((t0-c0)+(t2-t1))/10));
    W->T.W3cLast=*J;
    if (NT_SUCCESS(J->Status) && verified)
    {
        EPI_COUNT(W,W3cGood);
        InterlockedExchangeAdd(&EPI_T(W,W3cKb),(LONG)(J->Size/1024));
        if (J->Op==EPI_W3C_OP_FILL) { EPI_COUNT(W,VaFills); InterlockedExchangeAdd(&EPI_T(W,VaFillKb),(LONG)(J->Size/1024)); }
        else { EPI_COUNT(W,VaXfers); InterlockedExchangeAdd(&EPI_T(W,VaXferKb),(LONG)(J->Size/1024)); }
        return TRUE;
    }
    // A failed job or a mismatch: the CPU writes the whole range again (a fill, or a copy whose ranges do not
    // overlap, gives the same result whatever the GPU wrote), then W-3c stays off for this adapter.
    if (NT_SUCCESS(J->Status)) { EPI_COUNT(W,W3cVerifyFail); J->Status=STATUS_DATA_ERROR; W->T.W3cLast.Status=STATUS_DATA_ERROR; }
    EPI_COUNT(W,W3cRedo);
    if (InterlockedExchange(&EPI_T(W,W3cDisabled),1)==0) { W->T.W3cLastBad=*J; }
    if (J->Op==EPI_W3C_OP_FILL) { EpiRunFillVirtual(W,S,F); } else { EpiRunTransferVirtual(W,S,T); }
    return TRUE;
}

static BOOLEAN EpiW3cFill(EPI_WDDM* W,const EPI_DMA_SUB* S,const DXGK_BUILDPAGINGBUFFER_FILLVIRTUAL* F)
{
    EPI_W3C_JOB j={};
    j.Op=EPI_W3C_OP_FILL; j.DstVa=F->DestinationVirtualAddress; j.Size=F->FillSizeInBytes; j.Pattern=F->FillPattern;
    return EpiW3cRun(W,S,&j,F,NULL);
}
static BOOLEAN EpiW3cTransfer(EPI_WDDM* W,const EPI_DMA_SUB* S,const DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL* T)
{
    EPI_W3C_JOB j={};
    j.Op=EPI_W3C_OP_COPY; j.DstVa=T->DestinationVirtualAddress; j.SrcVa=T->SourceVirtualAddress;
    j.Size=T->TransferSizeInBytes;
    return EpiW3cRun(W,S,&j,NULL,T);
}
