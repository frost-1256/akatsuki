// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by queue.inc and by tools/smmu_test/pblt_test.cxx.
// ---- DxgkDdiPresent Blt / ColorFill: command writer (DDI) and CPU engine (worker) ----

static EPI_PBLT_DIAG g_EpiPblt = {};

#include "pt_scope.inc"
static VOID EpiPresentCommand(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _In_ const EPI_PBLT_CMD* c);
static VOID EpiWddmRunPresent(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S)
{
    EPI_PT_SCOPE scope = { W };
    // A no-op word (flips, refused handles) is shorter than a command.
    if (S->Buffer == NULL || S->End > S->Size || S->End < S->Start || S->End - S->Start < sizeof(EPI_PBLT_CMD)) { return; }
    const EPI_PBLT_CMD* c = reinterpret_cast<const EPI_PBLT_CMD*>(S->Buffer + S->Start);
    if (c->Magic != EPI_PBLT_MAGIC) { return; }
    g_EpiPblt.Runs++;
    if (c->Bytes < FIELD_OFFSET(EPI_PBLT_CMD, Rects) || c->Bytes > S->End - S->Start || c->RectCount > (c->Bytes - FIELD_OFFSET(EPI_PBLT_CMD, Rects)) / sizeof(RECT))
    {
        g_EpiPblt.RunBad++;
        return;
    }
    EpiPresentCommand(W, S, c);
}

// Present names allocations by the handle DxgkDdiOpenAllocation returned (EPI_DEVICE_ALLOCATION), not by the
// DxgkDdiCreateAllocation handle that DxgkDdiSetVidPnSourceAddress gets. The objects are in nonpaged pool; anything
// that is not a resident kernel address is refused before it is read.
static __forceinline const EPI_ALLOC_DESC* EpiOpenedDesc(_In_opt_ HANDLE hDeviceSpecificAllocation)
{
    const EPI_DEVICE_ALLOCATION* da = static_cast<const EPI_DEVICE_ALLOCATION*>(hDeviceSpecificAllocation);
    if (!EpiIsResidentKernelVa(da)) { return NULL; }
    return (da->Magic == EPI_DALLOC_OBJ) ? &da->Desc : NULL;
}

static __forceinline BOOLEAN EpiIsBgr(ULONG Format)
{
    return (Format == (ULONG)D3DDDIFMT_A8R8G8B8 || Format == (ULONG)D3DDDIFMT_X8R8G8B8) ? TRUE : FALSE;
}

// The allocation list is a union: contexts created with VirtualAddressing get DXGK_PRESENTALLOCATIONINFO, the others
// DXGK_ALLOCATIONLIST. The element sizes differ, so reading the wrong one gives garbage pointers.
static BOOLEAN EpiPbltSide(_In_ const DXGKARG_PRESENT* P, BOOLEAN Virtual, UINT Index, _Out_ EPI_PBLT_SIDE* Side)
{
    RtlZeroMemory(Side, sizeof(*Side));
    const EPI_ALLOC_DESC* desc;
    if (Virtual)
    {
        const DXGK_PRESENTALLOCATIONINFO* a = &P->pAllocationInfo[Index];
        desc = EpiOpenedDesc(a->hDeviceSpecificAllocation);
        Side->Va = a->AllocationVirtualAddress;
        Side->Addr = a->PhysicalAddress.QuadPart;
        Side->Seg = a->SegmentId;
    }
    else
    {
        const DXGK_ALLOCATIONLIST* a = &P->pAllocationList[Index];
        desc = EpiOpenedDesc(a->hDeviceSpecificAllocation);
        Side->Addr = a->PhysicalAddress.QuadPart;
        Side->Seg = a->SegmentId;
    }
    if (desc == NULL) { return FALSE; }
    Side->Width = desc->Width;
    Side->Height = desc->Height;
    Side->Pitch = desc->Pitch;
    Side->Format = (ULONG)desc->Format;
    Side->AllocFlags = desc->Flags;
    return TRUE;
}

// Writes as many destination rectangles as fit. STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER with a larger MultipassOffset
// asks dxgkrnl to submit this buffer and call again for the rest. *Written stays 0 when no command was written.
static NTSTATUS EpiPbltBuild(_Inout_ DXGKARG_PRESENT* P, ULONG CtxFlags, BOOLEAN Virtual, _Out_ ULONG* Written)
{
    *Written = 0;
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_EpiPblt.Presents));
    if (P->DmaSize < sizeof(EPI_PBLT_CMD)) { return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER; }
    EPI_PBLT_CMD* c = static_cast<EPI_PBLT_CMD*>(P->pDmaBuffer);
    RtlZeroMemory(c, sizeof(*c));
    c->Op = P->Flags.Blt ? EPI_PBLT_BLT : EPI_PBLT_FILL;
    c->Color = P->Color;
    BOOLEAN ok = FALSE;
    if (P->pAllocationInfo != NULL)
    {
        ok = EpiPbltSide(P, Virtual, DXGK_PRESENT_DESTINATION_INDEX, &c->Dst);
        if (P->Flags.Blt && !EpiPbltSide(P, Virtual, DXGK_PRESENT_SOURCE_INDEX, &c->Src)) { ok = FALSE; }
    }
    if (P->Flags.Blt)
    {
        c->Dx = P->SrcRect.left - P->DstRect.left;
        c->Dy = P->SrcRect.top - P->DstRect.top;
        if (EpiIsBgr(c->Src.Format) != EpiIsBgr(c->Dst.Format)) { c->Op |= EPI_PBLT_SWAP_RB; }
        if (P->SrcRect.right - P->SrcRect.left != P->DstRect.right - P->DstRect.left ||
            P->SrcRect.bottom - P->SrcRect.top != P->DstRect.bottom - P->DstRect.top)
        {
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_EpiPblt.Stretch));
        }
    }
    c->Clip = P->DstRect;
    const RECT* rects = P->pDstSubRects;
    ULONG total = P->SubRectCnt;
    if (total == 0 || rects == NULL) { rects = &P->DstRect; total = 1; }
    const ULONG first = (P->MultipassOffset < total) ? P->MultipassOffset : total;
    const ULONG room = (ULONG)((P->DmaSize - FIELD_OFFSET(EPI_PBLT_CMD, Rects)) / sizeof(RECT));
    const ULONG count = min(total - first, room);
    RtlCopyMemory(c->Rects, rects + first, (SIZE_T)count * sizeof(RECT));
    c->RectCount = count;
    c->Bytes = (ULONG)(FIELD_OFFSET(EPI_PBLT_CMD, Rects) + (SIZE_T)count * sizeof(RECT));

    const ULONG slot = (ULONG)InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_EpiPblt.RecentNext)) - 1;
    EPI_PBLT_RECORD* r = &g_EpiPblt.Recent[slot % EPI_PBLT_RECENT];
    r->PresentFlags = P->Flags.Value;
    r->CtxFlags = CtxFlags;
    r->DmaSize = P->DmaSize;
    r->SubRects = P->SubRectCnt;
    r->FirstRect = first;
    r->Rects = count;
    RtlCopyMemory(r->DstRect, &P->DstRect, sizeof(r->DstRect));
    RtlCopyMemory(r->SrcRect, &P->SrcRect, sizeof(r->SrcRect));
    r->Src = c->Src;
    r->Dst = c->Dst;

    if (!ok)
    {   // Nothing to address: the caller writes a no-op instead.
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_EpiPblt.BadHandle));
        return STATUS_SUCCESS;
    }
    c->Magic = EPI_PBLT_MAGIC;
    *Written = c->Bytes;
    if (first + count >= total) { return STATUS_SUCCESS; }
    P->MultipassOffset = first + count;
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_EpiPblt.Multipass));
    return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}

// ---- worker ----

// Physical address behind an offset of a segment, 0 when there is none.
static ULONGLONG EpiSegPa(_In_ const EPI_WDDM* W, ULONG Seg, LONGLONG Addr)
{
    if (Addr < 0) { return 0; }
    if (Seg == EPI_WDDM_SEG_VIDMEM)
    {
        return ((ULONGLONG)Addr < W->VidMemSize) ? (ULONGLONG)W->VidMemPa.QuadPart + (ULONGLONG)Addr : 0;
    }
    if (Seg == EPI_WDDM_SEG_APERTURE)
    {
        const ULONGLONG page = (ULONGLONG)Addr / PAGE_SIZE;
        if (W->Aperture == NULL || page >= W->AperturePages || W->Aperture[page] == 0) { return 0; }
        return ((ULONGLONG)W->Aperture[page] * PAGE_SIZE) | ((ULONGLONG)Addr & (PAGE_SIZE - 1));
    }
    return 0;
}

// Up to EPI_BATCH_PAGES consecutive pages of one surface, mapped together (system memory) or reached through the
// VidMem mapping. Uses W->Batch and MapMdl[Slot] like the paging transfers; the worker runs one of them at a time.
struct EPI_PBLT_WINDOW
{
    const EPI_PBLT_SIDE* Side;
    ULONGLONG Bytes;            // surface size
    ULONG     Slot;             // 0 destination, 1 source
    ULONG     First, Count;     // pages, relative to the page of the surface start
    ULONG     SysCount;
    PUCHAR    SysVa;
};

static VOID EpiPbltClose(_Inout_ EPI_WDDM* W, _Inout_ EPI_PBLT_WINDOW* Win)
{
    if (Win->SysVa != NULL) { EpiBatchUnmapSlot(W, Win->Slot, Win->SysVa); }
    Win->SysVa = NULL;
    Win->Count = 0;
}

static ULONGLONG EpiPbltPa(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _In_ const EPI_PBLT_SIDE* Side, ULONGLONG Offset)
{
    if (Side->Va == 0) { return EpiSegPa(W, Side->Seg, Side->Addr + (LONGLONG)Offset); }
    ULONGLONG pa = 0;
    return EpiVaResolve(W, S, Side->Va + Offset, &pa) ? pa : 0;
}

// CPU address of byte Offset of the surface, valid up to the end of its page. NULL when it cannot be reached.
static PUCHAR EpiPbltAt(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _Inout_ EPI_PBLT_WINDOW* Win, ULONGLONG Offset)
{
    if (Offset >= Win->Bytes) { return NULL; }
    const ULONG start = (ULONG)((Win->Side->Va != 0 ? Win->Side->Va : (ULONGLONG)Win->Side->Addr) & (PAGE_SIZE - 1));
    const ULONG page = (ULONG)((start + Offset) / PAGE_SIZE);
    EPI_BATCH_ITEM* items = (Win->Slot == 0) ? W->Batch.Dst : W->Batch.Src;
    if (Win->Count == 0 || page < Win->First || page - Win->First >= Win->Count)
    {
        EpiPbltClose(W, Win);
        const ULONG pages = (ULONG)((start + Win->Bytes + PAGE_SIZE - 1) / PAGE_SIZE);
        const ULONG count = min(pages - page, (ULONG)EPI_BATCH_PAGES);
        ULONG sys = 0;
        for (ULONG i = 0; i < count; ++i)
        {
            // Page starts, except that page 0 is named by the surface start (it may lie inside the page).
            const ULONGLONG at = (page + i == 0) ? 0 : (ULONGLONG)(page + i) * PAGE_SIZE - start;
            const ULONGLONG pa = EpiPbltPa(W, S, Win->Side, at);
            if (pa == 0) { items[i].Valid = FALSE; }
            else { EpiBatchPushPa(W, &items[i], W->Batch.Pfns[Win->Slot], &sys, pa & ~(ULONGLONG)(PAGE_SIZE - 1), PAGE_SIZE); }
        }
        if (sys != 0)
        {
            Win->SysVa = EpiBatchMapSlot(W, Win->Slot, W->Batch.Pfns[Win->Slot], sys);
            if (Win->SysVa == NULL) { return NULL; }
        }
        Win->First = page;
        Win->Count = count;
    }
    PUCHAR p = EpiBatchItemPtr(W, &items[page - Win->First], Win->SysVa);
    return (p != NULL) ? p + ((start + Offset) & (PAGE_SIZE - 1)) : NULL;
}

static BOOLEAN EpiPbltSideOk(_In_ const EPI_PBLT_SIDE* s)
{
    return (s->Width != 0 && s->Height != 0 && s->Width <= 16384 && s->Height <= 16384 && s->Pitch >= s->Width * 4 &&
            s->Pitch % 4 == 0 && (s->Va & 3) == 0 && s->Addr >= 0 && (s->Addr & 3) == 0) ? TRUE : FALSE;
}

// Where the framebuffer is while the blt runs (ScanLock held). Ptr NULL: nothing to show.
struct EPI_PBLT_FB
{
    PUCHAR Ptr;
    ULONG  Width, Height, Pitch;
    ULONG  Bytes;               // written so far
};

// Copies or fills one clipped rectangle. FALSE when a page could not be reached.
static BOOLEAN EpiPbltRect(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _In_ const EPI_PBLT_CMD* C, _In_ const RECT* R,
                           _Inout_ EPI_PBLT_WINDOW* Src, _Inout_ EPI_PBLT_WINDOW* Dst, _Inout_ EPI_PBLT_FB* Fb)
{
    const ULONG rowBytes = (ULONG)(R->right - R->left) * 4;
    ULONG* const row = W->PbltRow;   // cached: the surfaces and the framebuffer are not, so read each pixel once
    for (LONG y = R->top; y < R->bottom; ++y)
    {
        for (ULONG done = 0; done < rowBytes; )
        {
            const ULONG x = (ULONG)R->left + done / 4;
            PUCHAR pd = EpiPbltAt(W, S, Dst, (ULONGLONG)(ULONG)y * C->Dst.Pitch + (ULONGLONG)x * 4);
            if (pd == NULL) { g_EpiPblt.DstFail++; return FALSE; }
            ULONG chunk = min(rowBytes - done, (ULONG)(PAGE_SIZE - ((ULONG_PTR)pd & (PAGE_SIZE - 1))));
            if (C->Op & EPI_PBLT_BLT)
            {
                const PUCHAR ps = EpiPbltAt(W, S, Src, (ULONGLONG)(ULONG)(y + C->Dy) * C->Src.Pitch +
                                                       (ULONGLONG)(ULONG)((LONG)x + C->Dx) * 4);
                if (ps == NULL) { g_EpiPblt.SrcFail++; return FALSE; }
                chunk = min(chunk, (ULONG)(PAGE_SIZE - ((ULONG_PTR)ps & (PAGE_SIZE - 1))));
                RtlCopyMemory(row, ps, chunk);
                if (C->Op & EPI_PBLT_SWAP_RB)
                {
                    for (ULONG i = 0; i < chunk / 4; ++i)
                    {
                        const ULONG v = row[i];
                        row[i] = (v & 0xFF00FF00UL) | ((v & 0xFFUL) << 16) | ((v >> 16) & 0xFFUL);
                    }
                }
            }
            else
            {
                for (ULONG i = 0; i < chunk / 4; ++i) { row[i] = C->Color; }
            }
            RtlCopyMemory(pd, row, chunk);
            if (Fb->Ptr != NULL && (ULONG)y < Fb->Height && x < Fb->Width)
            {
                const ULONG n = min(chunk, (Fb->Width - x) * 4);
                RtlCopyMemory(Fb->Ptr + (SIZE_T)(ULONG)y * Fb->Pitch + (SIZE_T)x * 4, row, n);
                Fb->Bytes += n;
                for (ULONG i = 0; i < n / 4; i += 16)
                {
                    if ((row[i] & 0xFFFFFFUL) != 0) { g_EpiPblt.FbLitChunks++; break; }
                }
            }
            done += chunk;
        }
    }
    g_EpiPblt.Rects++;
    return TRUE;
}

// Runs one command. Fb describes the framebuffer when the destination is the scanned primary.
static BOOLEAN EpiPbltRun(_Inout_ EPI_WDDM* W, _In_ const EPI_DMA_SUB* S, _In_ const EPI_PBLT_CMD* C, _Inout_ EPI_PBLT_FB* Fb)
{
    const BOOLEAN blt = (C->Op & EPI_PBLT_BLT) ? TRUE : FALSE;
    if (!EpiPbltSideOk(&C->Dst) || (blt && !EpiPbltSideOk(&C->Src))) { return FALSE; }
    EPI_PBLT_WINDOW dst = {}, src = {};
    dst.Side = &C->Dst;
    dst.Bytes = (ULONGLONG)C->Dst.Pitch * C->Dst.Height;
    src.Side = &C->Src;
    src.Slot = 1;
    src.Bytes = (ULONGLONG)C->Src.Pitch * C->Src.Height;

    ULONGLONG bytes = 0;
    BOOLEAN ok = TRUE;
    for (ULONG i = 0; i < C->RectCount && ok; ++i)
    {
        // Clip to the present rectangle and to both surfaces (64 bit: the rectangles come from user mode).
        LONGLONG l = max(C->Rects[i].left, C->Clip.left), t = max(C->Rects[i].top, C->Clip.top);
        LONGLONG r = min(C->Rects[i].right, C->Clip.right), b = min(C->Rects[i].bottom, C->Clip.bottom);
        l = max(l, 0LL); t = max(t, 0LL);
        r = min(r, (LONGLONG)C->Dst.Width); b = min(b, (LONGLONG)C->Dst.Height);
        if (blt)
        {
            l = max(l, -(LONGLONG)C->Dx); t = max(t, -(LONGLONG)C->Dy);
            r = min(r, (LONGLONG)C->Src.Width - C->Dx); b = min(b, (LONGLONG)C->Src.Height - C->Dy);
        }
        if (l >= r || t >= b) { continue; }
        const RECT clipped = { (LONG)l, (LONG)t, (LONG)r, (LONG)b };
        ok = EpiPbltRect(W, S, C, &clipped, &src, &dst, Fb);
        if (ok) { bytes += (ULONGLONG)(r - l) * (ULONGLONG)(b - t) * 4; }
    }
    EpiPbltClose(W, &src);
    EpiPbltClose(W, &dst);
    g_EpiPblt.Kb += (ULONG)(bytes / 1024);
    g_EpiPblt.FbKb += Fb->Bytes / 1024;
    return ok;
}
