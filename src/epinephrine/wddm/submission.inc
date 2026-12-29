// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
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
    // no-op word is written. A blt or color fill becomes an EPI_PBLT_CMD run by the CPU engine.
    // Section 9.21.94: DWM's flips on its virtual (GpuMmu) context arrive with no DMA buffer; v116 answered
    // STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER (0xC01E0001) and every DWM flip failed.
    InterlockedExchange(&EPI_T(W, PresentLastDmaSize), (LONG)p->DmaSize);
    if (p->pDmaBuffer == NULL || p->DmaSize == 0) { EPI_COUNT(W, PresentNoDma); return STATUS_SUCCESS; }
    if (p->DmaSize < 8) { return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER; }
    EpiDmaInfo(p->pDmaBufferPrivateData, p->DmaBufferPrivateDataSize, EPI_DMA_PRESENT, p->pDmaBuffer, p->DmaSize);
    if (p->Flags.Blt || p->Flags.ColorFill)
    {
        ULONG written = 0;
        const NTSTATUS st = EpiPbltBuild(p, c->Flags.Value, c->Flags.VirtualAddressing ? TRUE : FALSE, &written);
        if (written != 0) { p->pDmaBuffer = static_cast<PUCHAR>(p->pDmaBuffer) + written; }
        if (written != 0 || !NT_SUCCESS(st)) { return st; }
    }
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
static NTSTATUS EpiWddmQueue(_Inout_ EPI_WDDM* W, _In_opt_ HANDLE hContext, _In_opt_ const VOID* Priv, UINT PrivSize,
                         ULONG Start, ULONG End, UINT Fence, BOOLEAN Paging, ULONG Ddi, ULONGLONG Va=0, UINT Node=0)
{
    if (EpiGpuQuarantined()) { return STATUS_DEVICE_NOT_READY; }
    if (Node >= EPI_WDDM_NODES) { EpiFail(W, Ddi, STATUS_INVALID_PARAMETER); return STATUS_INVALID_PARAMETER; }
    const bool byVa = (Ddi == EpiDdiSubmitCommandVirtual);
    // Virtual paging passes pDmaBufferPrivateData with DmaBufferPrivateDataSize == 0; treat Priv as an opaque key
    // without ever dereferencing it on that path.
    const EPI_DMABUF_INFO* info = (byVa && Paging) ? NULL : static_cast<const EPI_DMABUF_INFO*>(Priv);
    const BOOLEAN infoOk = (info != NULL && PrivSize >= sizeof(*info) && info->Magic == EPI_DMABUF_MAGIC) ? TRUE : FALSE;
    EPI_WDDM_CONTEXT* c = EpiCtx(hContext);
    InterlockedExchange(&EPI_T(W, SubmitPrivSize), (LONG)PrivSize);
    if (!infoOk && !(byVa && (Paging || PrivSize==0))) { EPI_COUNT(W, SubmitPrivBad); }

    KIRQL irql;
    KeAcquireSpinLock(&W->QueueLock, &irql);
    if (InterlockedCompareExchange(&W->ResetNodeMask, 0, 0) & (LONG)(1u << Node))
    { KeReleaseSpinLock(&W->QueueLock, irql); return STATUS_DEVICE_NOT_READY; }
    if (IsListEmpty(&W->Free))
    {
        KeReleaseSpinLock(&W->QueueLock, irql);
        EPI_COUNT(W, QueueFull);   // the fence never comes back: dxgkrnl recovers with a timeout
        EpiFail(W, Ddi, STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    EPI_PAGING_SLOT* slot=nullptr;
    if (Paging && End!=Start)
    {
        if (End<Start || (!byVa && (!infoOk || info->Kind!=EPI_DMA_PAGING || !info->Buffer)))
        { KeReleaseSpinLock(&W->QueueLock,irql); return STATUS_INVALID_PARAMETER; }
        const ULONG bytes=End-Start;
        ULONG matches=0;
        slot=EpiClaimRange(&W->PagingStore,byVa ? Va : Start,bytes,
                           byVa ? 0 : reinterpret_cast<ULONG_PTR>(info->Buffer),&Start,&matches,
                           byVa ? reinterpret_cast<ULONG_PTR>(Priv) : 0);
        if (!slot)
        {
            if (matches>1) { ++W->PagingAmbiguous; }
            KeReleaseSpinLock(&W->QueueLock,irql);
            EPI_COUNT(W,PagingVaMiss);
            EpiFail(W,Ddi,STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        End=Start+bytes;
        EPI_COUNT(W,PagingVaHits);
    }
    EPI_DMA_SUB* s = CONTAINING_RECORD(RemoveHeadList(&W->Free), EPI_DMA_SUB, Entry);
    s->Buffer = infoOk ? info->Buffer : NULL;
    s->Size = infoOk ? info->Size : 0;
    s->Kind = infoOk ? info->Kind : ((!Paging && byVa) ? EPI_DMA_RENDER : 0);
    s->Paging = Paging;
    s->DmaVa = (!Paging && byVa) ? Va : 0;
    s->Slot=slot;
    if (slot)
    {
        s->Buffer=slot->Data; s->Size=EPI_WDDM_PAGING_BUFFER_SIZE; s->Kind=EPI_DMA_PAGING;
    }
    s->SubmitKind = s->SubmitBytes = 0;
    RtlZeroMemory(s->RangeInfo,sizeof(s->RangeInfo));
    if (slot)
    {
        EpiRangeHistory(W->Built,RTL_NUMBER_OF(W->Built),W->BuiltNext,
                        reinterpret_cast<PUCHAR>(slot->Source),Start,End,s->RangeInfo);
        EPI_PAGING_REC header;
        RtlCopyMemory(&header,slot->Data+Start,sizeof(header));
        s->SubmitKind=header.Kind; s->SubmitBytes=header.Bytes;
    }
    s->Start = Start;
    s->End = End;
    s->Fence = Fence;
    s->Node = Node;
    s->RootSeg = (c != NULL) ? c->RootSeg : 0;
    s->RootOffset = (c != NULL) ? c->RootOffset : 0;
    s->RootGeneration = (c != NULL) ? c->RootGeneration : 0;
    s->Render = (c != NULL && !Paging) ? &c->Render : NULL;
    s->ProcessId = (c != NULL && c->Dev != NULL) ? c->Dev->ProcessId : 0;
    s->ContextId = (c != NULL) ? c->ContextId : 0;
    InsertTailList(&W->Queue, &s->Entry);
    InterlockedExchange(&W->LastSubmitFenceNode[Node], (LONG)Fence);
    if (Node == 0) { InterlockedExchange(&EPI_T(W, LastSubmitFence), (LONG)Fence); }
    KeReleaseSpinLock(&W->QueueLock, irql);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
    return STATUS_SUCCESS;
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
    return EpiWddmQueue(W, p->hContext, p->pDmaBufferPrivateData, p->DmaBufferPrivateDataSize,
                 p->DmaBufferSubmissionStartOffset, p->DmaBufferSubmissionEndOffset, p->SubmissionFenceId,
                 p->Flags.Paging ? TRUE : FALSE, EpiDdiSubmitCommand, 0, p->NodeOrdinal);
}

NTSTATUS APIENTRY EpiWddmSubmitCommandVirtual(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL p)
{
    EPI_WDDM* W = EpiW(hAdapter);
    if (W == NULL) { return STATUS_DEVICE_NOT_READY; }
    EpiDdi(W, EpiDdiSubmitCommandVirtual);
    const VOID* priv = p->pDmaBufferPrivateData;
    UINT privSize = p->DmaBufferPrivateDataSize;

    if (p->Flags.Paging)
    {
        EPI_COUNT(W, SubmitVirtualPaging);
        InterlockedExchange(&EPI_T(W, LastPagingGvaLow), (LONG)(ULONG)p->DmaBufferVirtualAddress);
        InterlockedExchange(&EPI_T(W, LastPagingGvaHigh), (LONG)(ULONG)(p->DmaBufferVirtualAddress >> 32));
    }
    return EpiWddmQueue(W, p->hContext, priv, privSize, 0, p->DmaBufferSize,
                 p->SubmissionFenceId, p->Flags.Paging ? TRUE : FALSE, EpiDdiSubmitCommandVirtual,
                 p->DmaBufferVirtualAddress, p->NodeOrdinal);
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
    ULONG resume = 0;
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
        if (W->Aperture == NULL || first > W->AperturePages || count > W->AperturePages - first ||
            p->MapApertureSegment.MdlOffset > mdlPages || count > mdlPages - p->MapApertureSegment.MdlOffset)
        {
            EpiPagingError(W,EpiPagingMapBounds);
            break;
        }
        if (!count) { break; }
        const ULONG skip = p->MultipassOffset;
        if (skip >= count) { return STATUS_INVALID_PARAMETER; }
        const auto* pages = MmGetMdlPfnArray(mdl) + p->MapApertureSegment.MdlOffset + skip;
        const ULONG n = EpiBuildApertureRecord(pos, p->DmaSize, (ULONG)first + skip, (ULONG)count - skip, pages);
        if (!n) { return EpiPagingNoSpace(W); }
        pos += reinterpret_cast<EPI_APERTURE_REC*>(pos)->H.Bytes;
        if (skip + n < count) { resume = skip + n; }
        break;
    }
    case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
    {
        EPI_COUNT(W, PagingUnmap);
        if (p->UnmapApertureSegment.SegmentId != EPI_WDDM_SEG_APERTURE) { break; }
        const SIZE_T first = p->UnmapApertureSegment.OffsetInPages;
        const SIZE_T count = p->UnmapApertureSegment.NumberOfPages;
        if (W->Aperture == NULL || first > W->AperturePages || count > W->AperturePages - first)
        {
            EpiPagingError(W,EpiPagingUnmapBounds);
            break;
        }
        if (!count) { break; }
        if (!EpiBuildApertureRecord(pos, p->DmaSize, (ULONG)first, (ULONG)count, NULL))
        { return EpiPagingNoSpace(W); }
        pos += sizeof(EPI_APERTURE_REC);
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
        if (u->NumPageTableEntries == 0) { break; }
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
    if (pos!=start)
    {
        EPI_PAGING_REC header;
        RtlCopyMemory(&header,start,sizeof(header));
        const ULONG offset=p->DmaBufferWriteOffset;
        if (!EpiPublishPagingRange(true,offset,p->DmaSize)) { return STATUS_INVALID_PARAMETER; }
        KIRQL irql;
        KeAcquireSpinLock(&W->QueueLock,&irql);
        if (InterlockedCompareExchange(&W->ResetNodeMask, 0, 0) & 1L) { KeReleaseSpinLock(&W->QueueLock,irql); return STATUS_DEVICE_NOT_READY; }
        if (!EpiStageRecord(&W->PagingStore,p->DmaBufferGpuVirtualAddress,
                            reinterpret_cast<ULONG_PTR>(start)-offset,offset,start,header.Bytes,
                            reinterpret_cast<ULONG_PTR>(p->pDmaBufferPrivateData)))
        {
            ++W->PagingRejected;
            KeReleaseSpinLock(&W->QueueLock,irql);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        EPI_COUNT(W,PagingVaRecords);
        auto& record=W->Built[W->BuiltNext++%RTL_NUMBER_OF(W->Built)];
        record.At=start; record.Header=header; record.Offset=p->DmaBufferWriteOffset;
        KeReleaseSpinLock(&W->QueueLock,irql);
    }
    p->pDmaBuffer = pos;
    if (resume) { p->MultipassOffset = resume; }
    // Record the buffer when it is new (nothing written yet). ROS takes DmaSize == PagingBufferSize as new; VidMm
    // in WDDM 2 may give another size (section 9.21.76), so a buffer is also new when the private data does not
    // describe a paging buffer that contains the current position.
    const EPI_DMABUF_INFO* old = static_cast<const EPI_DMABUF_INFO*>(p->pDmaBufferPrivateData);
    if (old == NULL || p->DmaBufferPrivateDataSize < sizeof(*old))
    {
        EPI_COUNT(W, PagingPrivBad);
        return resume ? EpiPagingNoSpace(W) : STATUS_SUCCESS;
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
    return resume ? EpiPagingNoSpace(W) : STATUS_SUCCESS;
}
