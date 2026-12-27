// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - W-2b mailbox: page table (TLB) transactions of the paging worker on the GPU.
// Included by epi_wddm.cxx and tools/smmu_test/w5_test.cxx. Includer provides: EpiGpuSessionWake (epi_w3.hxx).
//
// One serialized WDDM worker submits; the GPU owner thread takes the request.
// Holding the worker keeps paging updates/fences behind this job until GPU detach.
static KSPIN_LOCK g_W2Lock=0;
static BOOLEAN g_W2Open=FALSE, g_W2Taken=FALSE;
static BOOLEAN g_W2Attached=FALSE; // from Open until Close (after the SMMU detach): the GPU may hold translations
struct EPI_W2_REQUEST { EPI_W2B_JOB Job; KEVENT Done; };
static EPI_W2_REQUEST* g_W2Request=NULL;
VOID EpiW2bOpen()
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    g_W2Open=TRUE; g_W2Attached=TRUE; KeReleaseSpinLock(&g_W2Lock,irql);
}
BOOLEAN EpiW2bTake(EPI_W2B_JOB* Job)
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    const BOOLEAN take=g_W2Open && g_W2Request!=NULL && !g_W2Taken;
    if (take) { *Job=g_W2Request->Job; g_W2Taken=TRUE; }
    KeReleaseSpinLock(&g_W2Lock,irql); return take;
}
BOOLEAN EpiW2bWaiting()
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    const BOOLEAN waiting=g_W2Open && g_W2Request!=NULL && !g_W2Taken;
    KeReleaseSpinLock(&g_W2Lock,irql); return waiting;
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
VOID EpiW2bStopAccepting()
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    g_W2Open=FALSE; // Complete/Close still own the current request until detach.
    KeReleaseSpinLock(&g_W2Lock,irql);
}
VOID EpiW2bClose()
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    g_W2Open=FALSE; g_W2Attached=FALSE;
    if (g_W2Request!=NULL)
    {
        g_W2Request->Job.Status=STATUS_DEVICE_NOT_READY;
        KeSetEvent(&g_W2Request->Done,0,FALSE);
        g_W2Request=NULL; g_W2Taken=FALSE;
    }
    KeReleaseSpinLock(&g_W2Lock,irql);
}

// STATUS_NOT_FOUND: no GPU is attached, so there is no TLB to flush. STATUS_DEVICE_NOT_READY: there is one, but it takes no
// request (it is stopping).
static NTSTATUS EpiW2bReady()
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    const NTSTATUS st=!g_W2Attached ? STATUS_NOT_FOUND :
        ((g_W2Open && g_W2Request==NULL) ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY);
    KeReleaseSpinLock(&g_W2Lock,irql); return st;
}

// Publishes the request and wakes the owner. The caller then waits for Request->Done. Without the wake an idle owner
// takes the request only when its wait times out (GmuIdleWaitMs, 100 ms), and every fence behind it waits as well.
static BOOLEAN EpiW2bPublish(EPI_W2_REQUEST* Request)
{
    KIRQL irql; KeAcquireSpinLock(&g_W2Lock,&irql);
    const BOOLEAN queued=g_W2Open && g_W2Request==NULL;
    if (queued) { g_W2Request=Request; g_W2Taken=FALSE; }
    KeReleaseSpinLock(&g_W2Lock,irql);
    if (queued) { EpiGpuSessionWake(); }
    return queued;
}
