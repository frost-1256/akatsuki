// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_T1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG AChecks,AReason,IbBadCount,IbFirstBad,IbBadValue,DescBad;
    ULONG SqGoodEven,SqGoodOdd,SqBad,SqFirst,SqValue,SqExpected,MaxErr[3],TexelBad[2],SqZero,SqPad;
    ULONG BoxGoodEven,BoxGoodOdd,BoxBad,BoxFirst,BoxValue,BoxOld,OutsideChanged,OutsideFirst,OutsideOld,OutsideNew,Sample[20];
    ULONG DataAfter[3],CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAfter,FenceUs,ScanCount,ScanFirst,ScanDwords;
    ULONG RestoreMismatch,RestoreFirst,HoldMs,Checks,Prepared;
    NTSTATUS BackupStatus,HoldStatus,RestoreStatus;
};
static_assert(sizeof(GMU_T1_TRACE)==468,"T-1 diagnostic ABI");
static const ULONG GmuT1Wptr=GmuA1WptrEnd+9;
static_assert(GmuT1Wptr==2287 && GmuT1Wptr<4096,"T-1 must not wrap into IB memory");
static const ULONG GmuT1Ib[]={
    0x70460001,0x00000031,0x70268000,0x40BB0801,0x000000BF,0x48AB0402,0x00020300,0x00000001,
    0x40A98001,0x85400100,0x48A98207,0x00000000,0x70016880,0x00000000,0x00000000,0x00000000,
    0x00000000,0x00000000,0x70348003,0x00720000,0x70016880,0x00000000,0x48B30202,0x70016B00,
    0x00000000,0x40B18002,0x70016B00,0x00000000,0x70348003,0x00520000,0x70016AC0,0x00000000,
    0x40A9E002,0x70016AC0,0x00000000,0x70348003,0x00524000,0x70016A80,0x00000000,0x48A9E402,
    0x70016A80,0x00000000,0x40A9A701,0x00000001,0x40A99E02,0x00000001,0x23C40000,0x48A9A301,
    0x00000000,0x4080F002,0x0000019C,0x007F029B,0x48840A02,0x0000019C,0x007F029B,0x4880B002,
    0x0000019C,0x007F029B,0x40A01004,0x70016900,0x00000000,0x000000C0,0x00000020,0x40882304,
    0x00000087,0x00000000,0x71008A00,0x00000000,0x70388003,0x00000084,0x00000001,0x00000006,
    0x70460004,0x0000001D,0x70017068,0x00000000,0xCAFE0017,0x70268000,0x4080F002,0x000001A4,
    0x007F02A3,0x48840A02,0x000001A4,0x007F02A3,0x4880B002,0x000001A4,0x007F02A3,0x40A01004,
    0x700169C0,0x00000000,0x000000C0,0x00000020,0x40882304,0x00000087,0x00000000,0x71009AC0,
    0x00000000,0x70388003,0x00000084,0x00000001,0x00000006,0x70460004,0x0000001D,0x7001706C,
    0x00000000,0xCAFE0018,0x70268000,
};
static_assert(sizeof(GmuT1Ib)==107*sizeof(ULONG),"T-1 IB length");
static const ULONG GmuT1Packet[]={0x70BF8003,0x70016400,0,107,0x70460004,4,0x70017070,0,0xCAFE0019};
static const ULONG GmuT1Desc[16]={0x0C006880,0x00040008,0x20002000,0,0x70016C00,0};
static const ULONG GmuT1Sampler[4]={0x60920,0x60,0,0};
static const ULONG GmuT1Regions[][2]={{0x6880,0x80},{0x6900,0xC0},{0x69C0,0xC0},
    {0x6A80,0x40},{0x6AC0,0x10},{0x6B00,0x80},{0x6C00,0x200}};
static ULONG GmuT1Texel(ULONG I,ULONG J)
{
    return 0xFF000000UL|((32*I+16)<<16)|((32*J+16)<<8)|(((I+J)&1) ? 0xC0 : 0x40);
}
static ULONG GmuT1VertexWord(BOOLEAN PassB,ULONG Index)
{
    static const ULONG order[]={0,1,2,0,2,3};
    const ULONG corner=order[Index/8],component=Index%8;
    if (component==0) { return GmuA1Table[0][corner*3+(PassB ? 1 : 0)]; }
    if (component==1) { return GmuA1Table[0][corner*3+2]; }
    if (component==3 || component==7) { return 0x3F800000; }
    if (component==4) { return corner==1 || corner==2 ? 0x41000000 : 0; }
    if (component==5) { return corner==2 || corner==3 ? 0x41000000 : 0; }
    return 0;
}
static ULONG GmuT1Word(ULONG Offset)
{
    if (Offset>=0x6880 && Offset<0x6900) { return Offset==0x6884 ? 0x13000000 : 0; }
    if (Offset>=0x6900 && Offset<0x69C0) { return GmuT1VertexWord(FALSE,(Offset-0x6900)/4); }
    if (Offset>=0x69C0 && Offset<0x6A80) { return GmuT1VertexWord(TRUE,(Offset-0x69C0)/4); }
    if (Offset>=0x6A80 && Offset<0x6AC0) { return GmuT1Desc[(Offset-0x6A80)/4]; }
    if (Offset>=0x6AC0 && Offset<0x6AD0) { return GmuT1Sampler[(Offset-0x6AC0)/4]; }
    if (Offset>=0x6C00 && Offset<0x6E00)
    { const ULONG word=(Offset-0x6C00)/4; return word%16<8 ? GmuT1Texel(word%16,word/16) : 0xFFFF00FF; }
    return 0; // border color and unused gaps
}
static VOID GmuT1TraceInit(GMU_T1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp); t->HoldMs=0; t->Checks=0; t->Prepared=0;
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
    t->BackupStatus=t->HoldStatus=t->RestoreStatus=STATUS_NOT_FOUND;
}
static BOOLEAN GmuT1CanFollow(const GMU_A1_TRACE* A)
{
    return A!=NULL && NT_SUCCESS(A->Cp.Status) && A->Cp.Reason==0 && A->Checks==0x3F && A->FramesDone==241 &&
        A->Cp.WptrAfter==2278 && A->DataAfter[0]==0xCAFE0015 && A->DataAfter[1]==0xCAFE0016 &&
        A->DataAfter[2]==0xA10000F0 && A->RestoreMismatch==0 && NT_SUCCESS(A->RestoreStatus);
}
static NTSTATUS GmuT1Wait(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_T1_TRACE* G,
                         volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,volatile ULONG* Data,ULONGLONG Begin)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuCpFenceWait(S,Cc,T,C,Cp+7,GmuT1Wptr,Gpu+0x38,&G->MaskAfter);
    if (!NT_SUCCESS(st)) { return st; }
    for (ULONG poll=0;;++poll)
    {
        C->Polls=poll;
        if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
        G->MaskAfter=READ_REGISTER_ULONG(Gpu+0x38);
        if (G->MaskAfter!=0) { C->Reason=15; return STATUS_INVALID_DEVICE_STATE; }
        KeMemoryBarrier(); C->ShadowAfter=*Shadow;
        C->Rptr=READ_REGISTER_ULONG(Cp+6); C->WptrAfter=READ_REGISTER_ULONG(Cp+7);
        C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201); C->RbbmStatus=READ_REGISTER_ULONG(Gpu+0x210);
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C)); G->IbRemaining=READ_REGISTER_ULONG(Cp+0x12A);
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        if (KeQueryInterruptTime()-Begin>=1000000) { C->Reason=16; return STATUS_IO_TIMEOUT; }
        if (Data[28]==0xCAFE0019 && C->Rptr==GmuT1Wptr && C->WptrAfter==GmuT1Wptr && C->ShadowAfter==GmuT1Wptr &&
            !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23)) && G->IbRemaining==0) { return STATUS_SUCCESS; }
        KeStallExecutionProcessor(100);
    }
}
static NTSTATUS GmuT1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_T1_TRACE* G,HANDLE Diag,const GMU_D1_TRACE* D)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1C00); if (!NT_SUCCESS(st)) { return st; }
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1C01);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                BOOLEAN previous=C->ShadowBefore==2278 && C->WptrBefore==2278 && C->Rptr==2278;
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
                for (ULONG i=2278;i<2287;++i) { if (words[i]!=0) { previous=FALSE; } }
                for (ULONG off=0x6400;off<0x6800;off+=4) { if (words[off/4]!=0) { previous=FALSE; } }
                for (ULONG off=0x6880;off<0x6E00;off+=4) { if (words[off/4]!=0) { previous=FALSE; } }
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1C02);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1C08);
            if (NT_SUCCESS(st))
            {
                backup=static_cast<ULONG*>(ExAllocatePool2(POOL_FLAG_NON_PAGED,0x120000,EPI_GMU_TAG));
                if (backup==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; }
                else
                {
                    PHYSICAL_ADDRESS pa; pa.QuadPart=0xE1462000;
                    band=MmMapIoSpaceEx(pa,0x120000,PAGE_READWRITE|PAGE_NOCACHE);
                    if (band==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; }
                    else
                    {
                        for (ULONG i=0;i<0x120000/4;++i) { backup[i]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i); }
                        KeMemoryBarrier();
                    }
                }
                G->BackupStatus=st;
                if (!NT_SUCCESS(st)) { C->Reason=GX_REG_MAP_FAILED; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1C03);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=0;i<3;++i) { data[26+i]=0xFFFFFFFF; }
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x6400,GmuT1Ib,sizeof(GmuT1Ib));
                for (ULONG r=0;r<RTL_NUMBER_OF(GmuT1Regions);++r)
                    for (ULONG off=GmuT1Regions[r][0];off<GmuT1Regions[r][0]+GmuT1Regions[r][1];off+=4) { words[off/4]=GmuT1Word(off); }
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+2278,GmuT1Packet,sizeof(GmuT1Packet));
                KeMemoryBarrier(); G->Prepared=1; G->IbBadCount=0; G->DescBad=0;
                for (ULONG i=0;i<107;++i)
                {
                    const ULONG value=words[0x6400/4+i];
                    if (value!=GmuT1Ib[i])
                    { ++G->IbBadCount; if (G->IbFirstBad==0xFFFFFFFF) { G->IbFirstBad=i; G->IbBadValue=value; } }
                }
                for (ULONG r=0;r<RTL_NUMBER_OF(GmuT1Regions);++r)
                    for (ULONG off=GmuT1Regions[r][0];off<GmuT1Regions[r][0]+GmuT1Regions[r][1];off+=4)
                        if (words[off/4]!=GmuT1Word(off)) { ++G->DescBad; }
                for (ULONG i=0;i<9;++i) { if (words[2278+i]!=GmuT1Packet[i]) { st=STATUS_IO_DEVICE_ERROR; } }
                for (ULONG i=0;i<3;++i) { if (data[26+i]!=0xFFFFFFFF) { st=STATUS_IO_DEVICE_ERROR; } }
                if (G->IbBadCount || G->DescBad) { st=STATUS_IO_DEVICE_ERROR; }
                if (!NT_SUCCESS(st)) { C->Reason=13; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1C04);
            if (NT_SUCCESS(st))
            {
                G->MaskAfter=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAfter!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else
                {
                    const ULONGLONG begin=KeQueryInterruptTime();
                    C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,GmuT1Wptr); KeMemoryBarrier(); ++C->WptrWrites;
                    st=GmuT1Wait(S,Cc,T,G,cp,gpu,rptr,data,begin);
                    G->FenceUs=static_cast<ULONG>((KeQueryInterruptTime()-begin+9)/10);
                }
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
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1C10+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1C20);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<3;++i) { G->DataAfter[i]=data[26+i]; }
        if (G->Prepared)
        {
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (G->DataAfter[2]==0xCAFE0019 && G->IbRemaining==0 && C->ShadowAfter==2287 && C->Rptr==2287 && C->WptrAfter==2287 && !(C->IntStatus&errors) &&
                !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }
            if (G->DataAfter[0]==0xCAFE0017 && G->DataAfter[1]==0xCAFE0018) { G->Checks|=4; }
        }
        if (band!=NULL && NT_SUCCESS(G->BackupStatus))
        {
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
        if (off<GmuT1Wptr*4 || (off>=0x5600 && off<0x5B80) || (off>=0x6400 && off<0x6800) || (off>=0x6880 && off<0x6E00) || (off>=0x5100 && off<0x52CC) || (off>=0x5400 && off<0x5560) || (off>=0x4500 && off<0x4620) || (off>=0x4A00 && off<0x4AC0) || (off>=0x4000 && off<0x44E8) || (off>=0x4800 && off<0x4920) ||
            (off>=0x4C00 && off<0x5040) || (off>=0x6000 && off<0x6240) || (off>=0x6300 && off<0x6400) ||
            (off>=0x6800 && off<0x6880) || (off>=0x7000 && off<0x7074) ||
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
            NTSTATUS held=GmuStep(Params,0x1C30);
            if (NT_SUCCESS(held)) { held=EpiSetValue(Diag,L"GpuGmuT1",REG_BINARY,G,sizeof(*G)); }
            if (NT_SUCCESS(held)) { held=ZwFlushKey(Diag); }
            if (NT_SUCCESS(held))
            {
                held=GmuA1Pause(5000);
                if (NT_SUCCESS(held)) { G->HoldMs=5000; }
            }
            G->HoldStatus=held;
            if (NT_SUCCESS(st) && !NT_SUCCESS(held)) { st=held; C->Reason=6; }
        }
        // Restoring display RAM is mandatory even when a breadcrumb or GX prerequisite failed.
        NTSTATUS restored=GmuStep(Params,0x1C31);
        for (ULONG i=0;i<0x120000/4;++i) { WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i,backup[i]); }
        KeMemoryBarrier();
        const NTSTATUS verified=GmuStep(Params,0x1C32);
        G->RestoreMismatch=0;
        for (ULONG i=0;i<0x120000/4;++i) if (READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i)!=backup[i])
        { ++G->RestoreMismatch; if (G->RestoreFirst==0xFFFFFFFF) { G->RestoreFirst=i*4; } }
        if (NT_SUCCESS(restored) && !NT_SUCCESS(verified)) { restored=verified; }
        if (G->RestoreMismatch==0) { G->Checks|=32; }
        else if (NT_SUCCESS(restored)) { restored=STATUS_IO_DEVICE_ERROR; }
        G->RestoreStatus=restored;
        if (NT_SUCCESS(st) && !NT_SUCCESS(restored)) { st=restored; C->Reason=13; }
    }
    GmuCleanupStep(Params,0x1C33,&st,&C->Reason); // restore/verify finished
    if (band!=NULL) { MmUnmapIoSpace(band,0x120000); }
    GmuCleanupStep(Params,0x1C34,&st,&C->Reason); // framebuffer unmapped
    if (backup!=NULL) { ExFreePoolWithTag(backup,EPI_GMU_TAG); }
    GmuCleanupStep(Params,0x1C35,&st,&C->Reason); // backup freed
    if (NT_SUCCESS(st) && G->Checks!=0x3F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<2;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
