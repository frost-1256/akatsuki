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
