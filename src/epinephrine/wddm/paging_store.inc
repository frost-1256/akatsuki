// SPDX-License-Identifier: MIT
// All mutations under QueueLock except reset after the worker quiesces.
// Source is an opaque identity only. No DMA memory access at submission.
#ifndef EPI_PAGING_SLOTS
#define EPI_PAGING_SLOTS 32
#endif
struct EPI_PAGING_SLOT
{
    ULONGLONG Gva;
    ULONG_PTR Source;
    ULONG Live;
    ULONG Reserved; // keep the record data naturally 8-byte aligned
    // Length in eight-byte units at record starts, continuation elsewhere.
    enum : unsigned short { Held=0x8000, Inside=0xffff };
    unsigned short Map[EPI_WDDM_PAGING_BUFFER_SIZE/8];
    unsigned char Data[EPI_WDDM_PAGING_BUFFER_SIZE];
};
static_assert(sizeof(ULONG_PTR)==8 && sizeof(ULONG)==4, "64-bit paging store layout");
struct EPI_PAGING_STORE { EPI_PAGING_SLOT Slots[EPI_PAGING_SLOTS]; };

static bool EpiStageRecord(EPI_PAGING_STORE* store, ULONGLONG gva, ULONG_PTR source,
                           ULONG offset, const void* data, ULONG bytes)
{
    if (!source || !bytes || ((offset|bytes)&7) || offset>=EPI_WDDM_PAGING_BUFFER_SIZE ||
        bytes>EPI_WDDM_PAGING_BUFFER_SIZE-offset) { return false; }
    EPI_PAGING_SLOT* slot=nullptr;
    for (auto& s:store->Slots)
    {
        if (!s.Live) { if (!slot) { slot=&s; } continue; }
        if (s.Source==source && s.Gva==gva) { slot=&s; break; }
    }
    if (!slot) { return false; }
    const ULONG first=offset/8, count=bytes/8;
    for (ULONG i=first;i<first+count;++i) { if (slot->Map[i]) { return false; } }
    slot->Gva=gva; slot->Source=source;
    RtlCopyMemory(slot->Data+offset,data,bytes);
    slot->Map[first]=static_cast<unsigned short>(count);
    for (ULONG i=first+1;i<first+count;++i) { slot->Map[i]=EPI_PAGING_SLOT::Inside; }
    slot->Live+=bytes;
    return true;
}

// Check a chain of whole, still-pending records. Never choose by recency.
static bool EpiPendingRange(const EPI_PAGING_SLOT& s, ULONG start, ULONG end)
{
    for (ULONG i=start/8;i<end/8;)
    {
        const ULONG n=s.Map[i];
        if (!n || (n&EPI_PAGING_SLOT::Held) || n>end/8-i) { return false; }
        i+=n;
    }
    return true;
}

// Two processes can use the same paging buffer VA at the same time. A range that more than one slot holds is refused:
// choosing one of them could run the page table updates of the other process.
static EPI_PAGING_SLOT* EpiClaimRange(EPI_PAGING_STORE* store, ULONGLONG va, ULONG bytes,
                                      ULONG_PTR source, ULONG* start, ULONG* matches)
{
    *matches=0;
    if (!bytes || (bytes&7) || bytes>EPI_WDDM_PAGING_BUFFER_SIZE) { return nullptr; }
    EPI_PAGING_SLOT* found=nullptr;
    for (auto& s:store->Slots)
    {
        if (!s.Live || (source && s.Source!=source) || (!source && va<s.Gva)) { continue; }
        const ULONGLONG offset=source ? va : va-s.Gva;
        if ((offset&7) || offset>EPI_WDDM_PAGING_BUFFER_SIZE-bytes) { continue; }
        const ULONG pos=static_cast<ULONG>(offset);
        if (!EpiPendingRange(s,pos,pos+bytes)) { continue; }
        ++*matches; found=&s; *start=pos;
    }
    if (*matches!=1) { return nullptr; }
    for (ULONG i=*start/8;i<(*start+bytes)/8;)
    {
        const ULONG n=found->Map[i];
        found->Map[i]|=EPI_PAGING_SLOT::Held;
        i+=n;
    }
    return found;
}

// Preemption returns the range for resubmission. Completed data cannot match again.
static void EpiFinishRange(EPI_PAGING_SLOT* s, ULONG start, ULONG end, bool retry)
{
    if (!s) { return; }
    if (retry)
    {
        for (ULONG i=start/8;i<end/8;)
        {
            s->Map[i]&=0x7fff;
            i+=s->Map[i];
        }
    }
    else
    {
        RtlZeroMemory(s->Map+start/8,(end-start)/8*sizeof(s->Map[0]));
        s->Live-=end-start;
    }
}
