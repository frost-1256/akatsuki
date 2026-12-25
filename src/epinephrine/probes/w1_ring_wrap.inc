// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_W1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG TChecks,TReason,RbCntlG1,RbCntlLive;
    ULONG PubsDone,PacketsDone,FailPub,FailPacket,FailData29,FailRptr,FailWptr,MaxRptrSeen;
    ULONG WrapCount,ZeroWptrPub,ZeroSeenRptr,StraddlePub,WaitMaxUs,WaitTotalUs,ElapsedMs;
    ULONG RingBad,RingFirst,RingValue,RingExpected,OutsideRingBad,OutsideRingFirst,OutsideRingOld,OutsideRingNew;
    ULONG SqGoodEven,SqGoodOdd,SqBad,SqFirst,SqValue,SqExpected,MaxErr[3],TexelBad[2],SqZero,SqPad;
    ULONG BoxGoodEven,BoxGoodOdd,BoxBad,BoxFirst,BoxValue,BoxOld,OutsideChanged,OutsideFirst,OutsideOld,OutsideNew,Sample[20];
    ULONG DataAfter[4],CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAfter,ScanCount,ScanFirst,ScanDwords;
    ULONG RestoreMismatch,RestoreFirst,HoldMs,Checks,Prepared;
    NTSTATUS BackupStatus,HoldStatus,RestoreStatus;
};
static_assert(sizeof(GMU_W1_TRACE)==552,"W-1 diagnostic ABI");
static const ULONG GmuW1Size=4096,GmuW1Packets=1000,GmuW1Pubs=650,GmuW1End=3095;
static_assert((2287+9*GmuW1Packets)%GmuW1Size==GmuW1End,"W-1 final write pointer");
static const ULONG GmuW1Packet[]={0x70BF8003,0x70016400,0,107,0x70460004,4,0x70017074,0};
static ULONG GmuW1Word(ULONG Packet,ULONG Word)
{
    return Word<8 ? GmuW1Packet[Word] : (0xB1000000UL|Packet);
}
static ULONG GmuW1Expected(ULONG Position)
{
    // Last absolute write <= 11286 congruent to Position modulo 4096.
    const ULONG absolute=Position+((2287+9*GmuW1Packets-1-Position)/GmuW1Size)*GmuW1Size;
    const ULONG relative=absolute-2287;
    return GmuW1Word(relative/9,relative%9);
}
static VOID GmuW1TraceInit(GMU_W1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp);
    t->PubsDone=0; t->PacketsDone=0; t->MaxRptrSeen=0; t->WrapCount=0; t->WaitMaxUs=0; t->WaitTotalUs=0;
    t->HoldMs=0; t->Checks=0; t->Prepared=0; t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
    t->BackupStatus=t->HoldStatus=t->RestoreStatus=STATUS_NOT_FOUND;
}
static BOOLEAN GmuW1CanFollow(const GMU_T1_TRACE* T)
{
    return T!=NULL && NT_SUCCESS(T->Cp.Status) && T->Cp.Reason==0 && T->Checks==0x3F && T->Cp.WptrAfter==2287 &&
        T->DataAfter[0]==0xCAFE0017 && T->DataAfter[1]==0xCAFE0018 && T->DataAfter[2]==0xCAFE0019 &&
        T->RestoreMismatch==0 && NT_SUCCESS(T->RestoreStatus);
}
static BOOLEAN GmuW1Pointer(GMU_W1_TRACE* G,ULONG Value)
{
    if (Value>G->MaxRptrSeen) { G->MaxRptrSeen=Value; }
    if (Value>=GmuW1Size) { G->Cp.Reason=18; return FALSE; }
    return TRUE;
}
static BOOLEAN GmuW1Pointers(GMU_W1_TRACE* G)
{
    return GmuW1Pointer(G,G->Cp.Rptr) && GmuW1Pointer(G,G->Cp.ShadowAfter);
}
static NTSTATUS GmuW1Wait(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_W1_TRACE* G,
                         volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,volatile ULONG* Data,
                         ULONG Target,ULONG Last,BOOLEAN Final,ULONGLONG Begin)
{
    GMU_G2_TRACE* C=&G->Cp;
    // Check RPTR before every AHB retry too; do not hide a size mismatch inside the 2-ms retry loop.
    for (ULONG retry=0;;++retry)
    {
        if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
        G->MaskAfter=READ_REGISTER_ULONG(Gpu+0x38);
        if (G->MaskAfter) { C->Reason=15; return STATUS_INVALID_DEVICE_STATE; }
        KeMemoryBarrier(); C->ShadowAfter=*Shadow; C->Rptr=READ_REGISTER_ULONG(Cp+6);
        if (!GmuW1Pointers(G)) { return STATUS_IO_DEVICE_ERROR; }
        C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        if (retry) { WRITE_REGISTER_ULONG(Cp+7,Target); KeMemoryBarrier(); ++C->WptrWrites; }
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
        if (!GmuW1Pointers(G)) { return STATUS_IO_DEVICE_ERROR; }
        C->WptrAfter=READ_REGISTER_ULONG(Cp+7); C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
        C->RbbmStatus=READ_REGISTER_ULONG(Gpu+0x210); C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        G->IbRemaining=READ_REGISTER_ULONG(Cp+0x12A);
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        if (KeQueryInterruptTime()-Begin>=1000000) { C->Reason=16; return STATUS_IO_TIMEOUT; }
        const BOOLEAN idle=!Final || (!(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23)) && G->IbRemaining==0);
        if (Data[29]==(0xB1000000UL|Last) && C->Rptr==Target && C->WptrAfter==Target && C->ShadowAfter==Target && idle)
        { return STATUS_SUCCESS; }
        KeStallExecutionProcessor(100);
    }
}
static NTSTATUS GmuW1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_W1_TRACE* G,HANDLE Diag,const GMU_D1_TRACE* D)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1D00); if (!NT_SUCCESS(st)) { return st; }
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
    PVOID maps[2]={}; const ULONG offsets[]={0,0x2000};
    for (ULONG i=0;i<2;++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+offsets[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; C->Reason=GX_REG_MAP_FAILED; break; }
    }
    if (NT_SUCCESS(st))
    {
        volatile ULONG* cp=static_cast<volatile ULONG*>(maps[1]);
        volatile ULONG* gpu=static_cast<volatile ULONG*>(maps[0]);
        st=GmuG2Guard(S,Params,Cc,T,C,0x1D01);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                C->ShadowAfter=C->ShadowBefore; C->WptrAfter=C->WptrBefore;
                if (!GmuW1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; }
                if (NT_SUCCESS(st)) { G->RbCntlLive=READ_REGISTER_ULONG(cp+2); }
                BOOLEAN previous=C->ShadowBefore==2287 && C->WptrBefore==2287 && C->Rptr==2287;
                const ULONG meInit[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
                for (ULONG i=0;i<9;++i)
                { if (words[i]!=meInit[i] || words[30+i]!=GmuG4Packet[i] || words[39+i]!=GmuG5Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<11;++i) { if (words[9+i]!=GmuG3Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<5;++i)
                { if (words[20+i]!=GmuG3bPacket[i] || words[25+i]!=GmuG3cPacket[i]) { previous=FALSE; } }
                for (ULONG i=0;i<13;++i) { if (words[48+i]!=GmuG5bPacket[i]) { previous=FALSE; } }
                for (ULONG i=0;i<12;++i) { if (words[61+i]!=GmuZ1Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<6;++i) { if (words[0x6000/4+i]!=GmuG4Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<36;++i) { if (words[0x6100/4+i]!=GmuG5Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<10;++i) { if (words[0x6200/4+i]!=GmuG5bIb[i]) { previous=FALSE; } }
                for (ULONG i=0;i<9;++i) { if (words[73+i]!=GmuS1Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<53;++i) { if (words[0x6300/4+i]!=GmuS1Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<32;++i) { if (words[0x6800/4+i]!=GmuS1Shader[i]) { previous=FALSE; } }
                const ULONG expected[]={0xCAFE0002,0xFFFFFFFF,0xCAFE0001,0xFFFFFFFF,0xCAFE0003,0xFFFFFFFF,
                    0xCAFE0004,0xFFFFFFFF,0xCAFE0006,0xCAFE0007,0xCAFE0008,0xCAFE0009,0xCAFE000A,0xCAFE000B,0xCAFE000C};
                for (ULONG i=0;i<15;++i) { if (data[i]!=expected[i]) { previous=FALSE; } }
                if (words[0x7C00/4]!=0xC0DE5EED) { previous=FALSE; }
                for (ULONG i=1;i<16;++i) { if (words[0x7C00/4+i]!=0xFFFFFFFF) { previous=FALSE; } }
                if (!(D!=NULL && EpiGmuD1DisplayMatches(D->Disp))) { previous=FALSE; }
                GMU_REGION* ext=GmuFind(S,0x71000000,0x120000);
                if (ext==NULL || !ext->External || !ext->Mapped || ext->Pa.QuadPart!=0xE1462000 ||
                    ext->Size!=0x120000 || ext->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE)) { previous=FALSE; }
                if (data[15]!=0xCAFE000D || data[16]!=0xCAFE000E) { previous=FALSE; }
                for (ULONG i=0;i<9;++i) { if (words[82+i]!=GmuR1Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<314;++i) { if (words[0x4000/4+i]!=GmuR1Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<32;++i)
                { if (words[0x4800/4+i]!=GmuR1Vs[i] || words[0x4880/4+i]!=GmuR1Fs[i]) { previous=FALSE; } }
                for (ULONG i=0;i<8;++i) { if (words[0x4900/4+i]!=GmuR1Vertices[i]) { previous=FALSE; } }
                for (ULONG i=0;i<256;++i)
                {
                    const BOOLEAN inside=i%16>=4 && i%16<12 && i/16>=4 && i/16<12;
                    if (words[0x4C00/4+i]!=(inside ? 0x000033FFUL : 0xFFFFFFFFUL)) { previous=FALSE; }
                }
                if (data[17]!=0xCAFE000F || data[18]!=0xCAFE0010 || data[19]!=0xCAFE0011) { previous=FALSE; }
                for (ULONG i=0;i<9;++i) { if (words[91+i]!=GmuD1Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<72;++i) { if (words[0x4500/4+i]!=GmuD1Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<32;++i) { if (words[0x4A00/4+i]!=GmuD1Fs[i]) { previous=FALSE; } }
                for (ULONG i=0;i<8;++i)
                { if (words[0x4A80/4+i]!=GmuD1VertA[i] || words[0x4AA0/4+i]!=GmuD1VertB[i]) { previous=FALSE; } }
                if (data[20]!=0xCAFE0012 || data[21]!=0xCAFE0013 || data[22]!=0xCAFE0014 ||
                    data[23]!=0xCAFE0015 || data[24]!=0xCAFE0016 || data[25]!=0xA10000F0) { previous=FALSE; }
                for (ULONG i=0;i<9;++i) { if (words[100+i]!=GmuV1Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<115;++i) { if (words[0x5100/4+i]!=GmuV1Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<32;++i) { if (words[0x5400/4+i]!=GmuV1Fs[i]) { previous=FALSE; } }
                for (ULONG i=0;i<24;++i)
                { if (words[0x5480/4+i]!=GmuV1VertA[i] || words[0x5500/4+i]!=GmuV1VertB[i]) { previous=FALSE; } }
                for (ULONG f=0;f<GmuA1Frames;++f) for (ULONG i=0;i<9;++i)
                { if (words[109+9*f+i]!=(i<8 ? GmuA1Packet[i] : (0xA1000000UL|f))) { previous=FALSE; } }
                for (ULONG i=0;i<61;++i) { if (words[0x5600/4+i]!=GmuA1Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<96;++i)
                { if (words[0x5800/4+i]!=GmuA1VertexWord(0,FALSE,i) || words[0x5A00/4+i]!=GmuA1VertexWord(0,TRUE,i)) { previous=FALSE; } }
                for (ULONG i=0;i<9;++i) { if (words[2278+i]!=GmuT1Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<0x400/4;++i)
                    { if (words[0x6400/4+i]!=(i<107 ? GmuT1Ib[i] : 0)) { previous=FALSE; } }
                for (ULONG off=0x6880;off<0x6E00;off+=4)
                    { if (words[off/4]!=GmuT1Word(off)) { previous=FALSE; } }
                if (data[26]!=0xCAFE0017 || data[27]!=0xCAFE0018 || data[28]!=0xCAFE0019 || data[29]!=0 ||
                    G->RbCntlLive!=0x20B || G->RbCntlG1!=0x20B) { previous=FALSE; }
                if (NT_SUCCESS(st) && !previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
                if (NT_SUCCESS(st)) { G->Checks|=1; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1D02);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1D08);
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
            st=GmuG2Guard(S,Params,Cc,T,C,0x1D03);
            if (NT_SUCCESS(st))
            {
                data[29]=0xFFFFFFFF; KeMemoryBarrier(); G->Prepared=1;
                if (data[29]!=0xFFFFFFFF) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
            }
        }
        if (NT_SUCCESS(st))
        {
            ULONGLONG firstPublish=0;
            for (ULONG k=0;k<GmuW1Pubs;++k)
            {
                const ULONG first=k<600 ? k : 600+(k-600)*8,count=k<600 ? 1 : 8,last=first+count-1;
                const ULONG absolute=2287+9*first,target=(absolute+9*count)%GmuW1Size;
                if ((k%64)==0) { st=GmuG2Guard(S,Params,Cc,T,C,0x1D40+k/64); }
                else if (!GmuG2Live(S,Cc,T,C)) { st=STATUS_INVALID_DEVICE_STATE; }
                if (NT_SUCCESS(st))
                {
                    G->MaskAfter=READ_REGISTER_ULONG(gpu+0x38);
                    if (G->MaskAfter) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                }
                if (NT_SUCCESS(st))
                {
                    for (ULONG i=first;i<=last;++i) for (ULONG j=0;j<9;++j)
                        { words[(2287+9*i+j)%GmuW1Size]=GmuW1Word(i,j); }
                    KeMemoryBarrier();
                    for (ULONG i=first;i<=last;++i) for (ULONG j=0;j<9;++j)
                        if (words[(2287+9*i+j)%GmuW1Size]!=GmuW1Word(i,j)) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                    KeMemoryBarrier();
                }
                if (NT_SUCCESS(st))
                {
                    const ULONGLONG begin=KeQueryInterruptTime();
                    if (!C->Attempted) { firstPublish=begin; }
                    C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,target); KeMemoryBarrier(); ++C->WptrWrites;
                    st=GmuW1Wait(S,Cc,T,G,cp,gpu,rptr,data,target,last,k+1==GmuW1Pubs,begin);
                    const ULONGLONG end=KeQueryInterruptTime(); const ULONG us=static_cast<ULONG>((end-begin+9)/10);
                    if (us>G->WaitMaxUs) { G->WaitMaxUs=us; } G->WaitTotalUs+=us;
                    G->ElapsedMs=static_cast<ULONG>((end-firstPublish)/10000);
                    if (NT_SUCCESS(st))
                    {
                        ++G->PubsDone; G->PacketsDone+=count;
                        G->WrapCount+=(absolute+9*count)/GmuW1Size-absolute/GmuW1Size;
                        if (target==0) { G->ZeroWptrPub=k; G->ZeroSeenRptr=C->Rptr; }
                        if (first<=656 && last>=656 && (2287+9*656)%GmuW1Size==4095) { G->StraddlePub=k; }
                    }
                }
                if (!NT_SUCCESS(st))
                { G->FailPub=k; G->FailPacket=last; G->FailData29=data[29]; G->FailRptr=C->Rptr; G->FailWptr=C->WptrAfter; break; }
            }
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
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1D10+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
            if (i==0)
            {
                KeMemoryBarrier(); C->ShadowAfter=*rptr;
                if (!GmuW1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; break; }
            }
        }
        if (!NT_SUCCESS(st) && C->Reason!=18) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1D20);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        if (!GmuW1Pointer(G,C->ShadowAfter)) { st=STATUS_IO_DEVICE_ERROR; }
        for (ULONG i=0;i<4;++i) { G->DataAfter[i]=data[26+i]; }
        if (G->Prepared)
        {
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (G->PubsDone==650 && G->PacketsDone==1000 && G->WrapCount==2 && G->ZeroWptrPub==200 && G->ZeroSeenRptr==0 &&
                G->StraddlePub==607 && G->DataAfter[3]==0xB10003E7 && G->IbRemaining==0 && C->ShadowAfter==GmuW1End && C->Rptr==GmuW1End && C->WptrAfter==GmuW1End && !(C->IntStatus&errors) &&
                !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }

        }
        if (band!=NULL && NT_SUCCESS(G->BackupStatus))
        {
            G->RingBad=0; G->OutsideRingBad=0;
            for (ULONG i=0;i<GmuW1Size;++i)
            {
                const ULONG expected=GmuW1Expected(i),value=words[i];
                if (value!=expected)
                { ++G->RingBad; if (G->RingFirst==0xFFFFFFFF) { G->RingFirst=i; G->RingValue=value; G->RingExpected=expected; } }
            }
            for (ULONG off=0x4000;off<0x8000;off+=4)
            {
                if (off==0x7068 || off==0x706C || off==0x7074) { continue; }
                const ULONG old=backup[0x120000/4+(off-0x4000)/4],value=words[off/4];
                if (old!=value)
                { ++G->OutsideRingBad; if (G->OutsideRingFirst==0xFFFFFFFF) { G->OutsideRingFirst=off; G->OutsideRingOld=old; G->OutsideRingNew=value; } }
            }
            if (G->RingBad==0 && G->OutsideRingBad==0) { G->Checks|=4; }
            G->SqGoodEven=0; G->SqGoodOdd=0; G->SqBad=0; G->SqZero=0; G->SqPad=0;
            G->TexelBad[0]=0; G->TexelBad[1]=0; G->BoxGoodEven=0; G->BoxGoodOdd=0; G->BoxBad=0; G->OutsideChanged=0;
            for (ULONG i=0;i<3;++i) { G->MaxErr[i]=0; }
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
                        GmuV1WithinTolerance(value,expected,G->MaxErr); // diagnostic only; acceptance is exact
                        if (value==0 || value==0xFF000000) { ++G->SqZero; }
                        if (value==0xFFFF00FF) { ++G->SqPad; }
                        if (value==expected) { if (y&1) { ++G->SqGoodOdd; } else { ++G->SqGoodEven; } }
                        else
                        {
                            ++G->SqBad; G->TexelBad[texel/32]|=1UL<<(texel%32);
                            if (G->SqFirst==0xFFFFFFFF) { G->SqFirst=offset; G->SqValue=value; G->SqExpected=expected; }
                        }
                    }
                    else if (value==backup[i]) { if (y&1) { ++G->BoxGoodOdd; } else { ++G->BoxGoodEven; } }
                    else { ++G->BoxBad; if (G->BoxFirst==0xFFFFFFFF) { G->BoxFirst=offset; G->BoxValue=value; G->BoxOld=backup[i]; } }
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
            if (G->SqGoodEven==12800 && G->SqGoodOdd==12800) { G->Checks|=8; }
            if (G->BoxGoodEven==19968 && G->BoxGoodOdd==19968 && G->OutsideChanged==0) { G->Checks|=16; }
        }
    }
    KeMemoryBarrier(); G->ScanCount=0; G->ScanDwords=0;
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if (off<0x4000 || (off>=0x5600 && off<0x5B80) || (off>=0x6400 && off<0x6800) || (off>=0x6880 && off<0x6E00) || (off>=0x5100 && off<0x52CC) || (off>=0x5400 && off<0x5560) || (off>=0x4500 && off<0x4620) || (off>=0x4A00 && off<0x4AC0) || (off>=0x4000 && off<0x44E8) || (off>=0x4800 && off<0x4920) ||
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
            NTSTATUS held=GmuStep(Params,0x1D30);
            if (NT_SUCCESS(held)) { held=EpiSetValue(Diag,L"GpuGmuW1",REG_BINARY,G,sizeof(*G)); }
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
        NTSTATUS restored=GmuStep(Params,0x1D31);
        for (ULONG i=0;i<0x120000/4;++i) { WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i,backup[i]); }
        KeMemoryBarrier();
        const NTSTATUS verified=GmuStep(Params,0x1D32);
        G->RestoreMismatch=0;
        for (ULONG i=0;i<0x120000/4;++i) if (READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i)!=backup[i])
        { ++G->RestoreMismatch; if (G->RestoreFirst==0xFFFFFFFF) { G->RestoreFirst=i*4; } }
        if (NT_SUCCESS(restored) && !NT_SUCCESS(verified)) { restored=verified; }
        if (G->RestoreMismatch==0) { G->Checks|=32; }
        else if (NT_SUCCESS(restored)) { restored=STATUS_IO_DEVICE_ERROR; }
        G->RestoreStatus=restored;
        if (NT_SUCCESS(st) && !NT_SUCCESS(restored)) { st=restored; C->Reason=13; }
    }
    GmuCleanupStep(Params,0x1D33,&st,&C->Reason); // restore/verify finished
    if (band!=NULL) { MmUnmapIoSpace(band,0x120000); }
    GmuCleanupStep(Params,0x1D34,&st,&C->Reason); // framebuffer unmapped
    if (backup!=NULL) { ExFreePoolWithTag(backup,EPI_GMU_TAG); }
    GmuCleanupStep(Params,0x1D35,&st,&C->Reason); // backup freed
    if (NT_SUCCESS(st) && G->Checks!=0x3F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<2;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
