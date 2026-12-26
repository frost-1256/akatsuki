// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_G4_TRACE {
    GMU_G2_TRACE Cp;
    ULONG ScratchBefore, ScratchAfter, Scratch2Before, Scratch2After;
    ULONG DataBefore[12], DataAfter[12], Packet[9], Ib[6];
    ULONG CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining, Checks, Prepared;
    ULONG MaskBefore, MaskAtSubmit, MaskAfter;
};
static_assert(sizeof(GMU_G4_TRACE)==356,"G-4 diagnostic ABI");
static const ULONG GmuG4Ib[]={0x48088601,0xCAFE0005,0x703D8003,0x70017020,0,0xCAFE0006};
static const ULONG GmuG4Packet[]={0x70BF8003,0x70016000,0,6,0x70460004,4,0x70017024,0,0xCAFE0007};
static VOID GmuG4TraceInit(GMU_G4_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF);
    GmuG2TraceInit(&t->Cp); t->Checks=0; t->Prepared=0;
}
static NTSTATUS GmuG4Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                              const GMU_GX_TRACE* T,GMU_G4_TRACE* G)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1100); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x7030 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* data=reinterpret_cast<volatile ULONG*>(static_cast<UCHAR*>(ring->Va)+0x7000);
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1101);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                G->ScratchBefore=READ_REGISTER_ULONG(cp+0x86); G->Scratch2Before=READ_REGISTER_ULONG(cp+0x85);
                const ULONG expected[]={0xCAFE0002,0xFFFFFFFF,0xCAFE0001,0xFFFFFFFF,
                                        0xCAFE0003,0xFFFFFFFF,0xCAFE0004,0xFFFFFFFF};
                const ULONG meInit[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
                BOOLEAN previous=C->ShadowBefore==30 && C->WptrBefore==30 && G->Scratch2Before==0xCAFE0001;
                for (ULONG i=0;i<8;++i)
                { G->DataBefore[i]=data[i]; if (G->DataBefore[i]!=expected[i]) { previous=FALSE; } }
                volatile ULONG* words=static_cast<volatile ULONG*>(ring->Va);
                for (ULONG i=0;i<9;++i) { if (words[i]!=meInit[i]) { previous=FALSE; } }
                for (ULONG i=0;i<11;++i) { if (words[9+i]!=GmuG3Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<5;++i)
                { if (words[20+i]!=GmuG3bPacket[i] || words[25+i]!=GmuG3cPacket[i]) { previous=FALSE; } }
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1102);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=8;i<12;++i) { data[i]=0xFFFFFFFF; G->DataBefore[i]=data[i]; }
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x6000,GmuG4Ib,sizeof(GmuG4Ib));
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+30,GmuG4Packet,sizeof(GmuG4Packet));
                KeMemoryBarrier();
                RtlCopyMemory(G->Ib,static_cast<UCHAR*>(ring->Va)+0x6000,sizeof(G->Ib));
                RtlCopyMemory(G->Packet,static_cast<ULONG*>(ring->Va)+30,sizeof(G->Packet)); G->Prepared=1;
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1103);
            if (NT_SUCCESS(st))
            {
                G->MaskAtSubmit=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAtSubmit!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,39); KeMemoryBarrier(); ++C->WptrWrites; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1104);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,39,gpu+0x38,&G->MaskAtSubmit); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1105);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,39,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        volatile ULONG* diagRegs[]={cp+0x86,cp+0x85,cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,
                                   gpu+0x210,gpu+0x201,cp+0x128,cp+0x129,cp+0x12A,gpu+0x38};
        ULONG* diagValues[]={&G->ScratchAfter,&G->Scratch2After,&C->Rptr,&C->WptrAfter,&C->CpHwFault,
                             &G->CpInterrupt,&G->CpProtect,&G->CpStatus1,&C->RbbmStatus,&C->IntStatus,
                             &G->IbBaseLow,&G->IbBaseHigh,&G->IbRemaining,&G->MaskAfter};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1110+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<12;++i) { G->DataAfter[i]=data[i]; }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        if (G->Prepared)
        {
            G->Checks=(G->ScratchAfter==0xCAFE0005 ? 1UL : 0) | (G->DataAfter[8]==0xCAFE0006 ? 2UL : 0) |
                      (G->DataAfter[9]==0xCAFE0007 ? 4UL : 0) |
                      (G->DataAfter[10]==0xFFFFFFFF && G->DataAfter[11]==0xFFFFFFFF ? 8UL : 0);
            BOOLEAN unchanged=G->Scratch2Before==0xCAFE0001 && G->Scratch2After==G->Scratch2Before;
            for (ULONG i=0;i<8;++i) { if (G->DataAfter[i]!=G->DataBefore[i]) { unchanged=FALSE; } }
            if (unchanged) { G->Checks|=16; }
        }
        if (NT_SUCCESS(st) && G->Checks!=0x1F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    }
    if (S->Smmu!=NULL)
    {
        ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
        C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
        if (NT_SUCCESS(C->FaultStatus))
        { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<2;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
struct GMU_G5_TRACE {
    GMU_G2_TRACE Cp;
    ULONG CcuBefore, CcuAfter, DataBefore[12], DataAfter[12], Packet[9], Ib[36];
    ULONG CpInterrupt, CpProtect, CpStatus1, IbBaseLow, IbBaseHigh, IbRemaining, Checks, Prepared;
    ULONG MaskBefore, MaskAtSubmit, MaskAfter;
    ULONG PixelMatches, PixelFirstBad, PixelBadValue, Pixels[4], Sentinel[16], SentinelMatches;
};
static_assert(sizeof(GMU_G5_TRACE)==564,"G-5 diagnostic ABI");
static const ULONG GmuG5Ib[]={
    0x70460001,25, 0x70460001,24, 0x70268000,
    0x408E0701,0x10000000, // RB_CCU_CNTL bypass offset is provisional; record the original before publication.
    0x488C0101,0, 0x408C0001,0x10F03080, 0x48840001,0x10F03080, 0x48ACC001,0x0000F180,
    0x408C1704,0x30,0x70017400,0,1, 0x488C2C04,0x12,0x34,0x56,0x78,
    0x48840502,0,0x000F000F, 0x702C0001,3,
    0x70460004,29,0x70017028,0,0xCAFE0008, 0x70268000
};
static_assert(sizeof(GmuG5Ib)==36*sizeof(ULONG),"G-5 IB length");
static const ULONG GmuG5Packet[]={0x70BF8003,0x70016100,0,36,0x70460004,4,0x7001702C,0,0xCAFE0009};
static VOID GmuG5TraceInit(GMU_G5_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF);
    GmuG2TraceInit(&t->Cp); t->Checks=0; t->Prepared=0;
}
static NTSTATUS GmuG5Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                              const GMU_GX_TRACE* T,GMU_G5_TRACE* G)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1200); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x7840 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* words=static_cast<volatile ULONG*>(ring->Va);
    volatile ULONG* data=words+0x7000/4;
    volatile ULONG* pixels=words+0x7400/4;
    volatile ULONG* sentinel=words+0x7800/4;
    PVOID maps[3]={}; const ULONG offsets[]={0,0x2000,0x23000};
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+offsets[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; C->Reason=GX_REG_MAP_FAILED; break; }
    }
    if (NT_SUCCESS(st))
    {
        volatile ULONG* cp=static_cast<volatile ULONG*>(maps[1]);
        volatile ULONG* gpu=static_cast<volatile ULONG*>(maps[0]);
        volatile ULONG* ccu=static_cast<volatile ULONG*>(maps[2])+0x81C/4;
        st=GmuG2Guard(S,Params,Cc,T,C,0x1201);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                const ULONG expected[]={0xCAFE0002,0xFFFFFFFF,0xCAFE0001,0xFFFFFFFF,
                                        0xCAFE0003,0xFFFFFFFF,0xCAFE0004,0xFFFFFFFF,
                                        0xCAFE0006,0xCAFE0007,0xFFFFFFFF,0xFFFFFFFF};
                const ULONG meInit[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
                BOOLEAN previous=C->ShadowBefore==39 && C->WptrBefore==39;
                for (ULONG i=0;i<12;++i)
                { G->DataBefore[i]=data[i]; if (G->DataBefore[i]!=expected[i]) { previous=FALSE; } }
                for (ULONG i=0;i<9;++i)
                { if (words[i]!=meInit[i] || words[30+i]!=GmuG4Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<11;++i) { if (words[9+i]!=GmuG3Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<5;++i)
                { if (words[20+i]!=GmuG3bPacket[i] || words[25+i]!=GmuG3cPacket[i]) { previous=FALSE; } }
                for (ULONG i=0;i<6;++i) { if (words[0x6000/4+i]!=GmuG4Ib[i]) { previous=FALSE; } }
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1202);
            if (NT_SUCCESS(st)) { G->CcuBefore=READ_REGISTER_ULONG(ccu); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1203);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=0;i<256;++i) { pixels[i]=0xFFFFFFFF; }
                for (ULONG i=0;i<16;++i) { sentinel[i]=0xFFFFFFFF; }
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x6100,GmuG5Ib,sizeof(GmuG5Ib));
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+39,GmuG5Packet,sizeof(GmuG5Packet));
                KeMemoryBarrier();
                RtlCopyMemory(G->Ib,static_cast<UCHAR*>(ring->Va)+0x6100,sizeof(G->Ib));
                RtlCopyMemory(G->Packet,static_cast<ULONG*>(ring->Va)+39,sizeof(G->Packet)); G->Prepared=1;
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1204);
            if (NT_SUCCESS(st))
            {
                G->MaskAtSubmit=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAtSubmit!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,48); KeMemoryBarrier(); ++C->WptrWrites; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1205);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,48,gpu+0x38,&G->MaskAtSubmit); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1206);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,48,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        volatile ULONG* diagRegs[]={ccu,cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,
                                   gpu+0x210,gpu+0x201,cp+0x128,cp+0x129,cp+0x12A,gpu+0x38};
        ULONG* diagValues[]={&G->CcuAfter,&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,
                             &G->CpProtect,&G->CpStatus1,&C->RbbmStatus,&C->IntStatus,
                             &G->IbBaseLow,&G->IbBaseHigh,&G->IbRemaining,&G->MaskAfter};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1210+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<12;++i) { G->DataAfter[i]=data[i]; }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        if (G->Prepared)
        {
            G->PixelMatches=0; G->SentinelMatches=0;
            for (ULONG i=0;i<256;++i)
            {
                const ULONG value=pixels[i];
                if (value==0x78563412) { ++G->PixelMatches; }
                else if (G->PixelFirstBad==0xFFFFFFFF) { G->PixelFirstBad=i; G->PixelBadValue=value; }
            }
            const ULONG indices[]={0,15,16,255};
            for (ULONG i=0;i<4;++i) { G->Pixels[i]=pixels[indices[i]]; }
            for (ULONG i=0;i<16;++i)
            { G->Sentinel[i]=sentinel[i]; if (G->Sentinel[i]==0xFFFFFFFF) { ++G->SentinelMatches; } }
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            G->Checks=(C->ShadowAfter==48 && C->Rptr==48 && C->WptrAfter==48 &&
                       !(C->IntStatus&errors) && !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23)) ? 1UL : 0) |
                      (G->DataAfter[10]==0xCAFE0008 ? 2UL : 0) | (G->DataAfter[11]==0xCAFE0009 ? 4UL : 0) |
                      (G->PixelMatches==256 ? 8UL : 0) | (G->SentinelMatches==16 ? 16UL : 0);
        }
        if (NT_SUCCESS(st) && G->Checks!=0x1F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    }
    if (S->Smmu!=NULL)
    {
        ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
        C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
        if (NT_SUCCESS(C->FaultStatus))
        { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
struct GMU_G5B_TRACE {
    GMU_G5_TRACE Draw;
    ULONG Data12Before, Data12After, Packet[13], Ib[10], MagicBefore[4], MagicAfter[4];
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4], GlobalAfter[4], ScanCount[3], ScanFirst[3], ScanDwords;
};
static_assert(sizeof(GMU_G5B_TRACE)==764,"G-5b diagnostic ABI");
static const ULONG GmuG5bIb[]={0x70460001,49,0x70268000,0x408E0401,0x04100000,
                             0x408E0101,0,0x400E1201,1,0x70268000};
static const ULONG GmuG5bPacket[]={0x70BF8003,0x70016200,0,10,0x70BF8003,0x70016100,0,36,
                                 0x70460004,4,0x70017030,0,0xCAFE000A};
static VOID GmuG5bTraceInit(GMU_G5B_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG5TraceInit(&t->Draw);
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
}
static BOOLEAN GmuG5bCanFollow(const GMU_G5_TRACE* G)
{
    return G!=NULL && G->Prepared==1 && G->Cp.Attempted==1 && (G->Checks==0x17 || G->Checks==0x1F) &&
           (NT_SUCCESS(G->Cp.Status) || (G->Cp.Status==STATUS_IO_DEVICE_ERROR && G->Cp.Reason==13));
}
static NTSTATUS GmuG5bSubmit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                              const GMU_GX_TRACE* T,GMU_G5B_TRACE* B)
{
    GMU_G5_TRACE* G=&B->Draw;
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1300); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x7840 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* words=static_cast<volatile ULONG*>(ring->Va);
    volatile ULONG* data=words+0x7000/4;
    volatile ULONG* pixels=words+0x7400/4;
    volatile ULONG* sentinel=words+0x7800/4;
    PVOID maps[4]={}; const ULONG offsets[]={0,0x2000,0x23000,0x3000};
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+offsets[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; C->Reason=GX_REG_MAP_FAILED; break; }
    }
    if (NT_SUCCESS(st))
    {
        volatile ULONG* cp=static_cast<volatile ULONG*>(maps[1]);
        volatile ULONG* gpu=static_cast<volatile ULONG*>(maps[0]);
        volatile ULONG* ccu=static_cast<volatile ULONG*>(maps[2])+0x81C/4;
        st=GmuG2Guard(S,Params,Cc,T,C,0x1301);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                const ULONG expected[]={0xCAFE0002,0xFFFFFFFF,0xCAFE0001,0xFFFFFFFF,
                                        0xCAFE0003,0xFFFFFFFF,0xCAFE0004,0xFFFFFFFF,
                                        0xCAFE0006,0xCAFE0007,0xCAFE0008,0xCAFE0009};
                const ULONG meInit[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
                BOOLEAN previous=C->ShadowBefore==48 && C->WptrBefore==48;
                for (ULONG i=0;i<12;++i)
                { G->DataBefore[i]=data[i]; if (G->DataBefore[i]!=expected[i]) { previous=FALSE; } }
                for (ULONG i=0;i<9;++i)
                { if (words[i]!=meInit[i] || words[30+i]!=GmuG4Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<11;++i) { if (words[9+i]!=GmuG3Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<5;++i)
                { if (words[20+i]!=GmuG3bPacket[i] || words[25+i]!=GmuG3cPacket[i]) { previous=FALSE; } }
                for (ULONG i=0;i<6;++i) { if (words[0x6000/4+i]!=GmuG4Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<9;++i) { if (words[39+i]!=GmuG5Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<36;++i) { if (words[0x6100/4+i]!=GmuG5Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<256;++i)
                {
                    const ULONG px=pixels[i];
                    if (px!=0xFFFFFFFF && !(S->AllowWarm && px==0x78563412)) { previous=FALSE; }
                }
                for (ULONG i=0;i<16;++i) { if (sentinel[i]!=0xFFFFFFFF) { previous=FALSE; } }
                B->Data12Before=data[12];
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        volatile ULONG* magic[]={static_cast<volatile ULONG*>(maps[2])+0x810/4,
                                 static_cast<volatile ULONG*>(maps[2])+0x804/4,
                                 static_cast<volatile ULONG*>(maps[3])+0x848/4,
                                 static_cast<volatile ULONG*>(maps[3])+0x864/4};
        if (NT_SUCCESS(st)) for (ULONG i=0;i<4;++i)
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1302+i); if (!NT_SUCCESS(st)) { break; }
            B->MagicBefore[i]=READ_REGISTER_ULONG(magic[i]);
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1306);
            if (NT_SUCCESS(st)) { G->CcuBefore=READ_REGISTER_ULONG(ccu); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1307);
            if (NT_SUCCESS(st)) { B->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,B->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1308);
            if (NT_SUCCESS(st))
            {
                if (S->AllowWarm) { for (ULONG i=0;i<256;++i) { pixels[i]=0xFFFFFFFF; } }
                data[12]=0xFFFFFFFF;
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x6200,GmuG5bIb,sizeof(GmuG5bIb));
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+48,GmuG5bPacket,sizeof(GmuG5bPacket));
                KeMemoryBarrier();
                RtlCopyMemory(B->Ib,static_cast<UCHAR*>(ring->Va)+0x6200,sizeof(B->Ib));
                RtlCopyMemory(B->Packet,static_cast<ULONG*>(ring->Va)+48,sizeof(B->Packet));
                RtlCopyMemory(G->Ib,static_cast<UCHAR*>(ring->Va)+0x6100,sizeof(G->Ib)); G->Prepared=1;
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1309);
            if (NT_SUCCESS(st))
            {
                G->MaskAtSubmit=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAtSubmit!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,61); KeMemoryBarrier(); ++C->WptrWrites; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x130A);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,61,gpu+0x38,&G->MaskAtSubmit); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x130B);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,61,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        volatile ULONG* diagRegs[]={ccu,cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,
                                   gpu+0x210,gpu+0x201,cp+0x128,cp+0x129,cp+0x12A,gpu+0x38};
        ULONG* diagValues[]={&G->CcuAfter,&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,
                             &G->CpProtect,&G->CpStatus1,&C->RbbmStatus,&C->IntStatus,
                             &G->IbBaseLow,&G->IbBaseHigh,&G->IbRemaining,&G->MaskAfter};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1310+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        for (ULONG i=0;i<4;++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1320+i); if (!NT_SUCCESS(sampled)) { break; }
            B->MagicAfter[i]=READ_REGISTER_ULONG(magic[i]);
        }
        if (NT_SUCCESS(sampled))
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1324);
            if (NT_SUCCESS(sampled)) { B->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,B->GlobalAfter); }
        }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<12;++i) { G->DataAfter[i]=data[i]; }
        B->Data12After=data[12];
        if (G->Prepared)
        {
            G->PixelMatches=0; G->SentinelMatches=0;
            for (ULONG i=0;i<256;++i)
            {
                const ULONG value=pixels[i];
                if (value==0x78563412) { ++G->PixelMatches; }
                else if (G->PixelFirstBad==0xFFFFFFFF) { G->PixelFirstBad=i; G->PixelBadValue=value; }
            }
            const ULONG indices[]={0,15,16,255};
            for (ULONG i=0;i<4;++i) { G->Pixels[i]=pixels[indices[i]]; }
            for (ULONG i=0;i<16;++i)
            { G->Sentinel[i]=sentinel[i]; if (G->Sentinel[i]==0xFFFFFFFF) { ++G->SentinelMatches; } }
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            G->Checks=(C->ShadowAfter==61 && C->Rptr==61 && C->WptrAfter==61 &&
                       !(C->IntStatus&errors) && !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23)) ? 1UL : 0) |
                      (B->Data12After==0xCAFE000A ? 2UL : 0) |
                      (G->PixelMatches==256 ? 4UL : 0) | (G->SentinelMatches==16 ? 8UL : 0);
        }
        if (NT_SUCCESS(st) && G->Checks!=0xF) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    }
    // CPU-only scan also runs after map/precondition failures; do not change memory while diagnosing it.
    KeMemoryBarrier(); B->ScanDwords=0;
    const ULONG colors[]={0x78563412,0x12345678,0x00000012};
    for (ULONG j=0;j<3;++j) { B->ScanCount[j]=0; }
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if (off<61*4 || (off>=0x6000 && off<0x6240) || (off>=0x7000 && off<0x7040) ||
            (off>=0x7400 && off<0x7840)) { continue; }
        ++B->ScanDwords; const ULONG value=words[off/4];
        for (ULONG j=0;j<3;++j) if (value==colors[j])
        { ++B->ScanCount[j]; if (B->ScanFirst[j]==0xFFFFFFFF) { B->ScanFirst[j]=off; } }
    }
    if (S->Smmu!=NULL)
    {
        ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
        C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
        if (NT_SUCCESS(C->FaultStatus))
        { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
