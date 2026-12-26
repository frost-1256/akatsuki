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
    ULONG_PTR PrivKey;  // opaque pDmaBufferPrivateData pointer identity (never dereferenced at SubmitCommandVirtual)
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
                           ULONG offset, const void* data, ULONG bytes, ULONG_PTR privKey=0)
{
    if (!source || !bytes || ((offset|bytes)&7) || offset>=EPI_WDDM_PAGING_BUFFER_SIZE ||
        bytes>EPI_WDDM_PAGING_BUFFER_SIZE-offset) { return false; }
    EPI_PAGING_SLOT* slot=nullptr;
    for (auto& s:store->Slots)
    {
        if (!s.Live) { if (!slot) { slot=&s; } continue; }
        if (s.Source==source && s.Gva==gva && s.PrivKey==privKey) { slot=&s; break; }
    }
    if (!slot) { return false; }
    const ULONG first=offset/8, count=bytes/8;
    for (ULONG i=first;i<first+count;++i) { if (slot->Map[i]) { return false; } }
    slot->Gva=gva; slot->Source=source; slot->PrivKey=privKey;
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

// Two paging buffers can use the same VA (including Gva=0 in VidMm's paging ring) at the same time.
// When SubmitCommandVirtual passes a non-zero opaque pDmaBufferPrivateData pointer (privKey), narrow to slots with
// that exact pointer identity without dereferencing it. Remaining ambiguity is still refused.
static EPI_PAGING_SLOT* EpiClaimRange(EPI_PAGING_STORE* store, ULONGLONG va, ULONG bytes,
                                      ULONG_PTR source, ULONG* start, ULONG* matches, ULONG_PTR privKey=0)
{
    *matches=0;
    if (!bytes || (bytes&7) || bytes>EPI_WDDM_PAGING_BUFFER_SIZE) { return nullptr; }
    // mode: 0 = any slot, 1 = s.PrivKey == privKey, 2 = unkeyed slots (s.PrivKey == 0) only
    auto scan=[&](int mode) -> EPI_PAGING_SLOT*
    {
        *matches=0;
        EPI_PAGING_SLOT* found=nullptr;
        for (auto& s:store->Slots)
        {
            if (!s.Live || (source && s.Source!=source) || (!source && va<s.Gva)) { continue; }
            if (mode==1 && s.PrivKey!=privKey) { continue; }
            if (mode==2 && s.PrivKey!=0) { continue; }
            const ULONGLONG offset=source ? va : va-s.Gva;
            if ((offset&7) || offset>EPI_WDDM_PAGING_BUFFER_SIZE-bytes) { continue; }
            const ULONG pos=static_cast<ULONG>(offset);
            if (!EpiPendingRange(s,pos,pos+bytes)) { continue; }
            ++*matches; found=&s; *start=pos;
        }
        return (*matches==1) ? found : nullptr;
    };
    EPI_PAGING_SLOT* found=nullptr;
    if (!source && privKey!=0)
    {
        found=scan(1);
        // Only fall back to unkeyed slots (PrivKey == 0), never to a slot owned by a different nonzero PrivKey.
        if (!found && *matches==0) { found=scan(2); }
    }
    else
    {
        found=scan(0);
    }
    if (!found) { return nullptr; }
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
