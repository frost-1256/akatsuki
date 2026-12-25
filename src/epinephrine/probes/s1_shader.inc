// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_S1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG ZChecks,ZReason,Packet[9],Ib[53],Shader[32],OutputBefore[16],OutputAfter[16],Data14Before,Data14After;
    ULONG CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAtSubmit,MaskAfter,ScanCount,ScanFirst,ScanDwords,Checks,Prepared;
};
static_assert(sizeof(GMU_S1_TRACE)==756,"S-1 diagnostic ABI");
static const ULONG GmuS1Shader[32]={
    0x70017C00,0x204CC000, 0,0x204CC001, 0xC0DE5EED,0x204CC004,
    0,0x00000500, 0x01800008,0xC0C60100, 0,0x03000000
}; // Remaining ten instructions are zero/nop; all 64-bit instructions are low DWORD first.
static const ULONG GmuS1Ib[]={
    0x40AB0001,5, 0x48AE0401,0, 0x40BB0801,0xBF, 0x40B98701,0x101,
    0x48A9BB02,0x100,1, 0x40A9B001,0x80000100, 0x48A9B101,0x41, 0x48B9D001,0x41,
    0x48B99702,0xFCFCFCFC,0xFC, 0x40A9C202,0xFCFCFCFC,0xFC,
    0x40A9B383,0,0x70016800,0, 0x48AA0001,0,
    0x70348003,0x00760000,0x70016800,0, 0x70E50001,8,
    0x40B99007,3,1,0,1,0,1,0, 0x40B99983,1,1,1,
    0x70B30004,0,1,1,1, 0x70268000
};
static_assert(sizeof(GmuS1Ib)==53*sizeof(ULONG),"S-1 IB length");
static const ULONG GmuS1Packet[]={0x70BF8003,0x70016300,0,53,0x70460004,4,0x70017038,0,0xCAFE000C};
static VOID GmuS1TraceInit(GMU_S1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp); t->Checks=0; t->Prepared=0;
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
}
static BOOLEAN GmuS1CanFollow(const GMU_Z1_TRACE* Z)
{
    return Z!=NULL && NT_SUCCESS(Z->Gpu.Draw.Cp.Status) && Z->Gpu.Draw.Cp.Reason==0 &&
           Z->Gpu.Draw.Checks==0x1F && Z->Gpu.Draw.Cp.WptrAfter==73 && Z->Gpu.Data12After==0xCAFE000B;
}
static NTSTATUS GmuS1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_S1_TRACE* G)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1700); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x8000 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* words=static_cast<volatile ULONG*>(ring->Va);
    volatile ULONG* output=words+0x7C00/4;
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1701);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                BOOLEAN previous=C->ShadowBefore==73 && C->WptrBefore==73 && C->Rptr==73 && data[13]==0xCAFE000B;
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
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1702);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1703);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=0;i<16;++i) { output[i]=0xFFFFFFFF; G->OutputBefore[i]=output[i]; }
                data[14]=0xFFFFFFFF; G->Data14Before=data[14];
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x6300,GmuS1Ib,sizeof(GmuS1Ib));
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x6800,GmuS1Shader,sizeof(GmuS1Shader));
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+73,GmuS1Packet,sizeof(GmuS1Packet));
                KeMemoryBarrier();
                RtlCopyMemory(G->Ib,static_cast<UCHAR*>(ring->Va)+0x6300,sizeof(G->Ib));
                RtlCopyMemory(G->Shader,static_cast<UCHAR*>(ring->Va)+0x6800,sizeof(G->Shader));
                RtlCopyMemory(G->Packet,static_cast<ULONG*>(ring->Va)+73,sizeof(G->Packet)); G->Prepared=1;
                for (ULONG i=0;i<53;++i) { if (G->Ib[i]!=GmuS1Ib[i]) { st=STATUS_IO_DEVICE_ERROR; } }
                for (ULONG i=0;i<32;++i) { if (G->Shader[i]!=GmuS1Shader[i]) { st=STATUS_IO_DEVICE_ERROR; } }
                if (!NT_SUCCESS(st)) { C->Reason=13; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1704);
            if (NT_SUCCESS(st))
            {
                G->MaskAtSubmit=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAtSubmit!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,82); KeMemoryBarrier(); ++C->WptrWrites; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1705);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,82,gpu+0x38,&G->MaskAtSubmit); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1706);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,82,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        volatile ULONG* diagRegs[]={cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,
                                   gpu+0x210,gpu+0x201,cp+0x128,cp+0x129,cp+0x12A,gpu+0x38};
        ULONG* diagValues[]={&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,&G->CpProtect,&G->CpStatus1,
                             &C->RbbmStatus,&C->IntStatus,&G->IbBaseLow,&G->IbBaseHigh,&G->IbRemaining,&G->MaskAfter};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1710+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1720);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr; G->Data14After=data[14];
        for (ULONG i=0;i<16;++i) { G->OutputAfter[i]=output[i]; }
        if (G->Prepared)
        {
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (C->ShadowAfter==82 && C->Rptr==82 && C->WptrAfter==82 && !(C->IntStatus&errors) &&
                !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }
            if (G->Data14After==0xCAFE000C) { G->Checks|=4; }
            if (G->OutputAfter[0]==0xC0DE5EED) { G->Checks|=8; }
            BOOLEAN intact=TRUE;
            for (ULONG i=1;i<16;++i) { if (G->OutputAfter[i]!=0xFFFFFFFF) { intact=FALSE; } }
            if (intact) { G->Checks|=16; }
        }
        if (NT_SUCCESS(st) && G->Checks!=0x1F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    }
    KeMemoryBarrier(); G->ScanCount=0; G->ScanDwords=0;
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if (off<82*4 || (off>=0x6000 && off<0x6240) || (off>=0x6300 && off<0x6400) ||
            (off>=0x6800 && off<0x6880) || (off>=0x7000 && off<0x7040) ||
            (off>=0x7400 && off<0x7840) || (off>=0x7C00 && off<0x7C40)) { continue; }
        ++G->ScanDwords;
        if (words[off/4]==0xC0DE5EED) { ++G->ScanCount; if (G->ScanFirst==0xFFFFFFFF) { G->ScanFirst=off; } }
    }
    ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
    C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
    if (NT_SUCCESS(C->FaultStatus))
    { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<2;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
