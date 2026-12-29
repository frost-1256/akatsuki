// SPDX-License-Identifier: MIT
static bool EpiPublishPagingRange(bool written, ULONG offset, ULONG remaining)
{
    return written && offset <= EPI_WDDM_PAGING_BUFFER_SIZE &&
           remaining <= EPI_WDDM_PAGING_BUFFER_SIZE - offset;
}

// The caller has checked that the header and its declared bytes fit the submission.
static bool EpiValidPteRecord(const EPI_PAGING_REC* h)
{
    if (h->Bytes < sizeof(EPI_PTE_REC)) { return false; }
    const auto* r = reinterpret_cast<const EPI_PTE_REC*>(h);
    if (!r->Table || r->Level >= EPI_PT_LEVELS || r->Repeat > 1) { return false; }
    const ULONG capacity = EPI_PT_ENTRIES_AT(r->Level);
    if (r->Start > capacity || r->Count > capacity - r->Start) { return false; }
    const SIZE_T n = r->Repeat ? 1 : r->Count;
    return h->Bytes == EPI_PREC_ALIGN(sizeof(*r) + n * sizeof(DXGK_PTE));
}

// A large mapping may span several DMA buffers. MultipassOffset counts emitted pages.
static ULONG EpiBuildApertureRecord(void* dst, ULONG bytes, ULONG first, ULONG count, const PFN_NUMBER* pages)
{
    if (!dst || bytes < sizeof(EPI_APERTURE_REC) || !count) { return 0; }
    const ULONG capacity = (bytes - (ULONG)sizeof(EPI_APERTURE_REC)) / (ULONG)sizeof(PFN_NUMBER);
    if (pages && count > capacity) { count = capacity; }
    if (!count) { return 0; }
    auto* r = static_cast<EPI_APERTURE_REC*>(dst);
    r->H.Kind = pages ? EPI_PREC_MAP : EPI_PREC_UNMAP;
    r->H.Bytes = (ULONG)(sizeof(*r) + (pages ? count * sizeof(PFN_NUMBER) : 0));
    r->First = first;
    r->Count = count;
    if (pages) { RtlCopyMemory(r + 1, pages, count * sizeof(PFN_NUMBER)); }
    return count;
}

static bool EpiApplyApertureRecord(PFN_NUMBER* aperture, SIZE_T capacity, const EPI_PAGING_REC* h)
{
    if (!aperture || h->Bytes < sizeof(EPI_APERTURE_REC)) { return false; }
    const auto* r = reinterpret_cast<const EPI_APERTURE_REC*>(h);
    if (!r->Count || r->First > capacity || r->Count > capacity - r->First) { return false; }
    const SIZE_T bytes = (SIZE_T)r->Count * sizeof(PFN_NUMBER);
    if (h->Kind == EPI_PREC_MAP && h->Bytes == sizeof(*r) + bytes)
    { RtlCopyMemory(aperture + r->First, r + 1, bytes); }
    else if (h->Kind == EPI_PREC_UNMAP && h->Bytes == sizeof(*r))
    { RtlZeroMemory(aperture + r->First, bytes); }
    else { return false; }
    return true;
}

// Walk only metadata, never dereference historical DMA addresses. A complete
// run is evidence of a candidate, not authority to use a stale CPU pointer.
template<class Record, class Address>
static void EpiRangeHistory(const Record* records, ULONG capacity, ULONG next,
                            Address selected, ULONG start, ULONG end, ULONG* out)
{
    out[0]=next;
    ULONG cursor=end;
    ULONG_PTR base=0;
    for (ULONG j=0; j<capacity; ++j)
    {
        const auto& r=records[(next-1-j)%capacity];
        if (!r.At) { break; }
        if (r.Offset<start || r.Offset>=end || !r.Header.Bytes) { cursor=end; continue; }
        const ULONG_PTR at=reinterpret_cast<ULONG_PTR>(r.At)-r.Offset;
        if (at!=base || r.Header.Bytes!=cursor-r.Offset) { cursor=end; }
        if (r.Header.Bytes!=cursor-r.Offset) { continue; }
        base=at; cursor=r.Offset;
        if (cursor!=start) { continue; }
        if (base==reinterpret_cast<ULONG_PTR>(selected)) { ++out[1]; }
        else if (++out[2]==1) { out[3]=next-j; out[4]=r.Header.Kind; out[5]=r.Header.Bytes; }
        cursor=end;
    }
}
