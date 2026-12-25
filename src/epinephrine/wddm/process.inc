// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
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
