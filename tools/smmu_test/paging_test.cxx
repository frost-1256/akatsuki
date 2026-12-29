// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdio>
using ULONG = unsigned long;
using ULONGLONG = unsigned long long;
using SIZE_T = size_t;
using ULONG_PTR = size_t;
using DXGK_PTE = ULONGLONG;
#define EPI_PT_LEVELS 3
#define EPI_PT_ENTRIES_AT(l) ((l)==2 ? 64u : 512u)
#define EPI_WDDM_PAGING_BUFFER_SIZE 65536u
#include "../../src/epinephrine/wddm/paging_layout.inc"
using PFN_NUMBER = ULONGLONG;

#include <cstring>
#define RtlCopyMemory(d,s,n) std::memcpy(d,s,n)
#define RtlZeroMemory(d,n) std::memset(d,0,n)
#include "../../src/epinephrine/wddm/paging_records.inc"
#include "../../src/epinephrine/wddm/paging_store.inc"

static void testAperture()
{
    PFN_NUMBER aperture[4]={0,9,10,0}, pages[]={41,42};
    struct Record { EPI_APERTURE_REC r; PFN_NUMBER data[2]; } a={}, b={}, c={};
    assert(!EpiBuildApertureRecord(&a,16,1,2,pages));
    assert(EpiBuildApertureRecord(&a,24,1,2,pages)==1);
    assert(EpiBuildApertureRecord(&b,sizeof(b),2,1,pages+1)==1);
    assert(EpiBuildApertureRecord(&c,16,1,2,nullptr)==2);
    pages[0]=pages[1]=99;
    assert(aperture[1]==9 && aperture[2]==10);
    assert(EpiApplyApertureRecord(aperture,4,&a.r.H) && aperture[1]==41 && aperture[2]==10);
    assert(EpiApplyApertureRecord(aperture,4,&b.r.H) && aperture[2]==42);
    assert(!EpiApplyApertureRecord(aperture,2,&c.r.H) && aperture[1]==41);
    assert(EpiApplyApertureRecord(aperture,4,&c.r.H) && !aperture[1] && !aperture[2]);
    a.r.H.Bytes=16;
    assert(!EpiApplyApertureRecord(aperture,4,&a.r.H));
}

static void testStore()
{
    static EPI_PAGING_STORE store{};
    unsigned char bytes[944]{};
    const EPI_PAGING_REC first{2,48};
    std::memcpy(bytes,&first,sizeof(first));
    ULONG start=0, matches=0;
    auto put=[&](ULONG_PTR id, ULONG off, ULONG len, ULONGLONG va=0) {
        return EpiStageRecord(&store,va,id,off,bytes,len);
    };
    auto claim=[&](ULONGLONG pos,ULONG len,ULONG_PTR id=0) {
        return EpiClaimRange(&store,pos,len,id,&start,&matches);
    };
    // v140 fence 20. Model the observed 48-byte first record and total
    // length; the remaining record boundaries are synthetic.
    assert(put(1,62960,48) && put(1,63008,896));
    assert(put(2,0,48));
    std::memset(bytes,0,sizeof(bytes));
    assert(!claim(62960,40) && !claim(62968,936) && !claim(62960,952));
    auto* a=claim(62960,944);
    assert(a && a->Source==1 && start==62960 && matches==1);
    assert(!std::memcmp(a->Data+start,&first,sizeof(first)));
    assert(!claim(62960,944) && !put(1,62960,48));
    EpiFinishRange(a,62960,63904,true);
    assert(claim(62960,944)==a);
    EpiFinishRange(a,62960,63904,false);
    assert(!claim(62960,944));
    assert(put(1,0,48));
    assert(!claim(0,48) && matches==2);
    auto* b=claim(0,48,2);
    assert(b && b->Source==2);
    EpiFinishRange(b,0,48,false);
    a=claim(0,48); assert(a && a->Source==1);
    EpiFinishRange(a,0,48,false);
    assert(put(3,0,48,0x100000000ULL) && put(3,96,48,0x100000000ULL));
    assert(!claim(0x100000000ULL,144));
    assert(!claim(0xffffffffULL,48));
    auto* c=claim(0x100000060ULL,48);
    assert(c && start==96);
    EpiFinishRange(c,96,144,false);
    assert(claim(0x100000000ULL,48)==c);
    EpiFinishRange(c,0,48,false);
    assert(!put(1,65528,48) && !put(1,1,48) && !put(1,0,0));
    for (ULONG i=1;i<=EPI_PAGING_SLOTS;++i) { assert(put(i,i*48,48)); }
    assert(!put(EPI_PAGING_SLOTS+1,0,48));
    for (ULONG i=1;i<=EPI_PAGING_SLOTS;++i) {
        auto* slot=claim(i*48,48);
        assert(slot && slot->Source==i);
        EpiFinishRange(slot,i*48,i*48+48,false);
    }
    assert(put(9,65488,48));
    auto* tail=claim(65488,48);
    assert(tail && tail->Source==9);
    EpiFinishRange(tail,65488,65536,false);

    // Two processes with records at the same VA, in both build orders: every claim by VA is refused, whichever slot is
    // older and whether or not one of them starts exactly at the VA. Nothing is claimed, and the owner of each slot can
    // still claim its own records.
    const auto collide=[&](ULONG_PTR p,ULONG pOff,ULONG_PTR q,ULONG qOff,ULONGLONG va) {
        assert(put(p,pOff,48,va-pOff) && put(q,qOff,48,va-qOff));
        for (int retry=0;retry<2;++retry) { assert(!claim(va,48) && matches==2); }
        auto* second=claim(qOff,48,q);
        assert(second && second->Source==q && start==qOff && matches==1);
        // The submit of one process has claimed its slot; the other one is unique again.
        auto* rest=claim(va,48);
        assert(rest && rest!=second && rest->Source==p && start==pOff && matches==1);
        EpiFinishRange(second,qOff,qOff+48,false); EpiFinishRange(rest,pOff,pOff+48,false);
        assert(!claim(va,48) && matches==0);
    };
    collide(101,48,102,0,0x100030ULL);
    collide(102,0,101,48,0x100030ULL);
    collide(201,0,202,0,0x200000ULL);
    collide(202,0,201,0,0x200000ULL);

    // v183 0x119 (P1=2, P2=STATUS_INVALID_PARAMETER): two VidMm system paging buffers both mapped at Gva=0
    // with pending records at [0x1460, 0x1460+0x178), disambiguated by opaque pDmaBufferPrivateData (privKey)
    // without dereferencing Priv.
    assert(EpiStageRecord(&store,0,301,0x1460,bytes,0x148,0xF89D5F10ULL));
    assert(EpiStageRecord(&store,0,301,0x15A8,bytes,0x30,0xF89D5F10ULL));
    assert(EpiStageRecord(&store,0,302,0x1460,bytes,0x148,0xF89D6120ULL));
    assert(EpiStageRecord(&store,0,302,0x15A8,bytes,0x30,0xF89D6120ULL));
    // Without privKey, VA-only claim still refuses ambiguity.
    assert(!EpiClaimRange(&store,0x1460,0x178,0,&start,&matches,0) && matches==2);
    // With privKey, each buffer claims uniquely.
    auto* p2=EpiClaimRange(&store,0x1460,0x178,0,&start,&matches,0xF89D6120ULL);
    assert(p2 && p2->Source==302 && start==0x1460 && matches==1);
    // A duplicate/mismatched claim with privKey 0xF89D6120 must NOT fall back and consume 0xF89D5F10's pending slot!
    assert(!EpiClaimRange(&store,0x1460,0x178,0,&start,&matches,0xF89D6120ULL) && matches==0);
    auto* p1=EpiClaimRange(&store,0x1460,0x178,0,&start,&matches,0xF89D5F10ULL);
    assert(p1 && p1->Source==301 && start==0x1460 && matches==1);
    EpiFinishRange(p2,0x1460,0x15D8,false);
    EpiFinishRange(p1,0x1460,0x15D8,false);
    // Fallback when slot has PrivKey==0 (null pDmaBufferPrivateData at BuildPagingBuffer) still works.
    assert(EpiStageRecord(&store,0,303,0x100,bytes,48,0));
    auto* p3=EpiClaimRange(&store,0x100,48,0,&start,&matches,0xDEADULL);
    assert(p3 && p3->Source==303 && start==0x100 && matches==1);
    EpiFinishRange(p3,0x100,0x130,false);
    // Mismatched nonzero privKey against another nonzero privKey must be refused even when only one slot exists.
    assert(EpiStageRecord(&store,0,304,0x200,bytes,48,0xAAAAULL));
    assert(!EpiClaimRange(&store,0x200,48,0,&start,&matches,0xBBBBULL) && matches==0);
    auto* p4=EpiClaimRange(&store,0x200,48,0,&start,&matches,0xAAAAULL);
    assert(p4 && p4->Source==304 && start==0x200 && matches==1);
    EpiFinishRange(p4,0x200,0x230,false);
    puts("Paging store: fence 20, snapshot, retry, retirement, slot saturation, refused VA collisions, PrivKey disambiguation passed");
}

int main()
{
    testAperture();
    testStore();
    assert(EpiPublishPagingRange(true, 8, 65528));
    assert(!EpiPublishPagingRange(false, 0, 65536));
    assert(!EpiPublishPagingRange(true, 8, 65529));
    assert(!EpiPublishPagingRange(true, ~0u, 10));
    EPI_PAGING_REC shortHeader{2,8};
    assert(!EpiValidPteRecord(&shortHeader));
    ULONGLONG table[512]{};
    EPI_PTE_REC r{{2,40},table,0,512,1,0};
    auto valid = [&]() { return EpiValidPteRecord(&r.H); };
    assert(valid());
    r.Repeat=2; assert(!valid());
    r.Repeat=0; assert(!valid());
    r.H.Bytes=4128; assert(valid());
    r.Start=1; assert(!valid());
    r.Start=~0u; assert(!valid());
    r.Start=63; r.Count=1; r.H.Bytes=40; r.Level=2; assert(valid());
    r.Start=64; assert(!valid());
    r.Start=0; r.Level=3; assert(!valid());
    r.Level=0; r.Table=nullptr; assert(!valid());
    unsigned char a[64]{}, b[64]{};
    struct Record { unsigned char* At; EPI_PAGING_REC Header; ULONG Offset; };
    Record history[4]={{a+24,{2,16},24},{b+8,{1,32},8},{},{a+8,{2,16},8}};
    ULONG info[6]{};
    EpiRangeHistory(history,4,6,b,8,40,info);
    assert(info[1]==1 && info[2]==1 && info[3]==4 && info[4]==2 && info[5]==16);
    history[0].At=b+24;
    ULONG split[6]{};
    EpiRangeHistory(history,4,6,b,8,40,split);
    assert(split[1]==1 && !split[2]);
    puts("Paging: publish bounds, empty builds, truncated PTE, repeat, payload and table limits passed");
}
