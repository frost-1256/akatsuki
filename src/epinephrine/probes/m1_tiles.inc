// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// M-1 keeps all diagnostics in the pooled boot traces; immutable command tables use no kernel stack.
#include "../epi_gmu_m1_table.inc"
struct GMU_M1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG WChecks,WReason,CcuBefore,CcuAfter,RbCntlLive;
    ULONG TileData[12],FlushData[2],Data42,TilesDone,WaitUs,ElapsedMs;
    ULONG RingBad,RingFirst,RingValue,RingExpected,OutsideRingBad,OutsideRingFirst,OutsideRingOld,OutsideRingNew;
    ULONG SqGood[2],SqBad,SqFirst,SqValue,SqExpected;
    ULONG ClearGood,ClearBad,ClearFirst,ClearValue;
    ULONG BoxGood,BoxBad,BoxFirst,BoxValue,BoxOld;
    ULONG OutsideChanged,OutsideFirst,OutsideOld,OutsideNew,TileBad[12],Sample[24];
    ULONG CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAfter,ScanCount,ScanFirst,ScanDwords;
    ULONG RestoreMismatch,RestoreFirst,HoldMs,Checks,Prepared;
    NTSTATUS BackupStatus,HoldStatus,RestoreStatus;
};
static_assert(sizeof(GMU_M1_TRACE)==600,"M-1 diagnostic ABI");
static VOID GmuM1TraceInit(GMU_M1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp);
    t->TilesDone=0; t->HoldMs=0; t->Checks=0; t->Prepared=0;
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
    t->BackupStatus=t->HoldStatus=t->RestoreStatus=STATUS_NOT_FOUND;
}
static BOOLEAN GmuM1CanFollow(const GMU_W1_TRACE* W)
{
    return W!=NULL && NT_SUCCESS(W->Cp.Status) && W->Cp.Reason==0 && W->Checks==0x3F &&
        W->PubsDone==650 && W->PacketsDone==1000 && W->Cp.Rptr==3095 && W->Cp.WptrAfter==3095 && W->Cp.ShadowAfter==3095 &&
        W->DataAfter[3]==0xB10003E7 && W->RestoreMismatch==0 && NT_SUCCESS(W->RestoreStatus);
}
static BOOLEAN GmuM1Pointer(GMU_M1_TRACE* G,ULONG Value)
{
    if (Value>=4096) { G->Cp.Reason=18; return FALSE; }
    return TRUE;
}
static BOOLEAN GmuM1Pointers(GMU_M1_TRACE* G)
{
    return GmuM1Pointer(G,G->Cp.Rptr) && GmuM1Pointer(G,G->Cp.ShadowAfter);
}
static ULONG GmuM1OutsideExpected(ULONG Offset,ULONG Old)
{
    for (ULONG j=0;j<RTL_NUMBER_OF(GmuM1Ibs);++j)
    {
        const GMU_M1_IB* ib=&GmuM1Ibs[j];
        if (Offset>=ib->Offset && Offset<ib->Offset+4*ib->Count) { return ib->Words[(Offset-ib->Offset)/4]; }
    }
    if (Offset>=0x7078 && Offset<0x70A8) { return 0xB2000000UL|((Offset-0x7078)/4); }
    if (Offset==0x70A8) { return 0xCAFE001A; }
    if (Offset==0x70AC) { return 0xB2000100; }
    if (Offset==0x70B0) { return 0xB2000101; }
    return Old;
}
static NTSTATUS GmuM1Wait(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_M1_TRACE* G,
                         volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,volatile ULONG* Data,
                         ULONGLONG Begin)
{
    GMU_G2_TRACE* C=&G->Cp;
    // Check RPTR before every AHB retry too; do not hide a size mismatch inside the 2-ms retry loop.
    for (ULONG retry=0;;++retry)
    {
        if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
        G->MaskAfter=READ_REGISTER_ULONG(Gpu+0x38);
        if (G->MaskAfter) { C->Reason=15; return STATUS_INVALID_DEVICE_STATE; }
        KeMemoryBarrier(); C->ShadowAfter=*Shadow; C->Rptr=READ_REGISTER_ULONG(Cp+6);
        if (!GmuM1Pointers(G)) { return STATUS_IO_DEVICE_ERROR; }
        C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        if (retry) { WRITE_REGISTER_ULONG(Cp+7,3272); KeMemoryBarrier(); ++C->WptrWrites; }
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
        if (!GmuM1Pointers(G)) { return STATUS_IO_DEVICE_ERROR; }
        C->WptrAfter=READ_REGISTER_ULONG(Cp+7); C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
        C->RbbmStatus=READ_REGISTER_ULONG(Gpu+0x210); C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        G->IbRemaining=READ_REGISTER_ULONG(Cp+0x12A);
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        if (KeQueryInterruptTime()-Begin>=1000000) { C->Reason=16; return STATUS_IO_TIMEOUT; }
        const BOOLEAN idle= (!(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23)) && G->IbRemaining==0);
        if (Data[42]==0xCAFE001A && C->Rptr==3272 && C->WptrAfter==3272 && C->ShadowAfter==3272 && idle)
        { return STATUS_SUCCESS; }
        KeStallExecutionProcessor(100);
    }
}
static NTSTATUS GmuM1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_M1_TRACE* G,HANDLE Diag,const GMU_D1_TRACE* D)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1E00); if (!NT_SUCCESS(st)) { return st; }
    if (G->WChecks!=0x3F || G->WReason!=0) { C->Reason=8; return STATUS_INVALID_DEVICE_STATE; }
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1E01);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                C->ShadowAfter=C->ShadowBefore; C->WptrAfter=C->WptrBefore;
                if (!GmuM1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; }
                if (NT_SUCCESS(st)) { G->RbCntlLive=READ_REGISTER_ULONG(cp+2); }
                BOOLEAN previous=C->ShadowBefore==3095 && C->WptrBefore==3095 && C->Rptr==3095;
                if (NT_SUCCESS(st)) { G->CcuBefore=READ_REGISTER_ULONG(ccu); }
                if (G->RbCntlLive!=0x20B || G->CcuBefore!=0x10000000 || data[29]!=0xB10003E7) { previous=FALSE; }
                for (ULONG i=0;i<4096;++i) { if (words[i]!=GmuW1Expected(i)) { previous=FALSE; } }
                for (ULONG i=0;i<107;++i) { if (words[0x6400/4+i]!=GmuT1Ib[i]) { previous=FALSE; } }
                for (ULONG off=0x6880;off<0x6E00;off+=4)
                    { if (words[off/4]!=GmuT1Word(off)) { previous=FALSE; } }
                if (!(D!=NULL && EpiGmuD1DisplayMatches(D->Disp))) { previous=FALSE; }
                GMU_REGION* ext=GmuFind(S,0x71000000,0x120000);
                if (ext==NULL || !ext->External || !ext->Mapped || ext->Pa.QuadPart!=0xE1462000 ||
                    ext->Size!=0x120000 || ext->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE)) { previous=FALSE; }
                // These are unused W-1 ranges; never overwrite an unexpected earlier resource.
                for (ULONG off=0x5B80;off<0x5EC0;off+=4) { if (words[off/4]!=0) { previous=FALSE; } }
                for (ULONG off=0x7078;off<0x70B4;off+=4) { if (words[off/4]!=0) { previous=FALSE; } }
                for (ULONG off=0x7840;off<0x7B40;off+=4) { if (words[off/4]!=0) { previous=FALSE; } }
                if (NT_SUCCESS(st) && !previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
                if (NT_SUCCESS(st)) { G->Checks|=1; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1E02);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1E08);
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
            st=GmuG2Guard(S,Params,Cc,T,C,0x1E03);
            if (NT_SUCCESS(st))
            {
                for (ULONG j=0;j<RTL_NUMBER_OF(GmuM1Ibs);++j)
                {
                    const GMU_M1_IB* ib=&GmuM1Ibs[j];
                    RtlCopyMemory(const_cast<ULONG*>(words+ib->Offset/4),ib->Words,ib->Count*4);
                }
                for (ULONG i=30;i<=44;++i) { data[i]=0xFFFFFFFF; }
                for (ULONG i=0;i<177;++i) { words[3095+i]=GmuM1Packet[i]; }
                KeMemoryBarrier(); G->Prepared=1;
                for (ULONG j=0;j<RTL_NUMBER_OF(GmuM1Ibs);++j)
                {
                    const GMU_M1_IB* ib=&GmuM1Ibs[j];
                    for (ULONG i=0;i<ib->Count;++i)
                        { if (words[ib->Offset/4+i]!=ib->Words[i]) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; } }
                }
                for (ULONG i=30;i<=44;++i) { if (data[i]!=0xFFFFFFFF) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; } }
                for (ULONG i=0;i<177;++i)
                    { if (words[3095+i]!=GmuM1Packet[i]) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; } }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1E04);
            if (NT_SUCCESS(st))
            {
                G->MaskAfter=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAfter) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            }
            if (NT_SUCCESS(st))
            {
                KeMemoryBarrier();
                const ULONGLONG begin=KeQueryInterruptTime();
                C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,3272); KeMemoryBarrier(); ++C->WptrWrites;
                st=GmuM1Wait(S,Cc,T,G,cp,gpu,rptr,data,begin);
                const ULONGLONG end=KeQueryInterruptTime();
                G->WaitUs=static_cast<ULONG>((end-begin+9)/10);
                G->ElapsedMs=static_cast<ULONG>((end-begin)/10000);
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
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1E10+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
            if (i==0)
            {
                KeMemoryBarrier(); C->ShadowAfter=*rptr;
                if (!GmuM1Pointers(G)) { st=STATUS_IO_DEVICE_ERROR; break; }
            }
        }
        if (!NT_SUCCESS(st) && C->Reason!=18) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1E20);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        if (!GmuM1Pointer(G,C->ShadowAfter)) { st=STATUS_IO_DEVICE_ERROR; }
        for (ULONG i=0;i<12;++i) { G->TileData[i]=data[30+i]; }
        G->TilesDone=0;
        while (G->TilesDone<12 && G->TileData[G->TilesDone]==(0xB2000000UL|G->TilesDone)) { ++G->TilesDone; }
        G->FlushData[0]=data[43]; G->FlushData[1]=data[44]; G->Data42=data[42];
        const ULONG ccuReason=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1E1C);
        if (NT_SUCCESS(sampled) && ccuReason!=18) { G->CcuAfter=READ_REGISTER_ULONG(ccu); }
        if (!NT_SUCCESS(st)) { C->Reason=ccuReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        if (G->Prepared)
        {
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (G->TilesDone==12 && G->FlushData[0]==0xB2000100 && G->FlushData[1]==0xB2000101 &&
                G->Data42==0xCAFE001A && G->CcuAfter==0x10000000 && G->IbRemaining==0 &&
                C->ShadowAfter==3272 && C->Rptr==3272 && C->WptrAfter==3272 && !(C->IntStatus&errors) &&
                !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }

        }
        if (band!=NULL && NT_SUCCESS(G->BackupStatus))
        {
            G->RingBad=0; G->OutsideRingBad=0;
            for (ULONG i=0;i<4096;++i)
            {
                const ULONG expected=i>=3095 && i<3272 ? GmuM1Packet[i-3095] : GmuW1Expected(i),value=words[i];
                if (value!=expected)
                { ++G->RingBad; if (G->RingFirst==0xFFFFFFFF) { G->RingFirst=i; G->RingValue=value; G->RingExpected=expected; } }
            }
            for (ULONG off=0x4000;off<0x8000;off+=4)
            {
                const ULONG old=GmuM1OutsideExpected(off,backup[0x120000/4+(off-0x4000)/4]),value=words[off/4];
                if (old!=value)
                { ++G->OutsideRingBad; if (G->OutsideRingFirst==0xFFFFFFFF) { G->OutsideRingFirst=off; G->OutsideRingOld=old; G->OutsideRingNew=value; } }
            }
            if (G->RingBad==0 && G->OutsideRingBad==0) { G->Checks|=4; }
            G->SqGood[0]=G->SqGood[1]=G->SqBad=0;
            G->ClearGood=G->ClearBad=G->BoxGood=G->BoxBad=G->OutsideChanged=0;
            for (ULONG k=0;k<12;++k) { G->TileBad[k]=0; }
            for (ULONG i=0;i<0x120000/4;++i)
            {
                const ULONG offset=i*4,fb=0x462000+offset,y=fb/4320,x=(fb%4320)/4,parity=y&1;
                const ULONG value=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i);
                const BOOLEAN row=y>=1072 && y<1328;
                const ULONG v=row ? (y-1072)/2 : 0;
                BOOLEAN bad=FALSE;
                if (row && x>=460 && x<620 && v>=24 && v<104)
                {
                    const ULONG expected=GmuT1Texel((x-460)/20,(v-24)/10);
                    if (value==expected) { ++G->SqGood[parity]; }
                    else
                    {
                        bad=TRUE; ++G->SqBad;
                        if (G->SqFirst==0xFFFFFFFF) { G->SqFirst=offset; G->SqValue=value; G->SqExpected=expected; }
                    }
                }
                else if (row && parity==0 && x>=400 && x<672)
                {
                    if (value==0xFF2E5A8C) { ++G->ClearGood; }
                    else { bad=TRUE; ++G->ClearBad; if (G->ClearFirst==0xFFFFFFFF) { G->ClearFirst=offset; G->ClearValue=value; } }
                }
                else if (row && parity==1 && x>=412 && x<668)
                {
                    if (value==backup[i]) { ++G->BoxGood; }
                    else { bad=TRUE; ++G->BoxBad; if (G->BoxFirst==0xFFFFFFFF) { G->BoxFirst=offset; G->BoxValue=value; G->BoxOld=backup[i]; } }
                }
                else if (value!=backup[i])
                {
                    bad=TRUE; ++G->OutsideChanged;
                    if (G->OutsideFirst==0xFFFFFFFF) { G->OutsideFirst=offset; G->OutsideOld=backup[i]; G->OutsideNew=value; }
                }
                const ULONG tx=(x+8*parity)/128;
                if (bad && row && tx>=3 && tx<=5) { ++G->TileBad[parity*6+(v/64)*3+tx-3]; }
            }
            const ULONG sample[][2]={{470,29},{610,29},{610,99},{470,99},{530,59},{550,74},{479,33},{480,34},{414,2},{665,125},{404,2},{668,125}};
            for (ULONG i=0;i<12;++i) for (ULONG parity=0;parity<2;++parity)
            { G->Sample[i*2+parity]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+((1072+sample[i][1]*2+parity)*4320+sample[i][0]*4-0x462000)/4); }
            if (G->SqGood[0]==12800 && G->SqGood[1]==12800) { G->Checks|=8; }
            if (G->ClearGood==22016 && G->BoxGood==19968 && G->OutsideChanged==0) { G->Checks|=16; }
        }
    }
    KeMemoryBarrier(); G->ScanCount=0; G->ScanDwords=0;
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if ((off>=0x5B80 && off<0x5EC0) || (off>=0x7078 && off<0x70B4) || (off>=0x7840 && off<0x7B40) || off<0x4000 || (off>=0x5600 && off<0x5B80) || (off>=0x6400 && off<0x6800) || (off>=0x6880 && off<0x6E00) || (off>=0x5100 && off<0x52CC) || (off>=0x5400 && off<0x5560) || (off>=0x4500 && off<0x4620) || (off>=0x4A00 && off<0x4AC0) || (off>=0x4000 && off<0x44E8) || (off>=0x4800 && off<0x4920) ||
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
            NTSTATUS held=GmuStep(Params,0x1E30);
            if (NT_SUCCESS(held)) { held=EpiSetValue(Diag,L"GpuGmuM1",REG_BINARY,G,sizeof(*G)); }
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
        NTSTATUS restored=GmuStep(Params,0x1E31);
        for (ULONG i=0;i<0x120000/4;++i) { WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i,backup[i]); }
        KeMemoryBarrier();
        const NTSTATUS verified=GmuStep(Params,0x1E32);
        G->RestoreMismatch=0;
        for (ULONG i=0;i<0x120000/4;++i) if (READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i)!=backup[i])
        { ++G->RestoreMismatch; if (G->RestoreFirst==0xFFFFFFFF) { G->RestoreFirst=i*4; } }
        if (NT_SUCCESS(restored) && !NT_SUCCESS(verified)) { restored=verified; }
        if (G->RestoreMismatch==0) { G->Checks|=32; }
        else if (NT_SUCCESS(restored)) { restored=STATUS_IO_DEVICE_ERROR; }
        G->RestoreStatus=restored;
        if (NT_SUCCESS(st) && !NT_SUCCESS(restored)) { st=restored; C->Reason=13; }
    }
    GmuCleanupStep(Params,0x1E33,&st,&C->Reason); // restore/verify finished
    if (band!=NULL) { MmUnmapIoSpace(band,0x120000); }
    GmuCleanupStep(Params,0x1E34,&st,&C->Reason); // framebuffer unmapped
    if (backup!=NULL) { ExFreePoolWithTag(backup,EPI_GMU_TAG); }
    GmuCleanupStep(Params,0x1E35,&st,&C->Reason); // backup freed
    if (NT_SUCCESS(st) && G->Checks!=0x3F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<3;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
