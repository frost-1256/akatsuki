// SPDX-License-Identifier: MIT
#define EPI_SMMU_HOST_TEST
// Compile the actual implementation against memory/MMIO mocks.
#include "../../src/epinephrine/epi_smmu.cxx"

static void Baseline() {
    std::memset(mmio,0,sizeof(mmio)); std::memset(cc,0,sizeof(cc)); std::memset(gmu,0,sizeof(gmu));
    mmio[0]=0x002C0406; mmio[0x20/4]=0x4C017E06; mmio[0x24/4]=0x30000007;
    mmio[0x28/4]=0x5511; mmio[0x3C/4]=0x24;
    cc[0x106C/4]=0x80000000; cc[0x100C/4]=1; gmu[0]=1; gmu[0x340/4]=0xC0;
    dropOffset=0xFFFFFFFF; dropAlways=false; syncTimeout=false; syncCb1Timeout=false; failAfter=-1;
    fsrWritesCb0=0; fsrWritesCb1=0; gfsrWrites=0;
}
static ULONGLONG Walk(EPI_SMMU* c, ULONGLONG a) {
    // Independent descriptor walk using physical addresses, not implementation lookup.
    ULONGLONG* t=c->Root.Va;
    const unsigned shifts[]={30,21};
    for (unsigned shift:shifts) {
        ULONGLONG d=t[(a>>shift)&511]; assert((d&3)==3);
        t=nullptr;
        for (const auto& p:allocations) if (p.second==(d&0xFFFFFF000ULL)) t=static_cast<ULONGLONG*>(p.first);
        assert(t);
    }
    return t[(a>>12)&511];
}
static EPI_SMMU* NewMapped() {
    EPI_SMMU* c=nullptr; assert(EpiSmmuCreate(nullptr,&c)==0);
    assert(EpiSmmuMap(c,0x4000,{0x90000000},0xE000,EPI_SMMU_READ|EPI_SMMU_PRIVILEGED)==0);
    return c;
}
int main() {
    Baseline();
    EPI_SMMU* c=NewMapped();
    ULONGLONG pte=Walk(c,0x11000);
    assert((pte&0xFFFFFF000ULL)==0x9000D000);
    assert((pte&0xCC)==0x80); // privileged RO, AttrIndx0
    assert((pte&(1ULL<<11))!=0); // nG: ASID invalidation includes every leaf
    assert(EpiSmmuMap(c,0x4001,{0x90000000},0x1000,1)==STATUS_INVALID_PARAMETER);
    assert(EpiSmmuMap(c,0x100000000ULL,{0x90000000},0x1000,1)==STATUS_INVALID_PARAMETER);
    assert(EpiSmmuMap(c,0x1000,{0x1000000000LL},0x1000,1)==STATUS_INVALID_PARAMETER);
    assert(EpiSmmuMap(c,0x1000,{0x90000000},0x1000,2)==STATUS_INVALID_PARAMETER);
    // Overlap halfway through request must leave its initial hole untouched.
    assert(EpiSmmuMap(c,0x3000,{0xA0000000},0x2000,3)==STATUS_CONFLICTING_ADDRESSES);
    assert(Walk(c,0x3000)==0);
    assert(EpiSmmuUnmap(c,0x3000,0x2000)==STATUS_NOT_FOUND);
    assert(Walk(c,0x4000)!=0);
    // Cross both a 2MB and a 1GB boundary; also test the last legal IOVA page.
    assert(EpiSmmuMap(c,0x3FFFF000,{0xB0000000},0x3000,3)==0);
    assert((Walk(c,0x40001000)&0xFFFFFF000ULL)==0xB0002000);
    assert((Walk(c,0x40001000)&0xCC)==0x40); // unprivileged RW
    assert(EpiSmmuMap(c,0xFFFFF000,{0xFFFFFF000LL},0x1000,3)==0);
    assert((Walk(c,0xFFFFF000)&0xFFFFFF000ULL)==0xFFFFFF000ULL);
    // Allocation failures at each stage roll back tables and preserve old mappings.
    const SIZE_T count=allocations.size();
    for(int n=0;n<5;++n) {
        failAfter=n;
        NTSTATUS st=EpiSmmuMap(c,0x80000000,{0xC0000000},0x201000,3);
        failAfter=-1;
        assert(st==STATUS_INSUFFICIENT_RESOURCES);
        assert(allocations.size()==count); assert(Walk(c,0x4000)!=0);
    }
    ULONG saved[RTL_NUMBER_OF(ConfigOffsets)];
    for(ULONG i=0;i<RTL_NUMBER_OF(ConfigOffsets);++i) {
        saved[i]=0x120+i; mmio[ConfigOffsets[i]/4]=saved[i];
    }
    ULONG fsr=0,syn=0; ULONGLONG far=0;
    EPI_SMMU_ID_SNAPSHOT snap={};
    assert(EpiSmmuQueryIdSnapshot(nullptr,&snap)==STATUS_INVALID_PARAMETER);
    assert(EpiSmmuQueryIdSnapshot(c,nullptr)==STATUS_INVALID_PARAMETER);
    assert(EpiSmmuQueryIdSnapshot(c,&snap)==STATUS_NOT_FOUND);
    // Occupied owner and unexpected global configuration refuse without MMIO writes.
    ULONG before=mmioWrites; mmio[0]|=1;
    assert(EpiSmmuEnable(c,cc,gmu)==STATUS_NOT_SUPPORTED); assert(mmioWrites==before);
    assert(EpiSmmuQueryIdSnapshot(c,&snap)==0 && snap.Version==1 && snap.Bytes==32);
    assert(snap.Idr0==0x4C017E06 && snap.Idr1==0x30000007 && snap.Idr2==0x5511 && snap.Idr7==0x24);
    assert(snap.Scr0==0x002C0407 && snap.MismatchMask==(1UL<<4));
    // Both observed words must pass. Every other single-bit change must fail closed.
    for (ULONG base : {0x002C0406UL, 0x002D0406UL}) {
        for (ULONG bit=0; bit<32; ++bit) {
            if (bit==16) continue;
            mmio[0]=base^(1UL<<bit);
            assert(EpiSmmuEnable(c,cc,gmu)==STATUS_NOT_SUPPORTED && mmioWrites==before);
            assert(EpiSmmuQueryIdSnapshot(c,&snap)==0 && snap.Scr0==mmio[0] && snap.MismatchMask==(1UL<<4));
        }
    }
    mmio[0]=0x002D0406;
    for (ULONG offset : {0x814UL, Cb+6UL*0x1000UL}) {
        mmio[offset/4]=(offset==0x814 ? 0x80000000UL : 1UL);
        assert(EpiSmmuEnable(c,cc,gmu)==STATUS_DEVICE_BUSY && mmioWrites==before);
        mmio[offset/4]=0;
    }
    assert(EpiSmmuEnable(c,cc,gmu)==0);
    assert(EpiSmmuQueryIdSnapshot(c,&snap)==0 && snap.Scr0==0x002D0406 && !snap.MismatchMask);
    assert(EpiSmmuDisable(c)==0 && mmio[0]==0x002D0406);
    before=mmioWrites;
    mmio[0]=0x002C0406;
    // Verify each ID register mismatch and multi-register capture without short-circuiting.
    mmio[0x20/4]=0xDEAD0000; mmio[0x28/4]=0x5512;
    assert(EpiSmmuEnable(c,cc,gmu)==STATUS_NOT_SUPPORTED); assert(mmioWrites==before);
    assert(EpiSmmuQueryIdSnapshot(c,&snap)==0 && snap.Idr0==0xDEAD0000 && snap.Idr2==0x5512);
    assert(snap.Scr0==0x002C0406 && snap.MismatchMask==((1UL<<0)|(1UL<<2)));
    mmio[0x20/4]=0x4C017E06; mmio[0x28/4]=0x5511;
    mmio[0x804/4]=0x80000006;
    assert(EpiSmmuEnable(c,cc,gmu)==STATUS_DEVICE_BUSY); assert(mmioWrites==before); mmio[0x804/4]=0;
    assert(EpiSmmuEnable(c,cc,gmu)==0);
    assert(EpiSmmuQueryIdSnapshot(c,&snap)==0 && snap.MismatchMask==0 && snap.Scr0==0x002C0406);
    assert(mmio[0]==0x002C0406 && mmio[0x800/4]==0x84000005);
    assert(mmio[0x10030/4]==0x802020 && mmio[0x10010/4]==0x38011);
    assert(mmio[Cb/4]==0x1127 && !(mmio[Cb/4]&0x40)); // reporting on, IRQ off
    assert(EpiSmmuMap(c,0x60000000,{0xD0000000},0x1000,3)==STATUS_DEVICE_BUSY);
    assert(EpiSmmuUnmap(c,0x4000,0x1000)==STATUS_DEVICE_BUSY);
    assert(EpiSmmuDestroy(c)==STATUS_DEVICE_BUSY);
    EPI_SMMU* second=NewMapped(); assert(EpiSmmuEnable(second,cc,gmu)==STATUS_DEVICE_BUSY);
    assert(EpiSmmuDestroy(second)==0);
    gmu[0]=0; mmio[0x10058/4]=2; mmio[0x10060/4]=0x60004000; mmio[0x10064/4]=1; mmio[0x10068/4]=0x1234;
    before=mmioWrites;
    assert(EpiSmmuQueryFault(c,&fsr,&far,&syn)==0);
    assert(fsr==2 && far==0x160004000ULL && syn==0x1234 && mmioWrites==before);
    ULONG global[4]={0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF};
    const ULONG globalOffsets[]={0x48,0x50,0x54,0x58};
    for(ULONG i=0;i<4;++i) mmio[globalOffsets[i]/4]=0xA0+i;
    assert(EpiSmmuQueryGlobalFault(c,global)==0 && mmioWrites==before);
    for(ULONG i=0;i<4;++i) assert(global[i]==0xA0+i && mmio[globalOffsets[i]/4]==0xA0+i);
    assert(EpiSmmuQueryGlobalFault(nullptr,global)==STATUS_INVALID_PARAMETER);
    assert(EpiSmmuQueryGlobalFault(c,nullptr)==STATUS_INVALID_PARAMETER);
    cc[0x106C/4]=0;
    assert(EpiSmmuQueryGlobalFault(c,global)==STATUS_INVALID_DEVICE_STATE && mmioWrites==before);
    cc[0x106C/4]=0x80000000;
    assert(EpiSmmuDisable(c)==STATUS_INVALID_DEVICE_STATE && mmioWrites==before); gmu[0]=1;
    syncTimeout=true;
    assert(EpiSmmuDisable(c)==STATUS_IO_TIMEOUT && stalls>=1000);
    assert(EpiSmmuDestroy(c)==STATUS_DEVICE_BUSY); syncTimeout=false;
    assert(EpiSmmuDisable(c)==0);
    for(ULONG i=0;i<RTL_NUMBER_OF(ConfigOffsets);++i) assert(mmio[ConfigOffsets[i]/4]==saved[i]);
    assert(mmio[0]==0x002C0406 && mmio[0x800/4]==0 && mmio[Cb/4]==0);
    assert(EpiSmmuDisable(c)==0);
    // Inject a dropped setup write: Enable must restore baseline and release ownership.
    dropOffset=0x10030;
    assert(EpiSmmuEnable(c,cc,gmu)==STATUS_IO_DEVICE_ERROR);
    assert(c->Regs==nullptr && Owner==nullptr);
    assert(EpiSmmuEnable(c,cc,gmu)==0);
    // Failed restoration keeps the tables pinned and allows a later retry.
    dropOffset=0x1800; dropAlways=true;
    assert(EpiSmmuDisable(c)==STATUS_IO_DEVICE_ERROR);
    assert(EpiSmmuDestroy(c)==STATUS_DEVICE_BUSY);
    dropOffset=0xFFFFFFFF; assert(EpiSmmuDisable(c)==0);
    assert(EpiSmmuUnmap(c,0x4000,0xE000)==0);
    assert(EpiSmmuDestroy(c)==0); assert(allocations.empty() && Owner==nullptr);
    // GPU IDs 0/1 use separate DT-compatible SMRs, sharing CB0 without matching each other or GMU ID5.
    Baseline(); c=NewMapped();
    assert(EpiSmmuConfigureGpuStreams(c)==0);
    assert(EpiSmmuMap(c,0x70000000,{0xA0000000},0xA000,EPI_SMMU_READ)==0);
    assert(EpiSmmuMap(c,0x70010000,{0xA0010000},0x8000,EPI_SMMU_READ|EPI_SMMU_WRITE)==0);
    assert(EpiSmmuMap(c,0x70020000,{0xA0020000},0x1000,EPI_SMMU_READ|EPI_SMMU_WRITE|EPI_SMMU_PRIVILEGED)==0);
    assert((Walk(c,0x70000000)&0xC0)==0xC0); // SQE RO, unprivileged reads allowed
    assert((Walk(c,0x70010000)&0xC0)==0x40); // ring RW
    assert((Walk(c,0x70020000)&0xC0)==0); // RPTR privileged RW
    mmio[0x804/4]=0x44; mmio[0xC04/4]=0x200;
    mmio[0x808/4]=0x88; mmio[0xC08/4]=0x300;
    assert(EpiSmmuEnable(c,cc,gmu)==0);
    assert(mmio[0x800/4]==0x84000005 && mmio[0x804/4]==0x84000000 && mmio[0xC04/4]==0);
    assert(mmio[0x808/4]==0x84000001 && mmio[0xC08/4]==0);
    for(ULONG i=0;i<2;++i) {
        const ULONG smr=mmio[(0x804+i*4)/4], mask=(smr>>16)&0x7FFF, id=smr&0x7FFF;
        assert(mask==0x400 && id==i && ((i^id)&~mask)==0 && (((i|0x400)^id)&~mask)==0);
        assert((((i^1)^id)&~mask)!=0 && ((5^id)&~mask)!=0);
    }
    assert(EpiSmmuConfigureGpuStreams(c)==STATUS_DEVICE_BUSY);
    // Failed invalidation must leave ownership/tables pinned, before disabling CB0.
    dropOffset=0x804; dropAlways=true;
    assert(EpiSmmuDisable(c)==STATUS_IO_DEVICE_ERROR && Owner==c && mmio[Cb/4]==0x1127);
    assert(mmio[0x808/4]==0x88); // the other GPU stream is still invalidated on this failure
    assert(EpiSmmuDestroy(c)==STATUS_DEVICE_BUSY);
    // Failed S2CR1 restore leaves both streams invalid and the CB stopped, and remains retryable.
    dropOffset=0xC04;
    assert(EpiSmmuDisable(c)==STATUS_IO_DEVICE_ERROR && Owner==c && mmio[Cb/4]==0);
    assert(!(mmio[0x800/4]&0x80000000) && !(mmio[0x804/4]&0x80000000) && !(mmio[0x808/4]&0x80000000));
    assert(mmio[0xC08/4]==0x300); // S2CR2 restore is attempted despite the S2CR1 mismatch
    dropOffset=0xFFFFFFFF;
    assert(EpiSmmuDisable(c)==0 && Owner==nullptr);
    assert(mmio[0x804/4]==0x44 && mmio[0xC04/4]==0x200);
    assert(mmio[0x808/4]==0x88 && mmio[0xC08/4]==0x300);
    EPI_SMMU_GPU_STREAMS_TRACE streams={};
    assert(EpiSmmuQueryGpuStreams(c,&streams)==0 && streams.RestoreStatus==0);
    for(ULONG i=0;i<2;++i) {
        assert(streams.SmrReadback[i]==(0x84000000|i) && streams.S2crReadback[i]==0);
        assert(streams.SmrRestored[i]==(i==0 ? 0x44UL : 0x88UL) && streams.S2crRestored[i]==(i==0 ? 0x200UL : 0x300UL));
    }
    // The second GPU stream has the same retention and retry rules.
    assert(EpiSmmuEnable(c,cc,gmu)==0); dropOffset=0x808; dropAlways=true;
    assert(EpiSmmuDisable(c)==STATUS_IO_DEVICE_ERROR && Owner==c && mmio[Cb/4]==0x1127);
    assert(mmio[0x804/4]==0x44 && EpiSmmuDestroy(c)==STATUS_DEVICE_BUSY);
    dropOffset=0xFFFFFFFF; assert(EpiSmmuDisable(c)==0);
    assert(EpiSmmuEnable(c,cc,gmu)==0); dropOffset=0xC08;
    assert(EpiSmmuDisable(c)==STATUS_IO_DEVICE_ERROR && Owner==c && mmio[Cb/4]==0);
    dropOffset=0xFFFFFFFF; assert(EpiSmmuDisable(c)==0);
    // Failure in either GPU S2CR/SMR setup rolls back both pairs and the GMU path.
    const ULONG setupFailures[]={0xC04,0xC08,0x804,0x808};
    for(ULONG off:setupFailures) {
        dropOffset=off; dropAlways=false;
        assert(EpiSmmuEnable(c,cc,gmu)==STATUS_IO_DEVICE_ERROR && c->Regs==nullptr && Owner==nullptr);
        assert(mmio[0x804/4]==0x44 && mmio[0xC04/4]==0x200);
        assert(mmio[0x808/4]==0x88 && mmio[0xC08/4]==0x300);
    }
    assert(EpiSmmuDestroy(c)==0 && allocations.empty());
    // W-2b must isolate the live GMU from per-process TTBR0 changes. Check TG1's
    // different 4KB encoding as well as all saved CB1 registers and rollback.
    Baseline(); c=NewMapped(); assert(EpiSmmuConfigureWddm(c)==0);
    ULONG gmuSaved[RTL_NUMBER_OF(GmuConfigOffsets)];
    for(ULONG i=0;i<RTL_NUMBER_OF(GmuConfigOffsets);++i) {
        gmuSaved[i]=0x220+i; mmio[GmuConfigOffsets[i]/4]=gmuSaved[i];
    }
    assert(EpiSmmuEnable(c,cc,gmu)==0);
    assert(mmio[0xC00/4]==1 && mmio[0xC04/4]==0 && mmio[0xC08/4]==0);
    const ULONG tcr=mmio[0x10030/4];
    assert((tcr&63)==28 && ((tcr>>16)&63)==32 && ((tcr>>14)&3)==0 && ((tcr>>30)&3)==2);
    assert(((tcr>>8)&15)==0 && ((tcr>>24)&15)==0 && !(tcr&(1UL<<23)));
    assert(mmio[0x11030/4]==0x802020 && mmio[0x11000/4]==0x1127);
    assert(mmio[0x10038/4]==0x44 && mmio[0x11038/4]==0x44);
    ULONGLONG boot=0; assert(EpiSmmuQueryWddm(c,&boot)==0 && boot==(c->Root.Pa|(1ULL<<48)));
    assert(mmio[0x10028/4]==static_cast<ULONG>(c->Root.Pa) && mmio[0x1002C/4]==static_cast<ULONG>(boot>>32));
    assert(EpiSmmuVerifyWddmBoot(c)==0);
    mmio[0x10028/4]^=0x1000; assert(EpiSmmuVerifyWddmBoot(c)==STATUS_IO_DEVICE_ERROR); mmio[0x10028/4]^=0x1000;
    for(ULONG format:{0UL,0x200UL,0x400UL,0x600UL}) {
        mmio[0x11058/4]=format; mmio[0x11060/4]=0xEFE73FD7;
        mmio[0x11064/4]=0x1F634; mmio[0x11068/4]=0xF001B;
        assert(EpiSmmuVerifyWddmBoot(c)==0);
        assert(EpiSmmuQueryBankFault(c,1,&fsr,&far,&syn)==0);
        assert(fsr==format && far==0x0001F634EFE73FD7ULL && syn==0xF001B);
        assert((fsr&EPI_SMMU_FSR_FAULT_MASK)==0);
    }
    for(ULONG bit:{1UL,2UL,3UL,4UL,5UL,6UL,7UL,8UL,30UL,31UL}) {
        mmio[0x11058/4]=0x400|(1UL<<bit);
        assert(EpiSmmuVerifyWddmBoot(c)==STATUS_IO_DEVICE_ERROR);
    }
    mmio[0x11058/4]=0x400;
    assert(EpiSmmuQueryBankFault(c,2,&fsr,&far,&syn)==STATUS_INVALID_PARAMETER);
    syncCb1Timeout=true;
    assert(EpiSmmuDisable(c)==STATUS_IO_TIMEOUT && Owner==c && EpiSmmuDestroy(c)==STATUS_DEVICE_BUSY);
    syncCb1Timeout=false; assert(EpiSmmuDisable(c)==0 && Owner==nullptr);
    assert(EpiSmmuEnable(c,cc,gmu)==0);
    mmio[0x10024/4]^=0x30000; assert(EpiSmmuVerifyWddmBoot(c)==STATUS_IO_DEVICE_ERROR); mmio[0x10024/4]^=0x30000;
    mmio[0x11058/4]=2; assert(EpiSmmuVerifyWddmBoot(c)==STATUS_IO_DEVICE_ERROR); mmio[0x11058/4]=0;
    // Dropping a CB1 restore must keep both banks disabled and ownership pinned.
    dropOffset=0x11030; dropAlways=true;
    assert(EpiSmmuDisable(c)==STATUS_IO_DEVICE_ERROR && Owner==c);
    assert(mmio[0x10000/4]==0 && mmio[0x11000/4]==0 && EpiSmmuDestroy(c)==STATUS_DEVICE_BUSY);
    dropOffset=0xFFFFFFFF; assert(EpiSmmuDisable(c)==0 && Owner==nullptr);
    for(ULONG i=0;i<RTL_NUMBER_OF(GmuConfigOffsets);++i) assert(mmio[GmuConfigOffsets[i]/4]==gmuSaved[i]);
    const ULONG w2SetupFailures[]={0x1804,0x1004,0x11010,0x11030,0x11020,0x11024,0x11028,0x1102C,0x11038,0x1103C,0x11000};
    for(ULONG off:w2SetupFailures) {
        // Choose a nonzero starting value for SCTLR so a dropped disable is visible.
        if(off==0x11000) { mmio[off/4]=0x1000; }
        dropOffset=off; dropAlways=false;
        assert(EpiSmmuEnable(c,cc,gmu)==STATUS_IO_DEVICE_ERROR && Owner==nullptr);
        mmio[0x11000/4]=0;
        for(ULONG i=0;i<RTL_NUMBER_OF(GmuConfigOffsets);++i) assert(mmio[GmuConfigOffsets[i]/4]==gmuSaved[i]);
    }
    const ULONGLONG prr=c->PrrPage.Pa;
    assert(prr && EpiSmmuDestroy(c)==0 && allocations.size()==1);
    for(int restart=0;restart<2;++restart) {
        Baseline(); c=NewMapped(); assert(EpiSmmuConfigureWddm(c)==0);
        assert(c->PrrPage.Pa==prr && Empty(&c->PrrPage));
        syncedAsids=0;
        assert(EpiSmmuEnable(c,cc,gmu)==0 && syncedAsids==0x12);
        syncedAsids=0;
        assert(EpiSmmuDisable(c)==0 && syncedAsids==0x12);
        assert(EpiSmmuDestroy(c)==0 && allocations.size()==1);
    }
    // WDDM warm restart must clear stale W1C faults in CB0_FSR/CB1_FSR/sGFSR before enable completes,
    // perform zero FSR/sGFSR writes on a clean cold boot (FORMAT=0x400 only), and preserve post-enable faults.
    {
        Baseline(); c=NewMapped(); assert(EpiSmmuConfigureWddm(c)==0);
        mmio[0x10058/4]=0x400; mmio[0x11058/4]=0x400; mmio[0x48/4]=0;
        assert(EpiSmmuEnable(c,cc,gmu)==0);
        assert(fsrWritesCb0==0 && fsrWritesCb1==0 && gfsrWrites==0);
        assert(mmio[0x10058/4]==0x400 && mmio[0x11058/4]==0x400 && mmio[0x48/4]==0);
        assert(EpiSmmuVerifyWddmBoot(c)==0);
        assert(EpiSmmuDisable(c)==0);

        // Stale CB0_FSR only: clear CB0_FSR, leave CB1_FSR/sGFSR untouched (zero writes).
        mmio[0x10058/4]=0x80000402; mmio[0x11058/4]=0x400; mmio[0x48/4]=0;
        fsrWritesCb0=0; fsrWritesCb1=0; gfsrWrites=0;
        assert(EpiSmmuEnable(c,cc,gmu)==0);
        assert(fsrWritesCb0==1 && fsrWritesCb1==0 && gfsrWrites==0);
        assert(mmio[0x10058/4]==0x400 && mmio[0x11058/4]==0x400 && mmio[0x48/4]==0);
        assert(EpiSmmuQueryBankFault(c,0,&fsr,&far,&syn)==0 && fsr==0x400 && (fsr&EPI_SMMU_FSR_FAULT_MASK)==0);
        assert(EpiSmmuQueryBankFault(c,1,&fsr,&far,&syn)==0 && fsr==0x400 && (fsr&EPI_SMMU_FSR_FAULT_MASK)==0);
        assert(EpiSmmuVerifyWddmBoot(c)==0);
        assert(EpiSmmuDisable(c)==0);

        // Stale faults on CB0_FSR, CB1_FSR, and sGFSR: clear all before enable completes.
        mmio[0x10058/4]=0x80000402; mmio[0x11058/4]=0x80000404; mmio[0x48/4]=0x80000002;
        mmio[0x10060/4]=0x08ACF000; mmio[0x10064/4]=0; mmio[0x10068/4]=0x5678;
        fsrWritesCb0=0; fsrWritesCb1=0; gfsrWrites=0;
        assert(EpiSmmuEnable(c,cc,gmu)==0);
        assert(fsrWritesCb0==1 && fsrWritesCb1==1 && gfsrWrites==1);
        assert(mmio[0x10058/4]==0x400 && mmio[0x11058/4]==0x400 && mmio[0x48/4]==0);
        assert(EpiSmmuQueryBankFault(c,0,&fsr,&far,&syn)==0 && fsr==0x400 && (fsr&EPI_SMMU_FSR_FAULT_MASK)==0);
        assert(EpiSmmuQueryBankFault(c,1,&fsr,&far,&syn)==0 && fsr==0x400 && (fsr&EPI_SMMU_FSR_FAULT_MASK)==0);
        ULONG gf[4]={0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF};
        assert(EpiSmmuQueryGlobalFault(c,gf)==0 && gf[0]==0);
        assert(EpiSmmuVerifyWddmBoot(c)==0);

        // Faults injected AFTER EpiSmmuEnable must still be faithfully reported with zero query writes.
        mmio[0x10058/4]=0x80000402; mmio[0x10060/4]=0x08ACF000; mmio[0x10064/4]=0; mmio[0x10068/4]=0x99;
        mmio[0x11058/4]=0x402;      mmio[0x11060/4]=0x01020000; mmio[0x11064/4]=0; mmio[0x11068/4]=0xAA;
        mmio[0x48/4]=0x2;
        before=mmioWrites;
        assert(EpiSmmuQueryFault(c,&fsr,&far,&syn)==0 && fsr==0x80000402 && far==0x08ACF000ULL && syn==0x99);
        assert(EpiSmmuQueryBankFault(c,1,&fsr,&far,&syn)==0 && fsr==0x402 && far==0x01020000ULL && syn==0xAA);
        assert(EpiSmmuQueryGlobalFault(c,gf)==0 && gf[0]==0x2);
        assert(EpiSmmuVerifyWddmBoot(c)==STATUS_IO_DEVICE_ERROR);
        assert(mmioWrites==before);
        assert(EpiSmmuDisable(c)==0);
        assert(EpiSmmuDestroy(c)==0 && allocations.size()==1);
    }
    MmFreeNonCachedMemory(g_EpiPrrPage,Page);
    g_EpiPrrPage=nullptr;
    assert(allocations.empty());
    std::puts("SMMU tests passed: descriptors, rollback, faults, TLB, restoration, W-2b split banks/TTBR1.");
}
