// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_R1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG SChecks,SReason,Packet[9],Vs[32],Fs[32],Vertices[8],IbBadCount,IbFirstBad,IbBadValue;
    ULONG Target[256],Sentinel[16],InsideMatches,OutsideMatches,WhiteCount,OtherCount,OtherFirst,OtherValue;
    ULONG DataBefore[2],DataAfter[2],CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAtSubmit,MaskAfter,ScanCount[2],ScanFirst[2],ScanDwords,Checks,Prepared;
};
static_assert(sizeof(GMU_R1_TRACE)==1716,"R-1 diagnostic ABI");
// Facts transcribed from section 9.21.34's 103-packet table and checked against the supplied DWORD list.
static const ULONG GmuR1Ib[]={
    0x70460001,0x00000031,0x70268000,0x40AE0001,0x00000006,0x40AE0302,0x00001400,0x00000000,
    0x40AE0F01,0x0000003F,0x40B60001,0x05008000,0x40B60501,0x00000044,0x48BE0002,0x00000080,
    0x00000000,0x40BE0401,0x00000000,0x48960001,0x02000000,0x40860001,0x00000000,0x48AB2001,
    0x00000000,0x48B18202,0x00000000,0x00000000,0x40A9A802,0x00000000,0x00000000,0x40AB0001,
    0x00000005,0x40A00783,0x00000000,0x00000000,0x00000001,0x48980402,0x0000001F,0x00000001,
    0x40811001,0x00000000,0x48881807,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,
    0x00000000,0x00000000,0x4888F001,0x00000000,0x40923601,0x00000000,0x40809901,0x00000000,
    0x4080AF01,0x00000000,0x40960201,0x00000000,0x409E7201,0x00000000,0x40B30901,0x000000A2,
    0x40886402,0x00000000,0xFFFF0000,0x70438003,0x00040000,0x00000000,0x00000000,0x4080F002,
    0x00000000,0x000F000F,0x48840A02,0x00000000,0x000F000F,0x48889002,0x00000000,0x00000001,
    0x4088D302,0x00000000,0x00000000,0x48B4D101,0x00000000,0x48B30701,0x00000000,0x48880004,
    0x00C00000,0x00000000,0x00000000,0x00000004,0x4080A004,0x00000002,0x00C00000,0x00000000,
    0x00000004,0x40B30002,0x00000000,0x00000004,0x70E50001,0x00000001,0x709D0001,0x00000000,
    0x70640001,0x00000001,0x70E30001,0x00000000,0x40BB0801,0x000000BF,0x48A82383,0x00000100,
    0x00000001,0x00000000,0x48A83B01,0x00000000,0x40A86301,0x00000000,0x48A89401,0x00000000,
    0x48AB0402,0x00000100,0x00000001,0x48B80004,0x00000101,0x00000000,0x00000000,0x00000000,
    0x40BB1002,0x00000101,0x00000000,0x40A80001,0x00100080,0x40A81B07,0x00000000,0x70014800,
    0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x70328003,0x00620000,0x70014800,
    0x00000000,0x40A98001,0x81000080,0x48A98207,0x00000000,0x70014880,0x00000000,0x00000000,
    0x00000000,0x00000000,0x00000000,0x70348003,0x00720000,0x70014880,0x00000000,0x409B0002,
    0x00000000,0x00000004,0x48A80202,0x00000001,0x00000F00,0x48A81301,0x00000000,0x48930002,
    0x00000000,0x00FF0004,0x48910101,0x00FFFF00,0x48931101,0x00FFFF00,0x40800002,0x00000381,
    0x00000000,0x48910401,0x0000FFFF,0x48931401,0x0000FFFF,0x48809B01,0x00000000,0x48910701,
    0x00000000,0x40920001,0x00000000,0x48920801,0x00000000,0x48921007,0x00000000,0x00000000,
    0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0x00000000,0x40930483,0xFF00FF00,0x00000000,
    0x00000001,0x40980601,0x00000000,0x48980801,0x00000000,0x40998001,0x00000000,0x489B0701,
    0x00000000,0x48A00007,0x00000101,0xFCFCFCFC,0x0000FCFC,0xFCFCFCFC,0x000000FC,0x0000FCFC,
    0x00000000,0x40A00E02,0x00000000,0x00000000,0x40A01004,0x70014900,0x00000000,0x00000020,
    0x00000010,0x48A09002,0xC8200000,0x00000001,0x40A0D001,0x0000000F,0x40A99E01,0x00000008,
    0x48B98001,0x00000000,0x40B98285,0x00000007,0xFCFCFCFC,0xFCFCFCFC,0xFCFCFCFC,0x0000FCFC,
    0x40800501,0x00000000,0x48880907,0x00000000,0x00000000,0x00000000,0x00000001,0x0000000F,
    0x00000000,0x00000000,0x40881002,0x00000000,0x00000010,0x48810002,0x00000000,0x00000000,
    0x48810901,0x00000000,0x40A98986,0x00000000,0x00000000,0x0000000F,0xFCFCFC00,0x00000001,
    0x00000000,0x48A99601,0x00000030,0x40809001,0x00000000,0x4880D002,0x00000000,0x7FFF7FFF,
    0x4880B002,0x00000000,0x7FFF7FFF,0x48809401,0x00000000,0x48809801,0x00000000,0x48811402,
    0x00000000,0x00000000,0x40882008,0x00000780,0x00000000,0x00000030,0x00000001,0x00000000,
    0x70014C00,0x00000000,0x00000000,0x40887083,0x00000000,0x00000000,0x00000000,0x40888002,
    0x00000000,0x00000000,0x48888783,0x00000000,0x00000000,0x00000000,0x40889801,0x00000000,
    0x70388003,0x00000088,0x00000001,0x00000002,0x70460004,0x0000001D,0x7001703C,0x00000000,
    0xCAFE000D,0x70268000,
};
static_assert(sizeof(GmuR1Ib)==314*sizeof(ULONG),"R-1 IB length");
static const ULONG GmuR1Vs[32]={0,0,0,0x03000000};
static const ULONG GmuR1Fs[32]={0x3F800000,0x204CC000,0x3E4CCCCD,0x204CC001,0,0x204CC002,
                              0,0x204CC003,0,0x500,0,0x03000000};
static const ULONG GmuR1Vertices[]={0x40800000,0x40800000,0,0x3F800000,0x41400000,0x41400000,0,0x3F800000};
static const ULONG GmuR1Packet[]={0x70BF8003,0x70014000,0,314,0x70460004,4,0x70017040,0,0xCAFE000E};
static VOID GmuR1TraceInit(GMU_R1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp); t->Checks=0; t->Prepared=0;
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
}
static BOOLEAN GmuR1CanFollow(const GMU_S1_TRACE* P)
{
    return P!=NULL && NT_SUCCESS(P->Cp.Status) && P->Cp.Reason==0 && P->Checks==0x1F &&
           P->Cp.WptrAfter==82 && P->Data14After==0xCAFE000C && P->OutputAfter[0]==0xC0DE5EED;
}
static NTSTATUS GmuR1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_R1_TRACE* G)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1800); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x8000 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* words=static_cast<volatile ULONG*>(ring->Va);
    volatile ULONG* pixels=words+0x4C00/4;
    volatile ULONG* sentinel=words+0x5000/4;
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1801);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                BOOLEAN previous=C->ShadowBefore==82 && C->WptrBefore==82 && C->Rptr==82;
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
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1802);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1803);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=0;i<256;++i) { pixels[i]=0xFFFFFFFF; }
                for (ULONG i=0;i<16;++i) { sentinel[i]=0xFFFFFFFF; }
                for (ULONG i=0;i<2;++i) { data[15+i]=0xFFFFFFFF; G->DataBefore[i]=data[15+i]; }
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x4000,GmuR1Ib,sizeof(GmuR1Ib));
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x4800,GmuR1Vs,sizeof(GmuR1Vs));
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x4880,GmuR1Fs,sizeof(GmuR1Fs));
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x4900,GmuR1Vertices,sizeof(GmuR1Vertices));
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+82,GmuR1Packet,sizeof(GmuR1Packet));
                KeMemoryBarrier();
                RtlCopyMemory(G->Vs,static_cast<UCHAR*>(ring->Va)+0x4800,sizeof(G->Vs));
                RtlCopyMemory(G->Fs,static_cast<UCHAR*>(ring->Va)+0x4880,sizeof(G->Fs));
                RtlCopyMemory(G->Vertices,static_cast<UCHAR*>(ring->Va)+0x4900,sizeof(G->Vertices));
                RtlCopyMemory(G->Packet,static_cast<ULONG*>(ring->Va)+82,sizeof(G->Packet)); G->Prepared=1;
                G->IbBadCount=0;
                for (ULONG i=0;i<314;++i)
                {
                    const ULONG v=words[0x4000/4+i];
                    if (v!=GmuR1Ib[i])
                    { ++G->IbBadCount; if (G->IbFirstBad==0xFFFFFFFF) { G->IbFirstBad=i; G->IbBadValue=v; } }
                }
                for (ULONG i=0;i<32;++i)
                { if (G->Vs[i]!=GmuR1Vs[i] || G->Fs[i]!=GmuR1Fs[i]) { st=STATUS_IO_DEVICE_ERROR; } }
                for (ULONG i=0;i<8;++i) { if (G->Vertices[i]!=GmuR1Vertices[i]) { st=STATUS_IO_DEVICE_ERROR; } }
                if (G->IbBadCount!=0) { st=STATUS_IO_DEVICE_ERROR; }
                if (!NT_SUCCESS(st)) { C->Reason=13; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1804);
            if (NT_SUCCESS(st))
            {
                G->MaskAtSubmit=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAtSubmit!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,91); KeMemoryBarrier(); ++C->WptrWrites; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1805);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,91,gpu+0x38,&G->MaskAtSubmit); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1806);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,91,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        volatile ULONG* diagRegs[]={cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,
                                   gpu+0x210,gpu+0x201,cp+0x128,cp+0x129,cp+0x12A,gpu+0x38};
        ULONG* diagValues[]={&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,&G->CpProtect,&G->CpStatus1,
                             &C->RbbmStatus,&C->IntStatus,&G->IbBaseLow,&G->IbBaseHigh,&G->IbRemaining,&G->MaskAfter};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1810+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1820);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<2;++i) { G->DataAfter[i]=data[15+i]; }
        for (ULONG i=0;i<256;++i) { G->Target[i]=pixels[i]; }
        for (ULONG i=0;i<16;++i) { G->Sentinel[i]=sentinel[i]; }
        if (G->Prepared)
        {
            G->InsideMatches=0; G->OutsideMatches=0; G->WhiteCount=0; G->OtherCount=0;
            BOOLEAN outsideClean=TRUE,sentinelClean=TRUE;
            for (ULONG i=0;i<256;++i)
            {
                const ULONG value=G->Target[i],x=i%16,y=i/16;
                const BOOLEAN inside=x>=4 && x<12 && y>=4 && y<12;
                if (value==0x000033FF) { if (inside) { ++G->InsideMatches; } else { ++G->OutsideMatches; } }
                else if (value==0xFFFFFFFF) { ++G->WhiteCount; }
                else { ++G->OtherCount; if (G->OtherFirst==0xFFFFFFFF) { G->OtherFirst=i; G->OtherValue=value; } }
                if (!inside && value!=0xFFFFFFFF) { outsideClean=FALSE; }
            }
            for (ULONG i=0;i<16;++i) { if (G->Sentinel[i]!=0xFFFFFFFF) { sentinelClean=FALSE; } }
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (C->ShadowAfter==91 && C->Rptr==91 && C->WptrAfter==91 && !(C->IntStatus&errors) &&
                !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }
            if (G->DataAfter[0]==0xCAFE000D && G->DataAfter[1]==0xCAFE000E) { G->Checks|=4; }
            if (G->InsideMatches==64) { G->Checks|=8; }
            if (outsideClean && sentinelClean) { G->Checks|=16; }
        }
        if (NT_SUCCESS(st) && G->Checks!=0x1F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    }
    KeMemoryBarrier(); G->ScanCount[0]=0; G->ScanCount[1]=0; G->ScanDwords=0;
    const ULONG colors[]={0x000033FF,0xFF330000};
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if (off<91*4 || (off>=0x4000 && off<0x44E8) || (off>=0x4800 && off<0x4920) ||
            (off>=0x4C00 && off<0x5040) || (off>=0x6000 && off<0x6240) || (off>=0x6300 && off<0x6400) ||
            (off>=0x6800 && off<0x6880) || (off>=0x7000 && off<0x7044) ||
            (off>=0x7400 && off<0x7840) || (off>=0x7C00 && off<0x7C40)) { continue; }
        ++G->ScanDwords;
        const ULONG value=words[off/4];
        for (ULONG j=0;j<2;++j) if (value==colors[j])
        { ++G->ScanCount[j]; if (G->ScanFirst[j]==0xFFFFFFFF) { G->ScanFirst[j]=off; } }
    }
    ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
    C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
    if (NT_SUCCESS(C->FaultStatus))
    { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<2;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
