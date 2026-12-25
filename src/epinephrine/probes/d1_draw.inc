// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_D1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG RChecks,RReason,Packet[9],Fs[32],VertA[8],VertB[8],IbBadCount,IbFirstBad,IbBadValue,Disp[6];
    ULONG InsideEven,InsideOdd,InsideOther,InsideFirst,InsideValue,OutsideChanged,OutsideFirst,OutsideOld,OutsideNew,Edge[12];
    ULONG DataBefore[3],DataAfter[3],CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAtSubmit,MaskAfter,ScanCount,ScanFirst,ScanDwords;
    ULONG RestoreMismatch,RestoreFirst,BandMapped,HoldMs,Checks,Prepared;
    NTSTATUS BackupStatus,HoldStatus,RestoreStatus;
};
static_assert(sizeof(GMU_D1_TRACE)==644,"D-1 diagnostic ABI");
static const ULONG GmuD1Ib[]={
    0x40BB0801,0x000000BF,0x48A98207,0x00000000,0x70014A00,0x00000000,0x00000000,0x00000000,
    0x00000000,0x00000000,0x70348003,0x00720000,0x70014A00,0x00000000,0x4080F002,0x0000019C,
    0x007F029B,0x48840A02,0x0000019C,0x007F029B,0x4880B002,0x0000019C,0x007F029B,0x40A01004,
    0x70014A80,0x00000000,0x00000020,0x00000010,0x40882304,0x00000087,0x00000000,0x71008A00,
    0x00000000,0x70388003,0x00000088,0x00000001,0x00000002,0x70460004,0x0000001D,0x70017044,
    0x00000000,0xCAFE000F,0x70268000,0x4080F002,0x000001A4,0x007F02A3,0x48840A02,0x000001A4,
    0x007F02A3,0x4880B002,0x000001A4,0x007F02A3,0x40A01004,0x70014AA0,0x00000000,0x00000020,
    0x00000010,0x40882304,0x00000087,0x00000000,0x71009AC0,0x00000000,0x70388003,0x00000088,
    0x00000001,0x00000002,0x70460004,0x0000001D,0x70017048,0x00000000,0xCAFE0010,0x70268000,
};
static_assert(sizeof(GmuD1Ib)==72*sizeof(ULONG),"D-1 IB length");
static const ULONG GmuD1Fs[32]={0,0x204CC000,0x3E4CCCCD,0x204CC001,0x3F800000,0x204CC002,
                              0x3F800000,0x204CC003,0,0x500,0,0x03000000};
static const ULONG GmuD1VertA[]={0x43CE0000,0,0,0x3F800000,0x44270000,0x43000000,0,0x3F800000};
static const ULONG GmuD1VertB[]={0x43D20000,0,0,0x3F800000,0x44290000,0x43000000,0,0x3F800000};
static const ULONG GmuD1Packet[]={0x70BF8003,0x70014500,0,72,0x70460004,4,0x7001704C,0,0xCAFE0011};
static VOID GmuD1TraceInit(GMU_D1_TRACE* t, const ULONG* Disp)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp); t->Checks=0; t->Prepared=0;
    t->BandMapped=0; t->HoldMs=0; t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
    t->BackupStatus=t->HoldStatus=t->RestoreStatus=STATUS_NOT_FOUND;
    if (Disp!=NULL) { RtlCopyMemory(t->Disp,Disp,sizeof(t->Disp)); }
}
static BOOLEAN GmuD1CanFollow(const GMU_R1_TRACE* P)
{
    return P!=NULL && NT_SUCCESS(P->Cp.Status) && P->Cp.Reason==0 && P->Checks==0x1F &&
           P->Cp.WptrAfter==91 && P->DataAfter[0]==0xCAFE000D && P->DataAfter[1]==0xCAFE000E && P->InsideMatches==64;
}
static NTSTATUS GmuD1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_D1_TRACE* G,HANDLE Diag)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1900); if (!NT_SUCCESS(st)) { return st; }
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1901);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                BOOLEAN previous=C->ShadowBefore==91 && C->WptrBefore==91 && C->Rptr==91;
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
                if (!EpiGmuD1DisplayMatches(G->Disp)) { previous=FALSE; }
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
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1902);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1908);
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
                        G->BandMapped=1;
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
            st=GmuG2Guard(S,Params,Cc,T,C,0x1903);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=0;i<3;++i) { data[17+i]=0xFFFFFFFF; G->DataBefore[i]=data[17+i]; }
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x4500,GmuD1Ib,sizeof(GmuD1Ib));
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x4A00,GmuD1Fs,sizeof(GmuD1Fs));
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x4A80,GmuD1VertA,sizeof(GmuD1VertA));
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x4AA0,GmuD1VertB,sizeof(GmuD1VertB));
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+91,GmuD1Packet,sizeof(GmuD1Packet));
                KeMemoryBarrier();
                RtlCopyMemory(G->Fs,static_cast<UCHAR*>(ring->Va)+0x4A00,sizeof(G->Fs));
                RtlCopyMemory(G->VertA,static_cast<UCHAR*>(ring->Va)+0x4A80,sizeof(G->VertA));
                RtlCopyMemory(G->VertB,static_cast<UCHAR*>(ring->Va)+0x4AA0,sizeof(G->VertB));
                RtlCopyMemory(G->Packet,static_cast<ULONG*>(ring->Va)+91,sizeof(G->Packet)); G->Prepared=1;
                G->IbBadCount=0;
                for (ULONG i=0;i<3;++i) { if (G->DataBefore[i]!=0xFFFFFFFF) { st=STATUS_IO_DEVICE_ERROR; } }
                for (ULONG i=0;i<72;++i)
                {
                    const ULONG v=words[0x4500/4+i];
                    if (v!=GmuD1Ib[i])
                    { ++G->IbBadCount; if (G->IbFirstBad==0xFFFFFFFF) { G->IbFirstBad=i; G->IbBadValue=v; } }
                }
                for (ULONG i=0;i<32;++i) { if (G->Fs[i]!=GmuD1Fs[i]) { st=STATUS_IO_DEVICE_ERROR; } }
                for (ULONG i=0;i<8;++i)
                { if (G->VertA[i]!=GmuD1VertA[i] || G->VertB[i]!=GmuD1VertB[i]) { st=STATUS_IO_DEVICE_ERROR; } }
                for (ULONG i=0;i<9;++i) { if (G->Packet[i]!=GmuD1Packet[i]) { st=STATUS_IO_DEVICE_ERROR; } }
                if (G->IbBadCount!=0) { st=STATUS_IO_DEVICE_ERROR; }
                if (!NT_SUCCESS(st)) { C->Reason=13; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1904);
            if (NT_SUCCESS(st))
            {
                G->MaskAtSubmit=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAtSubmit!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,100); KeMemoryBarrier(); ++C->WptrWrites; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1905);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,100,gpu+0x38,&G->MaskAtSubmit); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1906);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,100,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        volatile ULONG* diagRegs[]={cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,
                                   gpu+0x210,gpu+0x201,cp+0x128,cp+0x129,cp+0x12A,gpu+0x38};
        ULONG* diagValues[]={&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,&G->CpProtect,&G->CpStatus1,
                             &C->RbbmStatus,&C->IntStatus,&G->IbBaseLow,&G->IbBaseHigh,&G->IbRemaining,&G->MaskAfter};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1910+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1920);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<3;++i) { G->DataAfter[i]=data[17+i]; }
        if (G->Prepared)
        {
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (C->ShadowAfter==100 && C->Rptr==100 && C->WptrAfter==100 && !(C->IntStatus&errors) &&
                !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }
            if (G->DataAfter[0]==0xCAFE000F && G->DataAfter[1]==0xCAFE0010 && G->DataAfter[2]==0xCAFE0011) { G->Checks|=4; }
        }
        if (band!=NULL && NT_SUCCESS(G->BackupStatus))
        {
            G->InsideEven=0; G->InsideOdd=0; G->InsideOther=0; G->OutsideChanged=0;
            for (ULONG i=0;i<0x120000/4;++i)
            {
                const ULONG offset=i*4,fb=0x462000+offset,y=fb/4320,x=(fb%4320)/4;
                const ULONG value=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i);
                if (x>=412 && x<668 && y>=1072 && y<1328)
                {
                    if (value==0xFFFF3300) { if (y&1) { ++G->InsideOdd; } else { ++G->InsideEven; } }
                    else { ++G->InsideOther; if (G->InsideFirst==0xFFFFFFFF) { G->InsideFirst=offset; G->InsideValue=value; } }
                }
                else if (value!=backup[i])
                {
                    ++G->OutsideChanged;
                    if (G->OutsideFirst==0xFFFFFFFF) { G->OutsideFirst=offset; G->OutsideOld=backup[i]; G->OutsideNew=value; }
                }
            }
            const ULONG edge[][2]={{411,1072},{412,1072},{667,1072},{668,1072},{412,1071},{412,1327},
                                   {412,1328},{667,1327},{412,1073},{667,1073},{411,1073},{668,1073}};
            for (ULONG i=0;i<12;++i)
            { G->Edge[i]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+(edge[i][1]*4320+edge[i][0]*4-0x462000)/4); }
            if (G->InsideEven==32768 && G->InsideOdd==32768) { G->Checks|=8; }
            if (G->OutsideChanged==0) { G->Checks|=16; }
        }
    }
    KeMemoryBarrier(); G->ScanCount=0; G->ScanDwords=0;
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if (off<100*4 || (off>=0x4500 && off<0x4620) || (off>=0x4A00 && off<0x4AC0) || (off>=0x4000 && off<0x44E8) || (off>=0x4800 && off<0x4920) ||
            (off>=0x4C00 && off<0x5040) || (off>=0x6000 && off<0x6240) || (off>=0x6300 && off<0x6400) ||
            (off>=0x6800 && off<0x6880) || (off>=0x7000 && off<0x7050) ||
            (off>=0x7400 && off<0x7840) || (off>=0x7C00 && off<0x7C40)) { continue; }
        ++G->ScanDwords;
        if (words[off/4]==0xFFFF3300) { ++G->ScanCount; if (G->ScanFirst==0xFFFFFFFF) { G->ScanFirst=off; } }
    }
    ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
    C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
    if (NT_SUCCESS(C->FaultStatus))
    { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    if (band!=NULL && NT_SUCCESS(G->BackupStatus))
    {
        if (C->Attempted)
        {
            C->Status=st;
            NTSTATUS held=GmuStep(Params,0x1930);
            if (NT_SUCCESS(held)) { held=EpiSetValue(Diag,L"GpuGmuD1",REG_BINARY,G,sizeof(*G)); }
            if (NT_SUCCESS(held)) { held=ZwFlushKey(Diag); }
            if (NT_SUCCESS(held))
            {
#ifdef EPI_GMU_HOST_TEST
                KeStallExecutionProcessor(5000000); held=STATUS_SUCCESS;
#else
                if (g_EpiWddmPersistent) { held=STATUS_SUCCESS; }
                else
                {
                    LARGE_INTEGER delay; delay.QuadPart=-50000000;
                    held=KeDelayExecutionThread(KernelMode,FALSE,&delay);
                }
#endif
                if (NT_SUCCESS(held)) { G->HoldMs=5000; }
            }
            G->HoldStatus=held;
            if (NT_SUCCESS(st) && !NT_SUCCESS(held)) { st=held; C->Reason=6; }
        }
        // Restoring display RAM is mandatory even when a breadcrumb or GX prerequisite failed.
        NTSTATUS restored=GmuStep(Params,0x1931);
        for (ULONG i=0;i<0x120000/4;++i) { WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i,backup[i]); }
        KeMemoryBarrier();
        const NTSTATUS verified=GmuStep(Params,0x1932);
        G->RestoreMismatch=0;
        for (ULONG i=0;i<0x120000/4;++i) if (READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i)!=backup[i])
        { ++G->RestoreMismatch; if (G->RestoreFirst==0xFFFFFFFF) { G->RestoreFirst=i*4; } }
        if (NT_SUCCESS(restored) && !NT_SUCCESS(verified)) { restored=verified; }
        if (G->RestoreMismatch==0) { G->Checks|=32; }
        else if (NT_SUCCESS(restored)) { restored=STATUS_IO_DEVICE_ERROR; }
        G->RestoreStatus=restored;
        if (NT_SUCCESS(st) && !NT_SUCCESS(restored)) { st=restored; C->Reason=13; }
    }
    if (band!=NULL) { MmUnmapIoSpace(band,0x120000); }
    if (backup!=NULL) { ExFreePoolWithTag(backup,EPI_GMU_TAG); }
    if (NT_SUCCESS(st) && G->Checks!=0x3F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<2;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
