// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
#include "paging_records.inc"

// Bit positions exposed in EpiDiag/WddmPagingErrorMask; append only.
enum EPI_PAGING_FAULT {
    EpiPagingFillAlignment = 0,
    EpiPagingFillVa = 1,
    EpiPagingTransferVa = 2,
    EpiPagingBufferBounds = 3,
    EpiPagingRecordBounds = 4,
    EpiPagingPteSize = 5,
    EpiPagingOpSize = 6,
    EpiPagingApertureFill = 7,
    EpiPagingVidMemFill = 8,
    EpiPagingPhysicalTransfer = 9,
    EpiPagingUnknownOp = 10,
    EpiPagingMapBounds = 11,
    EpiPagingUnmapBounds = 12,
    EpiPagingChanged = 13,
};
static VOID EpiPagingError(EPI_WDDM* W,EPI_PAGING_FAULT Site,const EPI_DMA_SUB* S=NULL,
                           ULONG Pos=0,const EPI_PAGING_REC* H=NULL)
{
    if (InterlockedCompareExchange(&W->FaultPublished,1,0)==0)
    {
        ULONG* f=W->FirstFault;
        f[0]=1; f[1]=(ULONG)Site;
        if (S)
        {
            RtlCopyMemory(W->FirstRange,S->RangeInfo,sizeof(S->RangeInfo));
            W->FirstRange[6]=W->T.W3cJobs; W->FirstRange[7]=W->T.W3cGood;
            W->FirstRange[8]=W->T.W3cRedo; W->FirstRange[9]=W->T.W3cCpu;
            f[2]=S->Fence; f[3]=S->Start; f[4]=S->End; f[5]=Pos;
            f[6]=S->SubmitKind; f[7]=S->SubmitBytes;
            if (H) { f[8]=H->Kind; f[9]=H->Bytes; }
        }
        f[10]=W->T.PtUpdates; f[11]=W->T.PtEntries;
        InterlockedExchange(&W->FaultPublished,2);
    }
    InterlockedOr(&W->PagingErrorMask,1L<<Site);
    EPI_COUNT(W, PagingError);
}

// Section 9.21.93: maps [Offset, Offset + Size) of the aperture segment through its PFN table (MAP_APERTURE_SEGMENT).
// Returns NULL when out of range or a page is not mapped; otherwise *pMdl and *pBase are freed by EpiUnmapAperture.
static PUCHAR EpiMapAperture(_In_ EPI_WDDM* W, LONGLONG Offset, SIZE_T Size, _Out_ PMDL* pMdl, _Out_ PVOID* pBase)
{
    *pMdl = NULL;
    *pBase = NULL;
    const ULONGLONG total = W->ApertureSize;
    if (W->Aperture == NULL || Offset < 0 || Size == 0 || (ULONGLONG)Offset > total || Size > total - (ULONGLONG)Offset) { return NULL; }
    const SIZE_T first = (SIZE_T)Offset / PAGE_SIZE;
    const SIZE_T inPage = (SIZE_T)Offset % PAGE_SIZE;
    if (Size > (SIZE_T)MAXULONG - inPage) { return NULL; }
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
        if (W->Aperture == NULL || idx >= W->AperturePages) { return NULL; }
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
        if (W->Aperture == NULL || idx >= W->AperturePages || W->Aperture[idx] == 0) { return 0; }
        EPI_COUNT(W, PtAperture);
        return ((ULONGLONG)W->Aperture[idx] << PAGE_SHIFT) | (Address & (PAGE_SIZE - 1));
    }
    return 0;
}

// Section 9.21.95: DXGK_PTE -> stage 1 descriptor. Level 0 is the leaf (page descriptor), the others hold tables.
static ULONGLONG EpiPteToDesc(_Inout_ EPI_WDDM* W, const DXGK_PTE& e, ULONG Level)
{
    if (!e.Valid && !(Level == 0 && e.Zero)) { EPI_COUNT(W, PtInvalid); return 0; }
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
        readOnly = W->PrrActive ? FALSE : TRUE;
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

// Per-level page-table page cache (worker only). Reduces per-page MmUnmapLockedPages TLB shootdown IPIs
// by ~99.9% during large VIRTUAL_FILL / VIRTUAL_TRANSFER paging buffers. Always flushed at end of EpiWddmRunPaging.
static VOID EpiPtCacheFlush(_Inout_ EPI_WDDM* W)
{
    for (ULONG i = 0; i < EPI_PT_LEVELS; ++i)
    {
        if (W->PtCache[i].Va != NULL)
        {
            MmUnmapLockedPages(W->PtCache[i].Va, W->PtCache[i].Mdl);
            W->PtCache[i].Va = NULL;
            W->PtCache[i].Pa = 0;
        }
    }
}

static PUCHAR EpiPtMap(_Inout_ EPI_WDDM* W, ULONG Level, ULONGLONG Pa)
{
    const ULONGLONG page = Pa & ~(ULONGLONG)(PAGE_SIZE - 1);
    if (Level >= EPI_PT_LEVELS || page == 0) { return NULL; }
    const ULONGLONG base = (ULONGLONG)W->VidMemPa.QuadPart;
    if (page >= base && page - base < W->VidMemSize) { return W->VidMem + (page - base); }
    auto& c = W->PtCache[Level];
    if (c.Va != NULL && c.Pa == page) { return c.Va; }
    if (c.Va != NULL)
    {
        MmUnmapLockedPages(c.Va, c.Mdl);
        c.Va = NULL;
        c.Pa = 0;
    }
    if (c.Mdl == NULL) { return NULL; }
    MmInitializeMdl(c.Mdl, NULL, PAGE_SIZE);
    MmGetMdlPfnArray(c.Mdl)[0] = (PFN_NUMBER)(page / PAGE_SIZE);
    c.Mdl->MdlFlags |= MDL_PAGES_LOCKED;
    PUCHAR va = static_cast<PUCHAR>(MmMapLockedPagesSpecifyCache(c.Mdl, KernelMode, MmCached, NULL, FALSE,
                                                                 HighPagePriority | MdlMappingNoExecute));
    if (va == NULL) { return NULL; }
    c.Pa = page;
    c.Va = va;
    return va;
}

// Resolves GPU VA to physical address + optional leaf descriptor using the per-level PT cache.
static BOOLEAN EpiVaResolve(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, ULONGLONG Va,
                            _Out_ ULONGLONG* OutPa, _Out_opt_ ULONGLONG* Leaf=NULL)
{
    *OutPa = 0;
    if (Leaf != NULL) { *Leaf = 0; }
    // Section 9.21.95: the root is in system memory (segment 0, SegmentOffset = physical address); every level
    // below holds physical addresses, as the SMMU walks them.
    ULONGLONG pa = S->RootOffset;
    LONG level = EPI_PT_LEVELS - 1;
    if ((Va >> EPI_GPUVA_BITS) == 0 && S->RootSeg == 0 && pa != 0)
    {
        for (; level >= 0; --level)
        {
            const ULONG idx = (ULONG)(Va >> EPI_PT_SHIFT_AT(level)) & (EPI_PT_ENTRIES_AT(level) - 1);
            PUCHAR table = EpiPtMap(W, (ULONG)level, pa);
            if (table == NULL) { EPI_COUNT(W, VaMapFail); break; }
            const ULONGLONG e = reinterpret_cast<const ULONGLONG*>(table + (pa & (PAGE_SIZE - 1)))[idx];
            if (e == 0) { break; }
            if ((e & 3) != EPI_LPAE_VALID) { EPI_COUNT(W, WalkBadDesc); break; }
            if (level==0 && Leaf!=NULL) { *Leaf=e; }
            pa = e & EPI_LPAE_PA_MASK;
        }
        if (level < 0)
        {
            *OutPa = pa + (Va & (PAGE_SIZE - 1));
            return TRUE;
        }
    }
    EPI_COUNT(W, VaWalkFail);
    InterlockedExchange(&EPI_T(W, LastWalkVaLow), (LONG)(ULONG)Va);
    InterlockedExchange(&EPI_T(W, LastWalkVaHigh), (LONG)(ULONG)(Va >> 32));
    InterlockedExchange(&EPI_T(W, LastWalkLevel), level);
    return FALSE;
}

// Walks the root of the submission down to the leaf for Va and maps the data page (slot Slot). Returns the CPU
// address of Va itself.
static PUCHAR EpiVaMap(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, ULONGLONG Va, ULONG Slot,
                       _Out_ BOOLEAN* pMapped, ULONGLONG* Leaf=NULL)
{
    *pMapped = FALSE;
    ULONGLONG pa = 0;
    if (!EpiVaResolve(W, S, Va, &pa, Leaf)) { return NULL; }
    PUCHAR page = EpiMapPa(W, Slot, pa, pMapped);
    if (page != NULL) { return page + (pa & (PAGE_SIZE - 1)); }
    EPI_COUNT(W, VaMapFail);
    return NULL;
}

// Batch-map helpers: map up to EPI_BATCH_PAGES system memory pages in a single MmMapLockedPagesSpecifyCache /
// MmUnmapLockedPages pair to avoid TLB shootdown IPI storms (BugCheck 0x101 rendezvous deadlock on spacewar).
static BOOLEAN EpiBatchPushPa(_Inout_ EPI_WDDM* W, _Out_ EPI_BATCH_ITEM* Item, _Out_writes_(EPI_BATCH_PAGES) PFN_NUMBER* Pfns,
                              _Inout_ ULONG* SysCount, ULONGLONG Pa, ULONG Chunk)
{
    const ULONGLONG base = (ULONGLONG)W->VidMemPa.QuadPart;
    const ULONGLONG page = Pa & ~(ULONGLONG)(PAGE_SIZE - 1);
    Item->InPage = (ULONG)(Pa & (PAGE_SIZE - 1));
    Item->Chunk = Chunk;
    Item->First = FALSE;
    Item->FinalWord = FALSE;
    if (page >= base && page - base < W->VidMemSize)
    {
        Item->VidMem = TRUE;
        Item->Pa = page - base;
        Item->SysIdx = 0xFFFFFFFFUL;
        Item->Valid = TRUE;
        return TRUE;
    }
    const PFN_NUMBER pfn = (PFN_NUMBER)(page / PAGE_SIZE);
    if (pfn == 0 || *SysCount >= EPI_BATCH_PAGES)
    {
        Item->VidMem = FALSE;
        Item->Pa = 0;
        Item->SysIdx = 0xFFFFFFFFUL;
        Item->Valid = FALSE;
        EPI_COUNT(W, VaMapFail);
        return FALSE;
    }
    Item->VidMem = FALSE;
    Item->Pa = page;
    Item->SysIdx = *SysCount;
    Pfns[(*SysCount)++] = pfn;
    Item->Valid = TRUE;
    return TRUE;
}

static PUCHAR EpiBatchItemPtr(_In_ const EPI_WDDM* W, _In_ const EPI_BATCH_ITEM* Item, _In_opt_ PUCHAR SysVa)
{
    if (!Item->Valid) { return NULL; }
    if (Item->VidMem) { return W->VidMem + Item->Pa + Item->InPage; }
    if (SysVa == NULL) { return NULL; }
    return SysVa + (SIZE_T)Item->SysIdx * PAGE_SIZE + Item->InPage;
}

static PUCHAR EpiBatchMapSlot(_Inout_ EPI_WDDM* W, ULONG Slot, _In_reads_(SysCount) const PFN_NUMBER* Pfns, ULONG SysCount)
{
    if (SysCount == 0) { return NULL; }
    if (Slot >= 2 || W->MapMdl[Slot] == NULL || SysCount > EPI_BATCH_PAGES)
    {
        EPI_COUNT(W, VaMapFail);
        return NULL;
    }
    PMDL mdl = W->MapMdl[Slot];
    MmInitializeMdl(mdl, NULL, SysCount * PAGE_SIZE);
    RtlCopyMemory(MmGetMdlPfnArray(mdl), Pfns, (SIZE_T)SysCount * sizeof(PFN_NUMBER));
    mdl->MdlFlags |= MDL_PAGES_LOCKED;
    PUCHAR va = static_cast<PUCHAR>(MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE,
                                                                 HighPagePriority | MdlMappingNoExecute));
    if (va == NULL) { EPI_COUNT(W, VaMapFail); }
    return va;
}

static VOID EpiBatchUnmapSlot(_Inout_ EPI_WDDM* W, ULONG Slot, _In_opt_ PUCHAR SysVa)
{
    if (SysVa != NULL && Slot < 2 && W->MapMdl[Slot] != NULL)
    {
        MmUnmapLockedPages(SysVa, W->MapMdl[Slot]);
    }
}

// Called only by the paging worker, while S's resident root/data are still owned
// by the submission. No fence is reported until the GPU has returned/detached.
static NTSTATUS EpiW2Transaction(EPI_WDDM* W,const EPI_DMA_SUB* S,ULONGLONG Va)
{
    const NTSTATUS ready=EpiW2bReady();
    if (!NT_SUCCESS(ready)) { return ready; }
    if (W->T.W2Disabled) { return STATUS_DEVICE_NOT_READY; }
    if (S->RootSeg!=0 || S->RootOffset==0 || (S->RootOffset&511)!=0 ||
        S->RootOffset>=(1ULL<<36) || (Va&3)!=0 || Va>=(1ULL<<36)) { return STATUS_INVALID_PARAMETER; }
    BOOLEAN mapped=FALSE; ULONGLONG leaf=0; PUCHAR target=NULL; ULONG saved=0;
    if (Va!=0)
    {
        if (W->W2TestedGeneration==S->RootGeneration) { return STATUS_SUCCESS; }
        target=EpiVaMap(W,S,Va,0,&mapped,&leaf);
        if (target==NULL) { return STATUS_ACCESS_VIOLATION; }
        if (leaf&EPI_LPAE_AP_RO) { EpiUnmapPage(W,0,target,mapped); return STATUS_SUCCESS; }
        saved=*reinterpret_cast<ULONG*>(target);
        // Clean the entire containing cache line/page before device ownership.
        EpiW2Cache(reinterpret_cast<PVOID>(reinterpret_cast<ULONG_PTR>(target)&~(ULONG_PTR)(PAGE_SIZE-1)),PAGE_SIZE,FALSE);
    }
    EPI_W2_REQUEST request={}; KeInitializeEvent(&request.Done,NotificationEvent,FALSE);
    request.Job.RootPa=S->RootOffset; request.Job.Generation=S->RootGeneration;
    request.Job.GpuVa=Va; request.Job.Pattern=saved^0x57324231UL;
    request.Job.Status=STATUS_PENDING;
    NTSTATUS st=STATUS_DEVICE_NOT_READY; // stopped since the check above
    if (EpiW2bPublish(&request))
    {
        EPI_COUNT(W,W2Attempts);
        // No timeout may release a root still referenced by hardware. The GPU
        // owner bounds execution and closes pending jobs after SMMU detach.
        KeWaitForSingleObject(&request.Done,Executive,KernelMode,FALSE,NULL);
        if (target!=NULL && !EpiGpuQuarantined())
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
        st=request.Job.Status;
    }
    if (target!=NULL) { EpiUnmapPage(W,0,target,mapped); }
    return st;
}

// DXGK_OPERATION_FLUSH_TLB. VidMm reuses the unmapped pages afterwards, so unlike the write test below it must not fail
// unnoticed. No gate is needed for later GPU work: a failed job has ended the GPU session and waited for the SMMU detach,
// a stopping session takes no jobs, and the first job of the next one starts with an empty TLB.
static NTSTATUS EpiW2FlushTlb(EPI_WDDM* W,const EPI_DMA_SUB* S)
{
    const NTSTATUS st=EpiW2Transaction(W,S,0);
    return st==STATUS_NOT_FOUND ? STATUS_SUCCESS : st;
}

// Optional: lets the GPU write one word through a root that it has not used yet and puts the old value back. The paging
// operation itself is already done, so a failure is only recorded (WddmTrace W2Last).
static VOID EpiW2WriteTest(EPI_WDDM* W,const EPI_DMA_SUB* S,ULONGLONG Va) { (void)EpiW2Transaction(W,S,Va); }

static VOID EpiRunFillVirtual(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _In_ const DXGK_BUILDPAGINGBUFFER_FILLVIRTUAL* F)
{
    ULONGLONG va = F->DestinationVirtualAddress;
    ULONGLONG left = F->FillSizeInBytes;
    if ((va % sizeof(ULONG)) != 0 || (left % sizeof(ULONG)) != 0) { EpiPagingError(W,EpiPagingFillAlignment); return; }
    while (left != 0)
    {
        ULONG n = 0, sysCount = 0;
        while (left != 0 && n < EPI_BATCH_PAGES)
        {
            const ULONG chunk = (ULONG)min(left, (ULONGLONG)(PAGE_SIZE - (va & (PAGE_SIZE - 1))));
            ULONGLONG pa = 0;
            if (!EpiVaResolve(W, S, va, &pa) ||
                !EpiBatchPushPa(W, &W->Batch.Dst[n], W->Batch.Pfns[0], &sysCount, pa, chunk))
            {
                EpiPagingError(W,EpiPagingFillVa);
                return;
            }
            va += chunk;
            left -= chunk;
            ++n;
        }
        PUCHAR sysVa = (sysCount != 0) ? EpiBatchMapSlot(W, 0, W->Batch.Pfns[0], sysCount) : NULL;
        if (sysCount != 0 && sysVa == NULL) { EpiPagingError(W,EpiPagingFillVa); return; }
        for (ULONG k = 0; k < n; ++k)
        {
            ULONG* p = reinterpret_cast<ULONG*>(EpiBatchItemPtr(W, &W->Batch.Dst[k], sysVa));
            for (ULONG i = 0; i < W->Batch.Dst[k].Chunk / sizeof(ULONG); ++i) { p[i] = F->FillPattern; }
        }
        EpiBatchUnmapSlot(W, 0, sysVa);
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
        ULONG n = 0, srcSys = 0, dstSys = 0;
        while (left != 0 && n < EPI_BATCH_PAGES)
        {
            ULONGLONG c = min(left, (ULONGLONG)(PAGE_SIZE - (src & (PAGE_SIZE - 1))));
            c = min(c, (ULONGLONG)(PAGE_SIZE - (dst & (PAGE_SIZE - 1))));
            const ULONG chunk = (ULONG)c;
            ULONGLONG spa = 0, dpa = 0;
            if (!EpiVaResolve(W, S, src, &spa) || !EpiVaResolve(W, S, dst, &dpa) ||
                !EpiBatchPushPa(W, &W->Batch.Src[n], W->Batch.Pfns[1], &srcSys, spa, chunk) ||
                !EpiBatchPushPa(W, &W->Batch.Dst[n], W->Batch.Pfns[0], &dstSys, dpa, chunk))
            {
                EpiPagingError(W,EpiPagingTransferVa);
                return;
            }
            src += chunk;
            dst += chunk;
            left -= chunk;
            ++n;
        }
        PUCHAR srcVa = (srcSys != 0) ? EpiBatchMapSlot(W, 1, W->Batch.Pfns[1], srcSys) : NULL;
        PUCHAR dstVa = (dstSys != 0 && (srcSys == 0 || srcVa != NULL))
                           ? EpiBatchMapSlot(W, 0, W->Batch.Pfns[0], dstSys) : NULL;
        const BOOLEAN ok = (srcSys == 0 || srcVa != NULL) && (dstSys == 0 || dstVa != NULL);
        if (ok)
        {
            for (ULONG k = 0; k < n; ++k)
            {
                PUCHAR ps = EpiBatchItemPtr(W, &W->Batch.Src[k], srcVa);
                PUCHAR pd = EpiBatchItemPtr(W, &W->Batch.Dst[k], dstVa);
                RtlCopyMemory(pd, ps, W->Batch.Dst[k].Chunk);
            }
        }
        EpiBatchUnmapSlot(W, 0, dstVa);
        EpiBatchUnmapSlot(W, 1, srcVa);
        if (!ok) { EpiPagingError(W,EpiPagingTransferVa); return; }
    }
    EPI_COUNT(W, VaXfers);
    InterlockedExchangeAdd(&EPI_T(W, VaXferKb), (LONG)(T->TransferSizeInBytes / 1024));
}

// Batched W-3c cache maintenance and verification helpers (same semantics as epi_w3c_worker.inc fallback,
// but batching up to EPI_BATCH_PAGES system memory pages per MmMapLockedPages/MmUnmapLockedPages pair).
#define EPI_W3C_BATCH_HELPERS
static BOOLEAN EpiW3cPrepare(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, ULONGLONG Va, ULONGLONG Size, BOOLEAN Dst)
{
    const ULONG slot = Dst ? 0UL : 1UL;
    while (Size != 0)
    {
        ULONG n = 0, sysCount = 0;
        while (Size != 0 && n < EPI_BATCH_PAGES)
        {
            const ULONG chunk = (ULONG)min(Size, (ULONGLONG)(PAGE_SIZE - (Va & (PAGE_SIZE - 1))));
            ULONGLONG pa = 0, leaf = 0;
            if (!EpiVaResolve(W, S, Va, &pa, &leaf)) { return FALSE; }
            if (Dst && (leaf & EPI_LPAE_AP_RO) != 0) { return FALSE; }
            if (!EpiBatchPushPa(W, &W->Batch.Dst[n], W->Batch.Pfns[slot], &sysCount, pa, chunk)) { return FALSE; }
            Va += chunk;
            Size -= chunk;
            ++n;
        }
        PUCHAR sysVa = (sysCount != 0) ? EpiBatchMapSlot(W, slot, W->Batch.Pfns[slot], sysCount) : NULL;
        if (sysCount != 0 && sysVa == NULL) { return FALSE; }
        for (ULONG k = 0; k < n; ++k)
        {
            EpiW2Cache(EpiBatchItemPtr(W, &W->Batch.Dst[k], sysVa), W->Batch.Dst[k].Chunk, FALSE);
        }
        EpiBatchUnmapSlot(W, slot, sysVa);
    }
    return TRUE;
}

static BOOLEAN EpiW3cFinish(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _In_ const EPI_W3C_JOB* J,
                            BOOLEAN Verify, BOOLEAN Endpoints)
{
    BOOLEAN ok = TRUE;
    ULONGLONG dst = J->DstVa, src = J->SrcVa, left = J->Size;
    const BOOLEAN copy = (J->Op == EPI_W3C_OP_COPY);
    while (left != 0)
    {
        ULONG n = 0, dstSys = 0, srcSys = 0;
        while (left != 0 && n < EPI_BATCH_PAGES)
        {
            ULONGLONG c = min(left, (ULONGLONG)(PAGE_SIZE - (dst & (PAGE_SIZE - 1))));
            if (copy) { c = min(c, (ULONGLONG)(PAGE_SIZE - (src & (PAGE_SIZE - 1)))); }
            const ULONG chunk = (ULONG)c;
            const BOOLEAN first = !Endpoints || dst == J->DstVa;
            const BOOLEAN finalWord = !Endpoints || left == chunk;
            EPI_BATCH_ITEM* di = &W->Batch.Dst[n];
            EPI_BATCH_ITEM* si = &W->Batch.Src[n];
            di->Valid = FALSE;
            si->Valid = FALSE;
            ULONGLONG dpa = 0;
            if (EpiVaResolve(W, S, dst, &dpa))
            {
                if (!EpiBatchPushPa(W, di, W->Batch.Pfns[0], &dstSys, dpa, chunk)) { ok = FALSE; }
            }
            else { ok = FALSE; }
            di->First = first;
            di->FinalWord = finalWord;
            if (copy && Verify && ok && (first || finalWord))
            {
                ULONGLONG spa = 0;
                if (EpiVaResolve(W, S, src, &spa))
                {
                    if (!EpiBatchPushPa(W, si, W->Batch.Pfns[1], &srcSys, spa, chunk)) { ok = FALSE; }
                }
                else { ok = FALSE; }
            }
            dst += chunk;
            if (copy) { src += chunk; }
            left -= chunk;
            ++n;
        }
        PUCHAR dstVa = (dstSys != 0) ? EpiBatchMapSlot(W, 0, W->Batch.Pfns[0], dstSys) : NULL;
        if (dstSys != 0 && dstVa == NULL) { ok = FALSE; }
        PUCHAR srcVa = (copy && Verify && ok && srcSys != 0) ? EpiBatchMapSlot(W, 1, W->Batch.Pfns[1], srcSys) : NULL;
        if (copy && Verify && ok && srcSys != 0 && srcVa == NULL) { ok = FALSE; }
        for (ULONG k = 0; k < n; ++k)
        {
            const EPI_BATCH_ITEM* di = &W->Batch.Dst[k];
            PUCHAR pd = EpiBatchItemPtr(W, di, dstVa);
            if (pd == NULL) { ok = FALSE; continue; }
            EpiW2Cache(pd, di->Chunk, TRUE);
            if (Verify && ok && (di->First || di->FinalWord))
            {
                const volatile ULONG* d = reinterpret_cast<const volatile ULONG*>(pd);
                const ULONG last = di->Chunk / sizeof(ULONG) - 1;
                if (copy)
                {
                    PUCHAR ps = EpiBatchItemPtr(W, &W->Batch.Src[k], srcVa);
                    if (ps == NULL) { ok = FALSE; }
                    else
                    {
                        const volatile ULONG* s = reinterpret_cast<const volatile ULONG*>(ps);
                        if ((di->First && d[0] != s[0]) || (di->FinalWord && d[last] != s[last])) { ok = FALSE; }
                    }
                }
                else if ((di->First && d[0] != J->Pattern) || (di->FinalWord && d[last] != J->Pattern))
                {
                    ok = FALSE;
                }
            }
        }
        EpiBatchUnmapSlot(W, 1, srcVa);
        EpiBatchUnmapSlot(W, 0, dstVa);
    }
    return ok;
}

#include "../epi_w3c_worker.inc"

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
// Returns the first failure of a record that dxgkrnl relies on: a malformed buffer, or a TLB flush that did not happen.
static NTSTATUS EpiWddmRunPagingInner(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    if (S->End <= S->Start) { return STATUS_SUCCESS; }   // fence only
    NTSTATUS result = STATUS_SUCCESS;
    if (S->Kind != EPI_DMA_PAGING || S->Buffer == NULL || S->End > S->Size || (S->Start % 8) != 0)
    {
        EpiPagingError(W,EpiPagingBufferBounds,S);
        const ULONG why = ((S->Kind != EPI_DMA_PAGING) ? 1u : 0u) | ((S->Buffer == NULL) ? 2u : 0u) |
                          ((S->End > S->Size) ? 4u : 0u) | (((S->Start % 8) != 0) ? 8u : 0u);
        InterlockedOr(&EPI_T(W, RunFailWhy), (LONG)why);
        InterlockedExchange(&EPI_T(W, RunFailKind), (LONG)S->Kind);
        InterlockedExchange(&EPI_T(W, RunFailSize), (LONG)S->Size);
        InterlockedExchange(&EPI_T(W, RunFailStart), (LONG)S->Start);
        InterlockedExchange(&EPI_T(W, RunFailEnd), (LONG)S->End);
        return STATUS_INVALID_PARAMETER;
    }
    EPI_COUNT(W, PagingBuffers);
    ULONG pos = S->Start;
    while (pos < S->End)
    {
        if (EpiGpuQuarantined()) { return STATUS_DEVICE_NOT_READY; }
        const ULONG cursor=pos;
        const EPI_PAGING_REC* h = reinterpret_cast<const EPI_PAGING_REC*>(S->Buffer + pos);
        if (S->End - pos < sizeof(*h) || h->Bytes < sizeof(*h) || h->Bytes > S->End - pos || (h->Bytes % 8) != 0)
        {
            EpiPagingError(W,EpiPagingRecordBounds,S,cursor,S->End-pos>=sizeof(*h) ? h : NULL);
            return STATUS_INVALID_PARAMETER;
        }
        if (cursor==S->Start && S->SubmitKind &&
            (S->SubmitKind!=h->Kind || S->SubmitBytes!=h->Bytes))
        {
            EpiPagingError(W,EpiPagingChanged,S,cursor,h);
            return STATUS_INVALID_PARAMETER;
        }
        pos += h->Bytes;
        if (h->Kind == EPI_PREC_MAP || h->Kind == EPI_PREC_UNMAP)
        {
            if (!EpiApplyApertureRecord(W->Aperture, W->AperturePages, h))
            { EpiPagingError(W,EpiPagingRecordBounds,S,cursor,h); return STATUS_INVALID_PARAMETER; }
            continue;
        }
        if (h->Kind == EPI_PREC_PTE)
        {
            const EPI_PTE_REC* r = reinterpret_cast<const EPI_PTE_REC*>(h);
            if (!EpiValidPteRecord(h))
            { EpiPagingError(W,EpiPagingPteSize,S,cursor,h); return STATUS_INVALID_PARAMETER; }
            EpiRunPteUpdate(W, r);
            continue;
        }
        if (h->Kind != EPI_PREC_OP || h->Bytes < sizeof(*h) + sizeof(DXGKARG_BUILDPAGINGBUFFER))
        {
            EpiPagingError(W,EpiPagingOpSize,S,cursor,h);
            return STATUS_INVALID_PARAMETER;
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
                if (p == NULL) { EpiPagingError(W,EpiPagingApertureFill,S,cursor,h); break; }
                for (SIZE_T i = 0; i < size / sizeof(ULONG); ++i) { p[i] = op->Fill.FillPattern; }
                EpiUnmapAperture(apMdl, apBase);
                break;
            }
            if (op->Fill.Destination.SegmentId != EPI_WDDM_SEG_VIDMEM || addr < 0 || (size % sizeof(ULONG)) != 0 ||
                (ULONGLONG)addr > W->VidMemSize || size > W->VidMemSize - (SIZE_T)addr || (addr % sizeof(ULONG)) != 0)
            {
                EpiPagingError(W,EpiPagingVidMemFill,S,cursor,h);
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
            else { EpiPagingError(W,EpiPagingPhysicalTransfer,S,cursor,h); }
            for (ULONG i = 0; i < 2; ++i)
            {
                if (unmapMdl[i] != NULL) { MmUnmapLockedPages(unmapVa[i], unmapMdl[i]); }
                EpiUnmapAperture(apMdl[i], apBase[i]);
            }
            break;
        }
        case DXGK_OPERATION_VIRTUAL_FILL:
            if (!EpiW3cFill(W, S, &op->FillVirtual)) { EpiRunFillVirtual(W, S, &op->FillVirtual); }
            if (!EpiGpuQuarantined() && op->FillVirtual.FillSizeInBytes>=sizeof(ULONG))
            { EpiW2WriteTest(W,S,op->FillVirtual.DestinationVirtualAddress); }
            break;
        case DXGK_OPERATION_FLUSH_TLB:
        {
            EPI_DMA_SUB flush=*S;
            flush.RootSeg=op->FlushTlb.RootPageTableAddress.SegmentId;
            flush.RootOffset=op->FlushTlb.RootPageTableAddress.SegmentOffset;
            if (flush.RootSeg!=S->RootSeg || flush.RootOffset!=S->RootOffset) { flush.RootGeneration=0; }
            const NTSTATUS st=EpiW2FlushTlb(W,&flush);
            if (!NT_SUCCESS(st) && NT_SUCCESS(result)) { result=st; }
            break;
        }
        case DXGK_OPERATION_VIRTUAL_TRANSFER:
            if (!EpiW3cTransfer(W, S, &op->TransferVirtual)) { EpiRunTransferVirtual(W, S, &op->TransferVirtual); }
            break;
        default:
            EpiPagingError(W,EpiPagingUnknownOp,S,cursor,h);   // only the operations above are recorded
            break;
        }
    }
    return result;
}

static NTSTATUS EpiWddmRunPaging(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    const NTSTATUS st = EpiWddmRunPagingInner(W, S);
    EpiPtCacheFlush(W);
    return st;
}
