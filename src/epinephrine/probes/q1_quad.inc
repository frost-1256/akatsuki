// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// Q-1: immutable commands and A-1 bit-pattern coordinates; no floating point in the driver.
static const ULONG GmuQ1Ib[]={
    0x70460001,0x00000031,0x70268000,0x40BB0801,0x000000BF,0x48AB0402,0x00020300,0x00000001,
    0x40A98001,0x85400100,0x48A98207,0x00000000,0x70016880,0x00000000,0x00000000,0x00000000,
    0x00000000,0x00000000,0x70348003,0x00720000,0x70016880,0x00000000,0x48B30202,0x70016B00,
    0x00000000,0x40B18002,0x70016B00,0x00000000,0x70348003,0x00520000,0x70016AC0,0x00000000,
    0x40A9E002,0x70016AC0,0x00000000,0x70348003,0x00524000,0x70016E00,0x00000000,0x48A9E402,
    0x70016E00,0x00000000,0x40A9A701,0x00000001,0x40A99E02,0x00000001,0x23C40000,0x48A9A301,
    0x00000000,0x4080F002,0x0000019C,0x007F029B,0x48840A02,0x0000019C,0x007F029B,0x4880B002,
    0x0000019C,0x007F029B,0x40A01004,0x70017100,0x00000000,0x00000180,0x00000020,0x40882304,
    0x00000087,0x00000000,0x71008A00,0x00000000,0x70388003,0x00000084,0x00000001,0x0000000C,
    0x70460004,0x0000001D,0x700170B4,0x00000000,0xCAFE001B,0x70268000,0x4080F002,0x000001A4,
    0x007F02A3,0x48840A02,0x000001A4,0x007F02A3,0x4880B002,0x000001A4,0x007F02A3,0x40A01004,
    0x70017280,0x00000000,0x00000180,0x00000020,0x40882304,0x00000087,0x00000000,0x71009AC0,
    0x00000000,0x70388003,0x00000084,0x00000001,0x0000000C,0x70460004,0x0000001D,0x700170B8,
    0x00000000,0xCAFE001C,0x70268000,
};
static_assert(RTL_NUMBER_OF(GmuQ1Ib)==107,"Q-1 IB length");
static const ULONG GmuQ1Packet[]={0x70BF8003,0x70017C40,0,107,0x70460004,4,0x700170BC,0};
struct GMU_Q1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG MChecks,MReason,CcuLive,RbCntlLive,PlaceBad,PlaceFirst;
    ULONG IbBadCount,IbFirstBad,IbBadValue,DescBad;
    ULONG FramesDone,FailFrame,FailData47,FailRptr,FailWptr,MaxRptrSeen,WrapCount,StraddleFrame,StraddleRptr,WptrWrites;
    ULONG FenceMaxUs,FenceTotalUs,ElapsedMs;
    ULONG RingBad,RingFirst,RingValue,RingExpected,OutsideRingBad,OutsideRingFirst,OutsideRingOld,OutsideRingNew;
    ULONG SqGood[2],SqBad,SqFirst,SqValue,SqExpected,TexelBad[2],SqZero,SqPad,SqBg;
    ULONG BgGood[2],BgBad,BgFirst,BgValue,OutsideChanged,OutsideFirst,OutsideOld,OutsideNew,Sample[20];
    ULONG DataAfter[3],CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAfter,ScanCount,ScanFirst,ScanDwords;
    ULONG RestoreMismatch,RestoreFirst,HoldMs,Checks,Prepared;
    NTSTATUS BackupStatus,HoldStatus,RestoreStatus;
};
static_assert(sizeof(GMU_Q1_TRACE)==552,"Q-1 diagnostic ABI");
static VOID GmuQ1TraceInit(GMU_Q1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp);
    t->FramesDone=0; t->MaxRptrSeen=0; t->WrapCount=0; t->WptrWrites=0;
    t->FenceMaxUs=0; t->FenceTotalUs=0; t->HoldMs=0; t->Checks=0; t->Prepared=0;
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
    t->BackupStatus=t->HoldStatus=t->RestoreStatus=STATUS_NOT_FOUND;
}
static BOOLEAN GmuQ1CanFollow(const GMU_M1_TRACE* M)
{
    return M!=NULL && NT_SUCCESS(M->Cp.Status) && M->Cp.Reason==0 && M->Checks==0x3F &&
        M->Cp.Rptr==3272 && M->Cp.WptrAfter==3272 && M->Cp.ShadowAfter==3272 && M->Data42==0xCAFE001A &&
        M->CcuAfter==0x10000000 && M->RestoreMismatch==0 && NT_SUCCESS(M->RestoreStatus);
}
static ULONG GmuQ1VertexWord(ULONG Angle,BOOLEAN PassB,ULONG Index)
{
    static const ULONG order[]={0,1,2,0,2,3};
    const ULONG vertex=Index/8,component=Index%8,corner=order[vertex%6];
    if (component<2) { return GmuA1VertexWord(Angle,PassB,Index); }
    if (component==2 || component==6) { return 0; }
    if (component==3 || component==7) { return 0x3F800000; }
    if (vertex<6) { return component==4 ? 0x41080000 : 0x3F000000; }
    const BOOLEAN eight=component==4 ? (corner==1 || corner==2) : (corner>=2);
    return eight ? 0x41000000 : 0;
}
static ULONG GmuQ1Vertices(volatile ULONG* Words,ULONG Angle,BOOLEAN Initial)
{
    for (ULONG pass=0;pass<2;++pass)
    {
        volatile ULONG* vb=Words+(pass ? 0x7280 : 0x7100)/4;
        for (ULONG i=Initial ? 0 : 48;i<96;++i)
            if (Initial || i%8<2) { vb[i]=GmuQ1VertexWord(Angle,pass!=0,i); }
    }
    KeMemoryBarrier(); ULONG bad=0;
    for (ULONG pass=0;pass<2;++pass) for (ULONG i=0;i<96;++i)
        if (Words[(pass ? 0x7280 : 0x7100)/4+i]!=GmuQ1VertexWord(Angle,pass!=0,i)) { ++bad; }
    return bad;
}
static ULONG GmuQ1Resource(ULONG Offset,ULONG Old)
{
    static const ULONG tc[]={0x0C006880,0x00040009,0x20002000,0,0x70017E00,0};
    if (Offset>=0x6E00 && Offset<0x6E40) { const ULONG i=(Offset-0x6E00)/4; return i<6 ? tc[i] : 0; }
    if (Offset>=0x7E00 && Offset<0x8000)
    {
        const ULONG i=(Offset-0x7E00)/4,x=i%16,y=i/16;
        return x<8 ? GmuT1Texel(x,y) : (x==8 ? 0xFF202020UL : 0xFFFF00FFUL);
    }
    if (Offset>=0x7C40 && Offset<0x7DEC) { return GmuQ1Ib[(Offset-0x7C40)/4]; }
    if (Offset>=0x7100 && Offset<0x7400)
    { return GmuQ1VertexWord(0,Offset>=0x7280,((Offset-0x7100)/4)%96); }
    if (Offset==0x70B4) { return 0xCAFE001B; }
    if (Offset==0x70B8) { return 0xCAFE001C; }
    if (Offset==0x70BC) { return 0xA2000078; }
    return Old;
}
static ULONG GmuQ1Word(ULONG Frame,ULONG Word)
{
    return Word<8 ? GmuQ1Packet[Word] : (0xA2000000UL|Frame);
}
static ULONG GmuQ1Expected(ULONG Position)
{
    const ULONG absolute=Position<265 ? Position+4096 : Position;
    if (absolute>=3272 && absolute<4361) { return GmuQ1Word((absolute-3272)/9,(absolute-3272)%9); }
    return Position>=3095 && Position<3272 ? GmuM1Packet[Position-3095] : GmuW1Expected(Position);
}
static BOOLEAN GmuQ1Pointer(GMU_Q1_TRACE* G,ULONG Value)
{
    if (Value>G->MaxRptrSeen) { G->MaxRptrSeen=Value; }
    if (Value>=4096) { G->Cp.Reason=18; return FALSE; }
    return TRUE;
}
static BOOLEAN GmuQ1Pointers(GMU_Q1_TRACE* G)
{
    const BOOLEAN native=GmuQ1Pointer(G,G->Cp.Rptr),shadow=GmuQ1Pointer(G,G->Cp.ShadowAfter);
    return native && shadow;
}
static NTSTATUS GmuQ1Wait(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_Q1_TRACE* G,
                         volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,volatile ULONG* Data,
                         ULONG Frame,ULONGLONG Begin)
{
    GMU_G2_TRACE* C=&G->Cp;
    const ULONG target=(3272+9*(Frame+1))%4096;
    // Check RPTR before every AHB retry too; do not hide a size mismatch inside the 2-ms retry loop.
    for (ULONG retry=0;;++retry)
    {
        if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
        G->MaskAfter=READ_REGISTER_ULONG(Gpu+0x38);
        if (G->MaskAfter) { C->Reason=15; return STATUS_INVALID_DEVICE_STATE; }
        KeMemoryBarrier(); C->ShadowAfter=*Shadow; C->Rptr=READ_REGISTER_ULONG(Cp+6);
        if (!GmuQ1Pointers(G)) { return STATUS_IO_DEVICE_ERROR; }
        C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        if (retry) { WRITE_REGISTER_ULONG(Cp+7,target); KeMemoryBarrier(); ++C->WptrWrites; }
        C->FenceStatus=READ_REGISTER_ULONG(GmuReg(S,0x23B13));
        if (!(C->FenceStatus&1)) { break; }
        if (retry==200 || KeQueryInterruptTime()-Begin>=20000) { C->Reason=10; return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(10);
    }
    for (ULONG poll=0;;++poll)
    {
        C->Polls=poll;
        if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
        G->MaskAfter=READ_REGISTER_ULONG(Gpu+0x38);
        if (G->MaskAfter) { C->Reason=15; return STATUS_INVALID_DEVICE_STATE; }
        KeMemoryBarrier(); C->ShadowAfter=*Shadow; C->Rptr=READ_REGISTER_ULONG(Cp+6);
        if (!GmuQ1Pointers(G)) { return STATUS_IO_DEVICE_ERROR; }
        C->WptrAfter=READ_REGISTER_ULONG(Cp+7); C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
        C->RbbmStatus=READ_REGISTER_ULONG(Gpu+0x210); C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        G->IbRemaining=READ_REGISTER_ULONG(Cp+0x12A);
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        if (KeQueryInterruptTime()-Begin>=1000000) { C->Reason=16; return STATUS_IO_TIMEOUT; }
        const BOOLEAN idle=Frame!=120 || (!(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23)) && G->IbRemaining==0);
        if (Data[47]==(0xA2000000UL|Frame) && C->Rptr==target && C->WptrAfter==target && C->ShadowAfter==target && idle)
        { return STATUS_SUCCESS; }
        KeStallExecutionProcessor(100);
    }
}
static NTSTATUS GmuQ1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_Q1_TRACE* G,HANDLE Diag,const GMU_D1_TRACE* D)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1F00); if (!NT_SUCCESS(st)) { return st; }
    if (G->MChecks!=0x3F || G->MReason!=0) { C->Reason=8; return STATUS_INVALID_DEVICE_STATE; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x8000 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* words=static_cast<volatile ULONG*>(ring->Va);
    PVOID band=NULL; ULONG* backup=NULL;
    volatile ULONG* data=words+0x7000/4;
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1F01);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                C->ShadowAfter=C->ShadowBefore; C->WptrAfter=C->WptrBefore;
                if (!GmuQ1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; }
                if (NT_SUCCESS(st)) { G->RbCntlLive=READ_REGISTER_ULONG(cp+2); }
                BOOLEAN previous=C->ShadowBefore==3272 && C->WptrBefore==3272 && C->Rptr==3272;
                if (NT_SUCCESS(st)) { G->CcuLive=READ_REGISTER_ULONG(ccu); }
                if (G->RbCntlLive!=0x20B || G->CcuLive!=0x10000000 || data[42]!=0xCAFE001A) { previous=FALSE; }
                for (ULONG i=0;i<4096;++i) { if (words[i]!=(i>=3095 && i<3272 ? GmuM1Packet[i-3095] : GmuW1Expected(i))) { previous=FALSE; } }
                for (ULONG i=0;i<107;++i) { if (words[0x6400/4+i]!=GmuT1Ib[i]) { previous=FALSE; } }
                for (ULONG off=0x6880;off<0x6E00;off+=4)
                    { if (words[off/4]!=GmuT1Word(off)) { previous=FALSE; } }
                if (!(D!=NULL && EpiGmuD1DisplayMatches(D->Disp))) { previous=FALSE; }
                GMU_REGION* ext=GmuFind(S,0x71000000,0x120000);
                if (ext==NULL || !ext->External || !ext->Mapped || ext->Pa.QuadPart!=0xE1462000 ||
                    ext->Size!=0x120000 || ext->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE)) { previous=FALSE; }
                G->PlaceBad=0;
                const ULONG places[][2]={{0x6E00,0x6E40},{0x70B4,0x70C0},{0x7100,0x7400},{0x7C40,0x8000}};
                for (ULONG j=0;j<RTL_NUMBER_OF(places);++j) for (ULONG off=places[j][0];off<places[j][1];off+=4)
                    if (words[off/4]!=0) { ++G->PlaceBad; if (G->PlaceFirst==0xFFFFFFFF) { G->PlaceFirst=off; } }
                if (G->PlaceBad) { previous=FALSE; }
                if (NT_SUCCESS(st) && !previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
                if (NT_SUCCESS(st)) { G->Checks|=1; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1F02);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1F08);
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
            st=GmuG2Guard(S,Params,Cc,T,C,0x1F03);
            if (NT_SUCCESS(st))
            {
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x7C40,GmuQ1Ib,sizeof(GmuQ1Ib));
                for (ULONG off=0x6E00;off<0x6E40;off+=4) { words[off/4]=GmuQ1Resource(off,0); }
                for (ULONG off=0x7E00;off<0x8000;off+=4) { words[off/4]=GmuQ1Resource(off,0); }
                for (ULONG i=45;i<=47;++i) { data[i]=0xFFFFFFFF; }
                G->DescBad=GmuQ1Vertices(words,0,TRUE); G->Prepared=1; G->IbBadCount=0;
                for (ULONG i=0;i<107;++i)
                {
                    const ULONG value=words[0x7C40/4+i];
                    if (value!=GmuQ1Ib[i])
                    { ++G->IbBadCount; if (G->IbFirstBad==0xFFFFFFFF) { G->IbFirstBad=i; G->IbBadValue=value; } }
                }
                for (ULONG off=0x6E00;off<0x6E40;off+=4) { if (words[off/4]!=GmuQ1Resource(off,0)) { ++G->DescBad; } }
                for (ULONG off=0x7E00;off<0x8000;off+=4) { if (words[off/4]!=GmuQ1Resource(off,0)) { ++G->DescBad; } }
                for (ULONG i=45;i<=47;++i) { if (data[i]!=0xFFFFFFFF) { ++G->DescBad; } }
                if (G->IbBadCount || G->DescBad) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
            }
        }
        if (NT_SUCCESS(st))
        {
            ULONGLONG firstPublish=0;
            for (ULONG frame=0;frame<121;++frame)
            {
                if ((frame%16)==0) { st=GmuG2Guard(S,Params,Cc,T,C,0x1F40+frame/16); }
                else if (!GmuG2Live(S,Cc,T,C)) { st=STATUS_INVALID_DEVICE_STATE; }
                if (NT_SUCCESS(st))
                {
                    G->MaskAfter=READ_REGISTER_ULONG(gpu+0x38);
                    if (G->MaskAfter) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                }
                if (NT_SUCCESS(st))
                {
                    KeMemoryBarrier(); C->ShadowAfter=*rptr; C->Rptr=READ_REGISTER_ULONG(cp+6);
                    if (!GmuQ1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; }
                    if (NT_SUCCESS(st))
                    {
                        C->IntStatus=READ_REGISTER_ULONG(gpu+0x201);
                        if (C->IntStatus&(1UL<<23)) { C->Reason=11; st=STATUS_IO_DEVICE_ERROR; }
                        else if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; st=STATUS_IO_DEVICE_ERROR; }
                    }
                }
                if (NT_SUCCESS(st) && frame>0)
                {
                    // The preceding unique fence completed before changing x/v; s/t and the background stay fixed.
                    const ULONG bad=GmuQ1Vertices(words,frame%120,FALSE); G->DescBad+=bad;
                    if (bad) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                }
                const ULONG absolute=3272+9*frame,target=(absolute+9)%4096;
                if (NT_SUCCESS(st))
                {
                    KeMemoryBarrier();
                    for (ULONG j=0;j<9;++j) { words[(absolute+j)%4096]=GmuQ1Word(frame,j); }
                    KeMemoryBarrier();
                    for (ULONG j=0;j<9;++j) if (words[(absolute+j)%4096]!=GmuQ1Word(frame,j)) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                }
                if (NT_SUCCESS(st))
                {
                    const ULONGLONG begin=KeQueryInterruptTime();
                    if (!C->Attempted) { firstPublish=begin; }
                    C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,target); KeMemoryBarrier(); ++C->WptrWrites;
                    st=GmuQ1Wait(S,Cc,T,G,cp,gpu,rptr,data,frame,begin);
                    const ULONGLONG end=KeQueryInterruptTime();
                    const ULONG us=static_cast<ULONG>((end-begin+9)/10);
                    if (us>G->FenceMaxUs) { G->FenceMaxUs=us; } G->FenceTotalUs+=us;
                    G->ElapsedMs=static_cast<ULONG>((end-firstPublish)/10000);
                    if (NT_SUCCESS(st))
                    {
                        ++G->FramesDone; G->WrapCount+=(absolute+9)/4096-absolute/4096;
                        if (absolute%4096+9>4096) { G->StraddleFrame=frame; G->StraddleRptr=C->Rptr; }
                    }
                }
                if (NT_SUCCESS(st)) { st=GmuA1Pause(16); if (!NT_SUCCESS(st)) { C->Reason=17; } }
                if (!NT_SUCCESS(st)) { G->FailFrame=frame; G->FailData47=data[47]; G->FailRptr=C->Rptr; G->FailWptr=C->WptrAfter; break; }
            }
            G->WptrWrites=C->WptrWrites;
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
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1F10+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
            if (i==0)
            {
                KeMemoryBarrier(); C->ShadowAfter=*rptr;
                if (!GmuQ1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; break; }
            }
        }
        if (!NT_SUCCESS(st) && C->Reason!=18) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1F20);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        if (!GmuQ1Pointer(G,C->ShadowAfter)) { st=STATUS_IO_DEVICE_ERROR; }
        for (ULONG i=0;i<3;++i) { G->DataAfter[i]=data[45+i]; }
        if (G->Prepared)
        {
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (G->FramesDone==121 && G->WrapCount==1 && G->StraddleFrame==91 && G->StraddleRptr==4 &&
                G->DataAfter[2]==0xA2000078 && G->IbRemaining==0 && C->ShadowAfter==265 && C->Rptr==265 && C->WptrAfter==265 &&
                !(C->IntStatus&errors) && !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }
        }
        if (band!=NULL && NT_SUCCESS(G->BackupStatus))
        {
            G->RingBad=0; G->OutsideRingBad=0;
            for (ULONG i=0;i<4096;++i)
            {
                const ULONG expected=GmuQ1Expected(i),value=words[i];
                if (value!=expected)
                { ++G->RingBad; if (G->RingFirst==0xFFFFFFFF) { G->RingFirst=i; G->RingValue=value; G->RingExpected=expected; } }
            }
            for (ULONG off=0x4000;off<0x8000;off+=4)
            {
                const ULONG old=GmuQ1Resource(off,backup[0x120000/4+(off-0x4000)/4]),value=words[off/4];
                if (old!=value)
                { ++G->OutsideRingBad; if (G->OutsideRingFirst==0xFFFFFFFF) { G->OutsideRingFirst=off; G->OutsideRingOld=old; G->OutsideRingNew=value; } }
            }
            if (G->RingBad==0 && G->OutsideRingBad==0 && G->DataAfter[0]==0xCAFE001B && G->DataAfter[1]==0xCAFE001C) { G->Checks|=4; }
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
            if (G->SqGood[0]==12800 && G->SqGood[1]==12800) { G->Checks|=8; }
            if (G->BgGood[0]==19968 && G->BgGood[1]==19968 && G->OutsideChanged==0) { G->Checks|=16; }
        }
    }
    KeMemoryBarrier(); G->ScanCount=0; G->ScanDwords=0;
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if ((off>=0x6E00 && off<0x6E40) || (off>=0x70B4 && off<0x70C0) || (off>=0x7100 && off<0x7400) || (off>=0x7C40 && off<0x8000) || (off>=0x5B80 && off<0x5EC0) || (off>=0x7078 && off<0x70B4) || (off>=0x7840 && off<0x7B40) || off<0x4000 || (off>=0x5600 && off<0x5B80) || (off>=0x6400 && off<0x6800) || (off>=0x6880 && off<0x6E00) || (off>=0x5100 && off<0x52CC) || (off>=0x5400 && off<0x5560) || (off>=0x4500 && off<0x4620) || (off>=0x4A00 && off<0x4AC0) || (off>=0x4000 && off<0x44E8) || (off>=0x4800 && off<0x4920) ||
            (off>=0x4C00 && off<0x5040) || (off>=0x6000 && off<0x6240) || (off>=0x6300 && off<0x6400) ||
            (off>=0x6800 && off<0x6880) || (off>=0x7000 && off<0x7078) ||
            (off>=0x7400 && off<0x7840) || (off>=0x7C00 && off<0x7C40)) { continue; }
        ++G->ScanDwords;
        const ULONG value=words[off/4];
        if ((value&0xFF000000UL)==0xFF000000UL && value!=0xFFFFFFFF) { ++G->ScanCount; if (G->ScanFirst==0xFFFFFFFF) { G->ScanFirst=off; } }
    }
    ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
    C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
    if (NT_SUCCESS(C->FaultStatus))
    { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    if (band!=NULL && NT_SUCCESS(G->BackupStatus))
    {
        if (C->Attempted && NT_SUCCESS(st))
        {
            C->Status=st;
            NTSTATUS held=GmuStep(Params,0x1F30);
            if (NT_SUCCESS(held)) { held=EpiSetValue(Diag,L"GpuGmuQ1",REG_BINARY,G,sizeof(*G)); }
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
        NTSTATUS restored=GmuStep(Params,0x1F31);
        for (ULONG i=0;i<0x120000/4;++i) { WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i,backup[i]); }
        KeMemoryBarrier();
        const NTSTATUS verified=GmuStep(Params,0x1F32);
        G->RestoreMismatch=0;
        for (ULONG i=0;i<0x120000/4;++i) if (READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i)!=backup[i])
        { ++G->RestoreMismatch; if (G->RestoreFirst==0xFFFFFFFF) { G->RestoreFirst=i*4; } }
        if (NT_SUCCESS(restored) && !NT_SUCCESS(verified)) { restored=verified; }
        if (G->RestoreMismatch==0) { G->Checks|=32; }
        else if (NT_SUCCESS(restored)) { restored=STATUS_IO_DEVICE_ERROR; }
        G->RestoreStatus=restored;
        if (NT_SUCCESS(st) && !NT_SUCCESS(restored)) { st=restored; C->Reason=13; }
    }
    GmuCleanupStep(Params,0x1F33,&st,&C->Reason); // restore/verify finished
    if (band!=NULL) { MmUnmapIoSpace(band,0x120000); }
    GmuCleanupStep(Params,0x1F34,&st,&C->Reason); // framebuffer unmapped
    if (backup!=NULL) { ExFreePoolWithTag(backup,EPI_GMU_TAG); }
    GmuCleanupStep(Params,0x1F35,&st,&C->Reason); // backup freed
    if (NT_SUCCESS(st) && G->Checks!=0x3F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<3;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
