// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_Z1_TRACE {
    GMU_G5B_TRACE Gpu;
    ULONG Reserved;
    EPI_ZAP_TRACE Pas;
    ULONG Data12Before,Data12After;
};
static_assert(sizeof(EPI_ZAP_TRACE)==592,"Z-1 PAS diagnostic ABI");
static_assert(sizeof(GMU_Z1_TRACE)==1368,"Z-1 combined diagnostic ABI");
static_assert(offsetof(GMU_Z1_TRACE,Pas)==768,"Z-1c PAS snapshot offset must not change");
static const ULONG GmuZ1Packet[]={0x70E60001,0,0x70268000,0x70BF8003,0x70016100,0,36,
                                0x70460004,4,0x70017034,0,0xCAFE000B};
static VOID GmuZ1TraceInit(GMU_Z1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG5bTraceInit(&t->Gpu);
    t->Reserved=0; t->Pas.Status=STATUS_NOT_FOUND;
}
struct GMU_Z1_GUARD { GMU_TEST* S; HANDLE Params; volatile ULONG* Cc; const GMU_GX_TRACE* T; GMU_G2_TRACE* C; };
static NTSTATUS GmuZ1Checkpoint(PVOID Context,ULONG Step)
{
    GMU_Z1_GUARD* g=static_cast<GMU_Z1_GUARD*>(Context);
    return GmuG2Guard(g->S,g->Params,g->Cc,g->T,g->C,Step);
}
static BOOLEAN GmuZ1CanFollow(const GMU_G5B_TRACE* B, BOOLEAN AllowWarm = FALSE)
{
    if (B==NULL || B->Draw.Prepared!=1 || B->Draw.Cp.Attempted!=1) { return FALSE; }
    if (B->Draw.Checks==0xB && B->Draw.Cp.Reason==13 && B->Draw.Cp.Status==STATUS_IO_DEVICE_ERROR)
    { return TRUE; }
    return AllowWarm && B->Draw.Checks==0xF && B->Draw.Cp.Reason==0 && NT_SUCCESS(B->Draw.Cp.Status);
}
static BOOLEAN GmuZ1PasSucceeded(const EPI_ZAP_TRACE* P)
{
    if (P->Step==EPI_ZAP_STEP_WARM_REUSED && P->InitSucceeded==1 && P->Consumed==1 && NT_SUCCESS(P->Status))
    { return TRUE; }
    for (ULONG i=0;i<4;++i)
    {
        if (P->Call[i].Completed!=1 || P->Call[i].Result[0]!=0 || (i!=0 && P->Call[i].Result[1]!=0))
        { return FALSE; }
    }
    return TRUE;
}
static NTSTATUS GmuZ1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                              const GMU_GX_TRACE* T,GMU_Z1_TRACE* Z,HANDLE Diag,const UCHAR* Zap,ULONG ZapLen)
{
    GMU_G5B_TRACE* B=&Z->Gpu;
    GMU_G5_TRACE* G=&B->Draw;
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1500); if (!NT_SUCCESS(st)) { return st; }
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1501);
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
                BOOLEAN previous=C->ShadowBefore==61 && C->WptrBefore==61;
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
                if (data[12]!=0xCAFE000A) { previous=FALSE; }
                for (ULONG i=0;i<13;++i) { if (words[48+i]!=GmuG5bPacket[i]) { previous=FALSE; } }
                for (ULONG i=0;i<10;++i) { if (words[0x6200/4+i]!=GmuG5bIb[i]) { previous=FALSE; } }
                Z->Data12Before=data[12]; B->Data12Before=data[13];
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        volatile ULONG* magic[]={static_cast<volatile ULONG*>(maps[2])+0x810/4,
                                 static_cast<volatile ULONG*>(maps[2])+0x804/4,
                                 static_cast<volatile ULONG*>(maps[3])+0x848/4,
                                 static_cast<volatile ULONG*>(maps[3])+0x864/4};
        if (NT_SUCCESS(st)) for (ULONG i=0;i<4;++i)
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1502+i); if (!NT_SUCCESS(st)) { break; }
            B->MagicBefore[i]=READ_REGISTER_ULONG(magic[i]);
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1506);
            if (NT_SUCCESS(st)) { G->CcuBefore=READ_REGISTER_ULONG(ccu); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1507);
            if (NT_SUCCESS(st)) { B->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,B->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            GMU_Z1_GUARD guard={S,Params,Cc,T,C};
            st=EpiZapLoad(Params,Diag,Zap,ZapLen,&Z->Pas,GmuZ1Checkpoint,&guard,S->AllowWarm);
            if (!NT_SUCCESS(st) && C->Reason==1) { C->Reason=16; }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1508);
            if (NT_SUCCESS(st) && (*rptr!=61 || READ_REGISTER_ULONG(cp+7)!=61))
            { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            if (NT_SUCCESS(st))
            {
                if (S->AllowWarm) { for (ULONG i=0;i<256;++i) { pixels[i]=0xFFFFFFFF; } }
                data[13]=0xFFFFFFFF;
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+61,GmuZ1Packet,sizeof(GmuZ1Packet));
                KeMemoryBarrier();
                RtlCopyMemory(B->Ib,static_cast<UCHAR*>(ring->Va)+0x6200,sizeof(B->Ib));
                RtlCopyMemory(B->Packet,static_cast<ULONG*>(ring->Va)+61,sizeof(GmuZ1Packet));
                RtlCopyMemory(G->Ib,static_cast<UCHAR*>(ring->Va)+0x6100,sizeof(G->Ib)); G->Prepared=1;
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1509);
            if (NT_SUCCESS(st))
            {
                G->MaskAtSubmit=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAtSubmit!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,73); KeMemoryBarrier(); ++C->WptrWrites; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x150A);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,73,gpu+0x38,&G->MaskAtSubmit); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x150B);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,73,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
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
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1510+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        for (ULONG i=0;i<4;++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1520+i); if (!NT_SUCCESS(sampled)) { break; }
            B->MagicAfter[i]=READ_REGISTER_ULONG(magic[i]);
        }
        if (NT_SUCCESS(sampled))
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1524);
            if (NT_SUCCESS(sampled)) { B->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,B->GlobalAfter); }
        }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<12;++i) { G->DataAfter[i]=data[i]; }
        Z->Data12After=data[12]; B->Data12After=data[13];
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
            G->Checks=(GmuZ1PasSucceeded(&Z->Pas) ? 1UL : 0) |
                      (C->ShadowAfter==73 && C->Rptr==73 && C->WptrAfter==73 &&
                       !(C->IntStatus&errors) && !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23)) ? 2UL : 0) |
                      (B->Data12After==0xCAFE000B ? 4UL : 0) |
                      (G->PixelMatches==256 ? 8UL : 0) | (G->SentinelMatches==16 ? 16UL : 0);
        }
        if (NT_SUCCESS(st) && G->Checks!=0x1F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    }
    if (GmuZ1PasSucceeded(&Z->Pas)) { G->Checks|=1; }
    // CPU-only scan also runs after map/precondition failures; do not change memory while diagnosing it.
    KeMemoryBarrier(); B->ScanDwords=0;
    const ULONG colors[]={0x78563412,0x12345678,0x00000012};
    for (ULONG j=0;j<3;++j) { B->ScanCount[j]=0; }
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if (off<73*4 || (off>=0x6000 && off<0x6240) || (off>=0x7000 && off<0x7040) ||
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
