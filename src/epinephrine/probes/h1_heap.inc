// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// H-1 suballocates only the new, boot-mapped region; allocator metadata is CPU-owned pooled state.
#include "../epi_gpuheap.hxx"
struct GMU_H1_WORK { EPI_GPU_HEAP Heap; ULONG Completed,Submitted,B1Base[4],W2Extra; }; // W2Extra includes W-3 ring words
struct GMU_H1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG QChecks,QReason,CcuLive,RbCntlLive;
    ULONG RegionCount,HeapIova,HeapSize,HeapFlags,HeapPaLow,HeapPaHigh,HeapMapped,HeapZeroBad,HeapZeroFirst;
    ULONG LiveBytes,PeakBytes,HighWater,AllocCount,FreeCount,FailCount,ReuseCount,RetirePending,StaticOffset[6];
    ULONG IbOffsetFirst,IbOffsetLast,VbOffsetFirst,VbOffsetLast,DistinctIb;
    ULONG FramesDone,FailFrame,FailFence,FailRptr,FailWptr,MaxRptrSeen,PendingAtPublish,MaxInFlight,FenceBackwards,WptrWrites;
    ULONG WaitMaxUs,WaitTotalUs,ElapsedMs;
    ULONG TsAfter[3],StaticBad,StaticFirst,TailBad,TailFirst,RingBad,RingFirst,RingValue,RingExpected,OldTailBad,OldTailFirst;
    ULONG SqGood[2],SqBad,SqFirst,SqValue,SqExpected,TexelBad[2],SqZero,SqPad,SqBg;
    ULONG BgGood[2],BgBad,BgFirst,BgValue,OutsideChanged,OutsideFirst,OutsideOld,OutsideNew,Sample[20];
    ULONG CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAfter;
    ULONG RestoreMismatch,RestoreFirst,HoldMs,Checks,Prepared;
    NTSTATUS BackupStatus,HoldStatus,RestoreStatus;
    ULONG IbOffset[61],VbOffset[61]; // publication history also makes every final ring address decodable
};
static_assert(sizeof(GMU_H1_TRACE)==1124,"H-1 diagnostic ABI");
static const ULONG GmuH1Size[]={12,128,16,128,64,512},GmuH1Align[]={64,128,64,128,64,256};
static const ULONG GmuH1Offsets[]={0,0x80,0x40,0x100,0x180,0x200};
static VOID GmuH1TraceInit(GMU_H1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp);
    t->FramesDone=t->MaxRptrSeen=t->PendingAtPublish=t->MaxInFlight=t->FenceBackwards=t->WptrWrites=0;
    t->WaitMaxUs=t->WaitTotalUs=t->HoldMs=t->Checks=t->Prepared=0;
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
    t->BackupStatus=t->HoldStatus=t->RestoreStatus=STATUS_NOT_FOUND;
}
static BOOLEAN GmuH1Plan(GMU_TEST* S)
{
    if (S->Count>=EPI_GMU_MAX_REGIONS) { return FALSE; }
    for (ULONG i=0;i<S->Count;++i)
        if (0x70100000ULL<static_cast<ULONGLONG>(S->Regions[i].Iova)+S->Regions[i].Size && S->Regions[i].Iova<0x70140000ULL) { return FALSE; }
    return GmuAdd(S,0x70100000,0x40000,EPI_SMMU_READ|EPI_SMMU_WRITE);
}
static BOOLEAN GmuH1CanFollow(const GMU_Q1_TRACE* Q)
{
    return Q!=NULL && NT_SUCCESS(Q->Cp.Status) && Q->Cp.Reason==0 && Q->Checks==0x3F &&
        Q->Cp.Rptr==265 && Q->Cp.WptrAfter==265 && Q->Cp.ShadowAfter==265 && Q->DataAfter[2]==0xA2000078 &&
        Q->RestoreMismatch==0 && NT_SUCCESS(Q->RestoreStatus);
}
static ULONG GmuH1StaticWord(ULONG Object,ULONG Word)
{
    static const ULONG samp[]={0x00060920,0x00000060,0,0};
    static const ULONG tc[]={0x0C006880,0x00040009,0x20002000,0,0x70100200,0};
    if (Object==0) { return Word<3 ? 0xFFFFFFFFUL : 0; }
    if (Object==1) { return Word==1 ? 0x13000000UL : 0; }
    if (Object==2) { return Word<4 ? samp[Word] : 0; }
    if (Object==3) { return 0; }
    if (Object==4) { return Word<6 ? tc[Word] : 0; }
    return GmuQ1Resource(0x7E00+Word*4,0);
}
static ULONG GmuH1IbWord(ULONG Word,ULONG Vb)
{
    switch (Word)
    {
    case 12: case 20: return 0x70100080;
    case 23: case 26: return 0x70100100;
    case 30: case 33: return 0x70100040;
    case 37: case 40: return 0x70100180;
    case 59: return 0x70100000+Vb;
    case 88: return 0x70100000+Vb+384;
    case 74: return 0x70100000;
    case 103: return 0x70100004;
    default: return GmuQ1Ib[Word];
    }
}
static ULONG GmuH1RingWord(const GMU_H1_TRACE* G,ULONG Frame,ULONG Word)
{
    if (Word==1) { return 0x70100000+G->IbOffset[Frame]; }
    if (Word==6) { return 0x70100008; }
    if (Word==8) { return 0xA3000000UL|Frame; }
    return GmuQ1Packet[Word];
}
static VOID GmuH1Stats(GMU_H1_TRACE* G,const GMU_H1_WORK* W)
{
    G->LiveBytes=W->Heap.LiveBytes; G->PeakBytes=W->Heap.PeakBytes; G->HighWater=W->Heap.HighWater;
    G->AllocCount=W->Heap.AllocCount; G->FreeCount=W->Heap.FreeCount; G->FailCount=W->Heap.FailCount;
    G->ReuseCount=W->Heap.ReuseCount; G->RetirePending=W->Heap.RetirePending;
    G->DistinctIb=0;
    for (ULONG i=0;i<61;++i) if (G->IbOffset[i]!=0xFFFFFFFF)
    {
        BOOLEAN first=TRUE;
        for (ULONG j=0;j<i;++j) if (G->IbOffset[j]==G->IbOffset[i]) { first=FALSE; break; }
        if (first) { ++G->DistinctIb; }
        if (G->IbOffsetFirst==0xFFFFFFFF) { G->IbOffsetFirst=G->IbOffset[i]; }
        G->IbOffsetLast=G->IbOffset[i];
        if (G->VbOffset[i]!=0xFFFFFFFF)
        { if (G->VbOffsetFirst==0xFFFFFFFF) { G->VbOffsetFirst=G->VbOffset[i]; } G->VbOffsetLast=G->VbOffset[i]; }
    }
}
static BOOLEAN GmuH1Pointer(GMU_H1_TRACE* G,ULONG Value)
{
    if (Value>G->MaxRptrSeen) { G->MaxRptrSeen=Value; }
    if (Value>=4096) { G->Cp.Reason=18; return FALSE; }
    return TRUE;
}
static BOOLEAN GmuH1Pointers(GMU_H1_TRACE* G)
{
    const BOOLEAN native=GmuH1Pointer(G,G->Cp.Rptr),shadow=GmuH1Pointer(G,G->Cp.ShadowAfter);
    return native && shadow;
}
static NTSTATUS GmuH1Observe(GMU_H1_TRACE* G,GMU_H1_WORK* W,volatile ULONG* Ts)
{
    KeMemoryBarrier(); const ULONG raw=Ts[2];
    if (raw==0xFFFFFFFF)
    {
        if (W->Completed!=0xFFFFFFFF) { ++G->FenceBackwards; G->Cp.Reason=20; return STATUS_IO_DEVICE_ERROR; }
        return STATUS_SUCCESS; // Never call Reclaim with the uninitialized sentinel.
    }
    if ((raw&0xFF000000UL)!=0xA3000000UL || (raw&0xFFFFFFUL)>=W->Submitted)
    { G->Cp.Reason=13; return STATUS_IO_DEVICE_ERROR; }
    const ULONG completed=raw&0xFFFFFFUL;
    if (W->Completed!=0xFFFFFFFF && completed<W->Completed)
    { ++G->FenceBackwards; G->Cp.Reason=20; return STATUS_IO_DEVICE_ERROR; }
    W->Completed=completed; G->FramesDone=completed+1;
    if (!EpiGpuHeapReclaim(&W->Heap,completed)) { G->Cp.Reason=19; return STATUS_IO_DEVICE_ERROR; }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuH1Live(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_H1_TRACE* G,
                          volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow)
{
    GMU_G2_TRACE* C=&G->Cp;
    if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
    G->MaskAfter=READ_REGISTER_ULONG(Gpu+0x38);
    if (G->MaskAfter) { C->Reason=15; return STATUS_INVALID_DEVICE_STATE; }
    KeMemoryBarrier(); C->ShadowAfter=*Shadow; C->Rptr=READ_REGISTER_ULONG(Cp+6);
    if (!GmuH1Pointers(G)) { return STATUS_IO_DEVICE_ERROR; }
    C->WptrAfter=READ_REGISTER_ULONG(Cp+7); C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
    if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
    if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuH1Ahb(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_H1_TRACE* G,
                         volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,ULONG Target,ULONGLONG Begin)
{
    for (ULONG retry=0;;++retry)
    {
        NTSTATUS st=GmuH1Live(S,Cc,T,G,Cp,Gpu,Shadow); if (!NT_SUCCESS(st)) { return st; }
        if (retry) { WRITE_REGISTER_ULONG(Cp+7,Target); KeMemoryBarrier(); ++G->Cp.WptrWrites; }
        G->Cp.FenceStatus=READ_REGISTER_ULONG(GmuReg(S,0x23B13));
        if (!(G->Cp.FenceStatus&1)) { return STATUS_SUCCESS; }
        if (retry==200 || KeQueryInterruptTime()-Begin>=20000) { G->Cp.Reason=10; return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(10);
    }
}
static NTSTATUS GmuH1Wait(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_H1_TRACE* G,GMU_H1_WORK* W,
                          volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,volatile ULONG* Ts,
                          ULONG Target,BOOLEAN Final)
{
    const ULONGLONG begin=KeQueryInterruptTime(); NTSTATUS st=STATUS_SUCCESS;
    for (ULONG poll=0;;++poll)
    {
        G->Cp.Polls=poll;
        st=GmuH1Live(S,Cc,T,G,Cp,Gpu,Shadow); if (!NT_SUCCESS(st)) { break; }
        st=GmuH1Observe(G,W,Ts); if (!NT_SUCCESS(st)) { break; }
        if (KeQueryInterruptTime()-begin>=1000000) { G->Cp.Reason=16; st=STATUS_IO_TIMEOUT; break; }
        if (W->Completed!=0xFFFFFFFF && W->Completed>=Target)
        {
            if (!Final) { break; }
            G->Cp.RbbmStatus=READ_REGISTER_ULONG(Gpu+0x210); G->Cp.CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
            G->IbRemaining=READ_REGISTER_ULONG(Cp+0x12A);
            if (W->Completed==60 && G->Cp.Rptr==814 && G->Cp.WptrAfter==814 && G->Cp.ShadowAfter==814 &&
                !(G->Cp.RbbmStatus&~1UL) && !(G->Cp.CxBusy&(1UL<<23)) && G->IbRemaining==0) { break; }
        }
        KeStallExecutionProcessor(100);
    }
    const ULONG us=static_cast<ULONG>((KeQueryInterruptTime()-begin+9)/10);
    if (us>G->WaitMaxUs) { G->WaitMaxUs=us; } G->WaitTotalUs+=us;
    return st;
}
static NTSTATUS GmuH1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_H1_TRACE* G,GMU_H1_WORK* W,HANDLE Diag,const GMU_D1_TRACE* D)
{
    GMU_G2_TRACE* C=&G->Cp;
    RtlZeroMemory(W,sizeof(*W)); W->Completed=0xFFFFFFFF;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x2000); if (!NT_SUCCESS(st)) { return st; }
    if (G->QChecks!=0x3F || G->QReason!=0) { C->Reason=8; return STATUS_INVALID_DEVICE_STATE; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* heap=GmuFind(S,0x70100000,0x40000);
    G->RegionCount=S->Count;
    if (heap!=NULL)
    {
        G->HeapIova=heap->Iova; G->HeapSize=heap->Size; G->HeapFlags=heap->Flags; G->HeapMapped=heap->Mapped;
        G->HeapPaLow=static_cast<ULONG>(heap->Pa.QuadPart); G->HeapPaHigh=static_cast<ULONG>(heap->Pa.QuadPart>>32);
    }
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (heap==NULL || heap->External || heap->Va==NULL || !heap->Mapped || heap->Size!=0x40000 ||
        heap->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE) || S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x8000 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* words=static_cast<volatile ULONG*>(ring->Va);
    PVOID band=NULL; ULONG* backup=NULL;
    volatile ULONG* hw=static_cast<volatile ULONG*>(heap->Va);
    volatile ULONG* ts=hw;
    PVOID maps[3]={}; const ULONG offsets[]={0,0x2000,0x23000};
    for (ULONG i=0;i<3;++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+offsets[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; C->Reason=GX_REG_MAP_FAILED; break; }
    }
    if (NT_SUCCESS(st))
    {
        volatile ULONG* cp=static_cast<volatile ULONG*>(maps[1]);
        volatile ULONG* gpu=static_cast<volatile ULONG*>(maps[0]);
        volatile ULONG* ccu=static_cast<volatile ULONG*>(maps[2])+0x207;
        st=GmuG2Guard(S,Params,Cc,T,C,0x2001);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                C->ShadowAfter=C->ShadowBefore; C->WptrAfter=C->WptrBefore;
                if (!GmuH1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; }
                if (NT_SUCCESS(st)) { G->RbCntlLive=READ_REGISTER_ULONG(cp+2); }
                BOOLEAN previous=C->ShadowBefore==265 && C->WptrBefore==265 && C->Rptr==265;
                if (NT_SUCCESS(st)) { G->CcuLive=READ_REGISTER_ULONG(ccu); }
                if (G->RbCntlLive!=0x20B || G->CcuLive!=0x10000000) { previous=FALSE; }
                for (ULONG i=0;i<4096;++i) { if (words[i]!=GmuQ1Expected(i)) { previous=FALSE; } }
                if (!(D!=NULL && EpiGmuD1DisplayMatches(D->Disp))) { previous=FALSE; }
                GMU_REGION* ext=GmuFind(S,0x71000000,0x120000);
                if (ext==NULL || !ext->External || !ext->Mapped || ext->Pa.QuadPart!=0xE1462000 ||
                    ext->Size!=0x120000 || ext->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE)) { previous=FALSE; }
                G->HeapZeroBad=0;
                for (ULONG i=0;i<0x40000/4;++i) if (hw[i]!=0)
                    { ++G->HeapZeroBad; if (G->HeapZeroFirst==0xFFFFFFFF) { G->HeapZeroFirst=i*4; } }
                if (G->HeapZeroBad) { previous=FALSE; }
                if (NT_SUCCESS(st) && !previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
                if (NT_SUCCESS(st)) { G->Checks|=1; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x2002);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x2008);
            if (NT_SUCCESS(st))
            {
                backup=static_cast<ULONG*>(ExAllocatePool2(POOL_FLAG_NON_PAGED,0x124000,EPI_GMU_TAG));
                if (backup==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; }
                else
                {
                    PHYSICAL_ADDRESS pa; pa.QuadPart=0xE1462000;
                    band=MmMapIoSpaceEx(pa,0x120000,PAGE_READWRITE|PAGE_NOCACHE);
                    if (band==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; }
                    else
                    {
                        for (ULONG i=0;i<0x120000/4;++i) { backup[i]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i); }
                        for (ULONG i=0;i<0x4000/4;++i) { backup[0x120000/4+i]=words[0x4000/4+i]; }
                        KeMemoryBarrier();
                    }
                }
                G->BackupStatus=st;
                if (!NT_SUCCESS(st)) { C->Reason=GX_REG_MAP_FAILED; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x2003);
            if (NT_SUCCESS(st))
            {
                for (ULONG object=0;object<6;++object)
                {
                    G->StaticOffset[object]=EpiGpuHeapAlloc(&W->Heap,GmuH1Size[object],GmuH1Align[object]);
                    if (G->StaticOffset[object]==0xFFFFFFFF) { C->Reason=19; st=STATUS_INSUFFICIENT_RESOURCES; break; }
                    if (G->StaticOffset[object]!=GmuH1Offsets[object]) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; break; }
                }
                if (NT_SUCCESS(st))
                {
                    G->StaticBad=0;
                    for (ULONG object=0;object<6;++object) for (ULONG i=0;i<((GmuH1Size[object]+63)&~63UL)/4;++i)
                        { hw[G->StaticOffset[object]/4+i]=GmuH1StaticWord(object,i); }
                    KeMemoryBarrier(); G->Prepared=1;
                    for (ULONG object=0;object<6;++object) for (ULONG i=0;i<((GmuH1Size[object]+63)&~63UL)/4;++i)
                        if (hw[G->StaticOffset[object]/4+i]!=GmuH1StaticWord(object,i))
                        { ++G->StaticBad; if (G->StaticFirst==0xFFFFFFFF) { G->StaticFirst=G->StaticOffset[object]+i*4; } }
                    if (G->StaticBad) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                }
            }
        }
        ULONGLONG firstPublish=0;
        if (NT_SUCCESS(st))
        {
            for (ULONG frame=0;frame<61;++frame)
            {
                if ((frame%16)==0) { st=GmuG2Guard(S,Params,Cc,T,C,0x2040+frame/16); }
                if (NT_SUCCESS(st)) { st=GmuH1Live(S,Cc,T,G,cp,gpu,rptr); }
                if (NT_SUCCESS(st)) { st=GmuH1Observe(G,W,ts); }
                if (NT_SUCCESS(st))
                {
                    const ULONG inFlight=W->Completed==0xFFFFFFFF ? frame : frame-W->Completed;
                    if (inFlight>G->MaxInFlight) { G->MaxInFlight=inFlight; }
                    if (inFlight>2) { C->Reason=13; st=STATUS_INVALID_DEVICE_STATE; }
                }
                if (NT_SUCCESS(st))
                {
                    G->IbOffset[frame]=EpiGpuHeapAlloc(&W->Heap,428,64);
                    if (G->IbOffset[frame]!=0xFFFFFFFF) { G->VbOffset[frame]=EpiGpuHeapAlloc(&W->Heap,768,64); }
                    if (G->IbOffset[frame]==0xFFFFFFFF || G->VbOffset[frame]==0xFFFFFFFF)
                    { C->Reason=19; st=STATUS_INSUFFICIENT_RESOURCES; }
                    else if (frame==0 && (G->IbOffset[0]!=0x400 || G->VbOffset[0]!=0x5C0)) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                }
                if (NT_SUCCESS(st))
                {
                    volatile ULONG* vb=hw+G->VbOffset[frame]/4;
                    volatile ULONG* ib=hw+G->IbOffset[frame]/4;
                    // Every reused VB is fully initialized, not just its position fields.
                    for (ULONG pass=0;pass<2;++pass) for (ULONG i=0;i<96;++i)
                        { vb[pass*96+i]=GmuQ1VertexWord((2*frame)%120,pass!=0,i); }
                    for (ULONG i=0;i<107;++i) { ib[i]=GmuH1IbWord(i,G->VbOffset[frame]); }
                    KeMemoryBarrier();
                    for (ULONG pass=0;pass<2;++pass) for (ULONG i=0;i<96;++i)
                        if (vb[pass*96+i]!=GmuQ1VertexWord((2*frame)%120,pass!=0,i)) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                    for (ULONG i=0;i<107;++i) if (ib[i]!=GmuH1IbWord(i,G->VbOffset[frame])) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                }
                if (NT_SUCCESS(st))
                {
                    for (ULONG i=0;i<9;++i) { words[265+9*frame+i]=GmuH1RingWord(G,frame,i); }
                    KeMemoryBarrier();
                    for (ULONG i=0;i<9;++i) if (words[265+9*frame+i]!=GmuH1RingWord(G,frame,i)) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                }
                if (NT_SUCCESS(st))
                {
                    const ULONGLONG begin=KeQueryInterruptTime();
                    if (!C->Attempted) { firstPublish=begin; }
                    W->Submitted=frame+1; C->Attempted=1;
                    WRITE_REGISTER_ULONG(cp+7,265+9*(frame+1)); KeMemoryBarrier(); ++C->WptrWrites;
                    // Even a rejected/timeout fenced write may have reached CP: never free these speculatively.
                    if (!EpiGpuHeapRetire(&W->Heap,G->IbOffset[frame],428,frame) ||
                        !EpiGpuHeapRetire(&W->Heap,G->VbOffset[frame],768,frame)) { C->Reason=19; st=STATUS_IO_DEVICE_ERROR; }
                    if (NT_SUCCESS(st)) { st=GmuH1Ahb(S,Cc,T,G,cp,gpu,rptr,265+9*(frame+1),begin); }
                    if (NT_SUCCESS(st)) { st=GmuH1Observe(G,W,ts); }
                    if (NT_SUCCESS(st) && (W->Completed==0xFFFFFFFF || W->Completed<frame)) { ++G->PendingAtPublish; }
                    if (NT_SUCCESS(st) && frame>=1) { st=GmuH1Wait(S,Cc,T,G,W,cp,gpu,rptr,ts,frame-1,FALSE); }
                }
                if (NT_SUCCESS(st)) { st=GmuA1Pause(16); if (!NT_SUCCESS(st)) { C->Reason=17; } }
                if (!NT_SUCCESS(st)) { G->FailFrame=frame; G->FailFence=ts[2]; G->FailRptr=C->Rptr; G->FailWptr=C->WptrAfter; break; }
            }
            if (NT_SUCCESS(st))
            {
                st=GmuG2Guard(S,Params,Cc,T,C,0x2004);
                if (NT_SUCCESS(st)) { st=GmuH1Wait(S,Cc,T,G,W,cp,gpu,rptr,ts,60,TRUE); }
                if (!NT_SUCCESS(st)) { G->FailFrame=60; G->FailFence=ts[2]; G->FailRptr=C->Rptr; G->FailWptr=C->WptrAfter; }
            }
            G->WptrWrites=C->WptrWrites;
            if (C->Attempted) { G->ElapsedMs=static_cast<ULONG>((KeQueryInterruptTime()-firstPublish)/10000); }
        }
        volatile ULONG* diagRegs[]={cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,
                                   gpu+0x210,gpu+0x201,cp+0x128,cp+0x129,cp+0x12A,gpu+0x38};
        ULONG* diagValues[]={&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,&G->CpProtect,&G->CpStatus1,
                             &C->RbbmStatus,&C->IntStatus,&G->IbBaseLow,&G->IbBaseHigh,&G->IbRemaining,&G->MaskAfter};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            if (C->Reason==18) { break; }
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x2010+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
            if (i==0)
            {
                KeMemoryBarrier(); C->ShadowAfter=*rptr;
                if (!GmuH1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; break; }
            }
        }
        if (!NT_SUCCESS(st) && C->Reason!=18) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x2020);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        if (!GmuH1Pointer(G,C->ShadowAfter)) { st=STATUS_IO_DEVICE_ERROR; }
        for (ULONG i=0;i<3;++i) { G->TsAfter[i]=ts[i]; }
        GmuH1Stats(G,W);
        if (G->Prepared)
        {
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (G->FramesDone==61 && G->MaxInFlight<=2 && G->FenceBackwards==0 && G->TsAfter[2]==0xA300003C &&
                G->IbRemaining==0 && C->ShadowAfter==814 && C->Rptr==814 && C->WptrAfter==814 && !(C->IntStatus&errors) &&
                !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }
            if (G->FailCount==0 && G->AllocCount==128 && G->FreeCount==122 && G->LiveBytes==960 &&
                G->PeakBytes<=5120 && G->ReuseCount>=1 && G->RetirePending==0) { G->Checks|=4; }
            G->StaticBad=0; G->TailBad=0;
            for (ULONG object=1;object<6;++object) for (ULONG i=0;i<((GmuH1Size[object]+63)&~63UL)/4;++i)
                if (hw[G->StaticOffset[object]/4+i]!=GmuH1StaticWord(object,i))
                { ++G->StaticBad; if (G->StaticFirst==0xFFFFFFFF) { G->StaticFirst=G->StaticOffset[object]+i*4; } }
            for (ULONG off=W->Heap.HighWater;off<0x40000;off+=4) if (hw[off/4]!=0)
                { ++G->TailBad; if (G->TailFirst==0xFFFFFFFF) { G->TailFirst=off; } }
        }
        if (band!=NULL && NT_SUCCESS(G->BackupStatus))
        {
            G->RingBad=0; G->OldTailBad=0;
            for (ULONG i=0;i<4096;++i)
            {
                const ULONG frame=(i>=265 && i<814) ? (i-265)/9 : 61;
                const ULONG expected=frame<W->Submitted ? GmuH1RingWord(G,frame,(i-265)%9) : GmuQ1Expected(i),value=words[i];
                if (value!=expected)
                { ++G->RingBad; if (G->RingFirst==0xFFFFFFFF) { G->RingFirst=i; G->RingValue=value; G->RingExpected=expected; } }
            }
            for (ULONG off=0x4000;off<0x8000;off+=4)
            {
                const ULONG old=backup[0x120000/4+(off-0x4000)/4],value=words[off/4];
                if (old!=value)
                { ++G->OldTailBad; if (G->OldTailFirst==0xFFFFFFFF) { G->OldTailFirst=off; } }
            }
            if (G->Prepared && G->RingBad==0 && G->OldTailBad==0 && G->StaticBad==0 && G->TailBad==0 && G->TsAfter[0]==0xCAFE001B && G->TsAfter[1]==0xCAFE001C) { G->Checks|=8; }
            G->SqGood[0]=0; G->SqGood[1]=0; G->SqBad=0; G->SqZero=0; G->SqPad=0; G->SqBg=0;
            G->TexelBad[0]=0; G->TexelBad[1]=0; G->BgGood[0]=0; G->BgGood[1]=0; G->BgBad=0; G->OutsideChanged=0;
            for (ULONG i=0;i<0x120000/4;++i)
            {
                const ULONG offset=i*4,fb=0x462000+offset,y=fb/4320,x=(fb%4320)/4;
                const ULONG value=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i);
                if (x>=412 && x<668 && y>=1072 && y<1328)
                {
                    const ULONG v=(y-1072)/2;
                    if (x>=460 && x<620 && v>=24 && v<104)
                    {
                        const ULONG ti=(x-460)/20,tj=(v-24)/10,texel=tj*8+ti,expected=GmuT1Texel(ti,tj);
                        if (value==0 || value==0xFF000000) { ++G->SqZero; }
                        if (value==0xFF202020) { ++G->SqBg; }
                        if (value==0xFFFF00FF) { ++G->SqPad; }
                        if (value==expected) { if (y&1) { ++G->SqGood[1]; } else { ++G->SqGood[0]; } }
                        else
                        {
                            ++G->SqBad; G->TexelBad[texel/32]|=1UL<<(texel%32);
                            if (G->SqFirst==0xFFFFFFFF) { G->SqFirst=offset; G->SqValue=value; G->SqExpected=expected; }
                        }
                    }
                    else if (value==0xFF202020) { if (y&1) { ++G->BgGood[1]; } else { ++G->BgGood[0]; } }
                    else { ++G->BgBad; if (G->BgFirst==0xFFFFFFFF) { G->BgFirst=offset; G->BgValue=value; } }
                }
                else if (value!=backup[i])
                {
                    ++G->OutsideChanged;
                    if (G->OutsideFirst==0xFFFFFFFF) { G->OutsideFirst=offset; G->OutsideOld=backup[i]; G->OutsideNew=value; }
                }
            }
            const ULONG sample[][2]={{470,29},{610,29},{610,99},{470,99},{530,59},{550,74},{479,33},{480,34},{414,2},{665,125}};
            for (ULONG i=0;i<10;++i) for (ULONG parity=0;parity<2;++parity)
            { G->Sample[i*2+parity]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+((1072+sample[i][1]*2+parity)*4320+sample[i][0]*4-0x462000)/4); }
            if (G->SqGood[0]==12800 && G->SqGood[1]==12800 && G->BgGood[0]==19968 && G->BgGood[1]==19968 && G->OutsideChanged==0) { G->Checks|=16; }
        }
    }
    GmuH1Stats(G,W);
    ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
    C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
    if (NT_SUCCESS(C->FaultStatus))
    { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    if (band!=NULL && NT_SUCCESS(G->BackupStatus))
    {
        if (C->Attempted && NT_SUCCESS(st))
        {
            C->Status=st;
            NTSTATUS held=GmuStep(Params,0x2030);
            if (NT_SUCCESS(held)) { held=EpiSetValue(Diag,L"GpuGmuH1",REG_BINARY,G,sizeof(*G)); }
            if (NT_SUCCESS(held)) { held=ZwFlushKey(Diag); }
            if (NT_SUCCESS(held))
            {
                held=GmuA1Pause(2000);
                if (NT_SUCCESS(held)) { G->HoldMs=2000; }
            }
            G->HoldStatus=held;
            if (NT_SUCCESS(st) && !NT_SUCCESS(held)) { st=held; C->Reason=6; }
        }
        // Restoring display RAM is mandatory even when a breadcrumb or GX prerequisite failed.
        NTSTATUS restored=GmuStep(Params,0x2031);
        for (ULONG i=0;i<0x120000/4;++i) { WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i,backup[i]); }
        KeMemoryBarrier();
        const NTSTATUS verified=GmuStep(Params,0x2032);
        G->RestoreMismatch=0;
        for (ULONG i=0;i<0x120000/4;++i) if (READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i)!=backup[i])
        { ++G->RestoreMismatch; if (G->RestoreFirst==0xFFFFFFFF) { G->RestoreFirst=i*4; } }
        if (NT_SUCCESS(restored) && !NT_SUCCESS(verified)) { restored=verified; }
        if (G->RestoreMismatch==0) { G->Checks|=32; }
        else if (NT_SUCCESS(restored)) { restored=STATUS_IO_DEVICE_ERROR; }
        G->RestoreStatus=restored;
        if (NT_SUCCESS(st) && !NT_SUCCESS(restored)) { st=restored; C->Reason=13; }
    }
    GmuCleanupStep(Params,0x2033,&st,&C->Reason); // restore/verify finished
    if (band!=NULL) { MmUnmapIoSpace(band,0x120000); }
    GmuCleanupStep(Params,0x2034,&st,&C->Reason); // framebuffer unmapped
    if (backup!=NULL) { ExFreePoolWithTag(backup,EPI_GMU_TAG); }
    GmuCleanupStep(Params,0x2035,&st,&C->Reason); // backup freed
    if (NT_SUCCESS(st) && G->Checks!=0x3F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<3;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
