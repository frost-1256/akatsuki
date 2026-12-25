// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_A1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG VChecks,VReason,IbBadCount,IbFirstBad,IbBadValue;
    ULONG FramesDone,FailFrame,FailData25,FailRptr,FailWptr,FenceMaxUs,FenceTotalUs,ElapsedMs;
    ULONG SqGoodEven,SqGoodOdd,SqBad,SqFirst,SqValue,SqExpected;
    ULONG BgGoodEven,BgGoodOdd,BgBad,BgFirst,BgValue,MaxErr[3],OutsideChanged,OutsideFirst,OutsideOld,OutsideNew,Sample[18];
    ULONG DataAfter[3],CpInterrupt,CpProtect,CpStatus1,IbBaseLow,IbBaseHigh,IbRemaining;
    NTSTATUS GlobalStatus[2];
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAfter,ScanCount,ScanFirst,ScanDwords;
    ULONG RestoreMismatch,RestoreFirst,HoldMs,Checks,Prepared;
    NTSTATUS BackupStatus,HoldStatus,RestoreStatus;
};
static_assert(sizeof(GMU_A1_TRACE)==464,"A-1 diagnostic ABI");
static const ULONG GmuA1Frames=241,GmuA1WptrEnd=109+9*GmuA1Frames;
static_assert(GmuA1WptrEnd==2278 && GmuA1WptrEnd<4096,"A-1 must never wrap into the IB region");
#include "../epi_gmu_a1_table.inc"
static_assert(sizeof(GmuA1Table)==120*12*sizeof(ULONG),"A-1 rotation table size");
static const ULONG GmuA1Ib[]={
    0x70460001,0x00000031,0x70268000,0x4080F002,0x0000019C,0x007F029B,0x48840A02,0x0000019C,
    0x007F029B,0x4880B002,0x0000019C,0x007F029B,0x40A01004,0x70015800,0x00000000,0x00000180,
    0x00000020,0x40882304,0x00000087,0x00000000,0x71008A00,0x00000000,0x70388003,0x00000084,
    0x00000001,0x0000000C,0x70460004,0x0000001D,0x7001705C,0x00000000,0xCAFE0015,0x70268000,
    0x4080F002,0x000001A4,0x007F02A3,0x48840A02,0x000001A4,0x007F02A3,0x4880B002,0x000001A4,
    0x007F02A3,0x40A01004,0x70015A00,0x00000000,0x00000180,0x00000020,0x40882304,0x00000087,
    0x00000000,0x71009AC0,0x00000000,0x70388003,0x00000084,0x00000001,0x0000000C,0x70460004,
    0x0000001D,0x70017060,0x00000000,0xCAFE0016,0x70268000,
};
static_assert(sizeof(GmuA1Ib)==61*sizeof(ULONG),"A-1 IB length");
static const ULONG GmuA1Packet[]={0x70BF8003,0x70015600,0,61,0x70460004,4,0x70017064,0};
static ULONG GmuA1VertexWord(ULONG Angle,BOOLEAN PassB,ULONG Index)
{
    static const ULONG order[]={0,1,2,0,2,3};
    static const ULONG bg[4][3]={{0x43CE0000,0x43D20000,0},{0x44270000,0x44290000,0},
        {0x44270000,0x44290000,0x43000000},{0x43CE0000,0x43D20000,0x43000000}};
    static const ULONG color[4][4]={{0,0,0x3F800000,0x3F800000},{0,0x3F800000,0,0x3F800000},
        {0x3F800000,0,0,0x3F800000},{0x3F800000,0x3F800000,0x3F800000,0x3F800000}};
    const ULONG vertex=Index/8,component=Index%8,corner=order[vertex%6];
    if (component==2) { return 0; }
    if (component==3 || component==7) { return 0x3F800000; }
    if (component>=4) { return vertex<6 ? 0x3E000000 : color[corner][component-4]; }
    if (vertex<6) { return bg[corner][component==1 ? 2 : (PassB ? 1 : 0)]; }
    return GmuA1Table[Angle][corner*3+(component==1 ? 2 : (PassB ? 1 : 0))];
}
static NTSTATUS GmuA1Vertices(volatile ULONG* Words,ULONG Angle,BOOLEAN Initial)
{
    for (ULONG pass=0;pass<2;++pass)
    {
        volatile ULONG* vb=Words+(pass ? 0x5A00 : 0x5800)/4;
        for (ULONG i=Initial ? 0 : 48;i<96;++i) { vb[i]=GmuA1VertexWord(Angle,pass!=0,i); }
    }
    KeMemoryBarrier();
    for (ULONG pass=0;pass<2;++pass)
    {
        volatile ULONG* vb=Words+(pass ? 0x5A00 : 0x5800)/4;
        for (ULONG i=0;i<96;++i) if (vb[i]!=GmuA1VertexWord(Angle,pass!=0,i)) { return STATUS_IO_DEVICE_ERROR; }
    }
    return STATUS_SUCCESS;
}
static ULONG GmuA1Expected(ULONG Column,ULONG ViewRow)
{
    // Both final triangles have doubled-coordinate area 51200. Their red/blue weights coincide;
    // green is the absolute difference across the diagonal (the other corners are red/blue/white).
    const LONG u=static_cast<LONG>(Column)*2+1-920,t=static_cast<LONG>(ViewRow)*2+1-48;
    const LONG diagonal=160*u-320*t;
    const ULONG r=static_cast<ULONG>((510*(51200-160*u)+51200)/102400);
    const ULONG g=static_cast<ULONG>((510*(diagonal<0 ? -diagonal : diagonal)+51200)/102400);
    const ULONG b=static_cast<ULONG>((510*(320*t)+51200)/102400);
    return 0xFF000000UL|(r<<16)|(g<<8)|b;
}
static NTSTATUS GmuA1Pause(ULONG Milliseconds)
{
#ifdef EPI_GMU_HOST_TEST
    KeStallExecutionProcessor(static_cast<int>(Milliseconds*1000)); return STATUS_SUCCESS;
#else
    if (g_EpiWddmPersistent) { return STATUS_SUCCESS; }
    LARGE_INTEGER interval; interval.QuadPart=-static_cast<LONGLONG>(Milliseconds)*10000;
    return KeDelayExecutionThread(KernelMode,FALSE,&interval);
#endif
}
static VOID GmuA1TraceInit(GMU_A1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp);
    t->FramesDone=0; t->FenceMaxUs=0; t->FenceTotalUs=0; t->ElapsedMs=0; t->HoldMs=0; t->Checks=0; t->Prepared=0;
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND;
    t->BackupStatus=t->HoldStatus=t->RestoreStatus=STATUS_NOT_FOUND;
}
static BOOLEAN GmuA1CanFollow(const GMU_V1_TRACE* V)
{
    return V!=NULL && NT_SUCCESS(V->Cp.Status) && V->Cp.Reason==0 && V->Checks==0x3F && V->Cp.WptrAfter==109 &&
           V->DataAfter[0]==0xCAFE0012 && V->DataAfter[1]==0xCAFE0013 && V->DataAfter[2]==0xCAFE0014 &&
           V->RestoreMismatch==0 && NT_SUCCESS(V->RestoreStatus);
}
static ULONGLONG GmuA1Now()
{
#ifdef EPI_GMU_HOST_TEST
    return KeQueryInterruptTime();
#else
    ULONGLONG qpc=0;
    return KeQueryInterruptTimePrecise(&qpc);
#endif
}
static const ULONG GmuA1FrameLimitUs=100000; // per WPTR publication, never the whole 241-frame run
static ULONG GmuA1Us(ULONGLONG Ticks)
{
    const ULONGLONG us=Ticks/10+(Ticks%10 ? 1 : 0);
    return us>0xFFFFFFFFULL ? 0xFFFFFFFFUL : static_cast<ULONG>(us);
}
static NTSTATUS GmuA1FrameWait(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_A1_TRACE* G,
                               volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,
                               volatile ULONG* Data,ULONG Frame,ULONGLONG Begin)
{
    GMU_G2_TRACE* C=&G->Cp; const ULONG target=109+9*(Frame+1);
    NTSTATUS st=GmuCpFenceWait(S,Cc,T,C,Cp+7,target,Gpu+0x38,&G->MaskAfter);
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
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        const BOOLEAN idle=Frame+1<GmuA1Frames || (!(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23)));
        if (Data[25]==(0xA1000000UL|Frame) && C->Rptr==target && C->WptrAfter==target && C->ShadowAfter==target && idle)
        { return STATUS_SUCCESS; }
        // A completed fence wins over a late owner observation (e.g. thread
        // descheduling). Error checks above still take precedence. Only an
        // incomplete frame consumes the per-publication 100 ms budget.
        if (GmuA1Now()-Begin>=static_cast<ULONGLONG>(GmuA1FrameLimitUs)*10)
        { C->Reason=16; return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(100);
    }
}
static NTSTATUS GmuA1Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_A1_TRACE* G,HANDLE Diag,const GMU_D1_TRACE* D)
{
    GMU_G2_TRACE* C=&G->Cp;
    GMU_A1_TIMING* timing=&S->A1Timing;
    RtlZeroMemory(timing,sizeof(*timing)); timing->Version=1; timing->Bytes=sizeof(*timing);
    timing->FrameLimitUs=GmuA1FrameLimitUs; timing->Frame=timing->FailFrame=0xFFFFFFFF;
    EpiSetValue(Diag,L"GpuGmuA1Timing",REG_BINARY,timing,sizeof(*timing));
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1B00); if (!NT_SUCCESS(st)) { return st; }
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
        st=GmuG2Guard(S,Params,Cc,T,C,0x1B01);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                C->Rptr=READ_REGISTER_ULONG(cp+6);
                BOOLEAN previous=C->ShadowBefore==109 && C->WptrBefore==109 && C->Rptr==109;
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
                if (data[20]!=0xCAFE0012 || data[21]!=0xCAFE0013 || data[22]!=0xCAFE0014) { previous=FALSE; }
                for (ULONG i=0;i<9;++i) { if (words[100+i]!=GmuV1Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<115;++i) { if (words[0x5100/4+i]!=GmuV1Ib[i]) { previous=FALSE; } }
                for (ULONG i=0;i<32;++i) { if (words[0x5400/4+i]!=GmuV1Fs[i]) { previous=FALSE; } }
                for (ULONG i=0;i<24;++i)
                { if (words[0x5480/4+i]!=GmuV1VertA[i] || words[0x5500/4+i]!=GmuV1VertB[i]) { previous=FALSE; } }
                for (ULONG i=109;i<GmuA1WptrEnd;++i) { if (words[i]!=0) { previous=FALSE; } }
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1B02);
            if (NT_SUCCESS(st)) { G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1B08);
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
            st=GmuG2Guard(S,Params,Cc,T,C,0x1B03);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=0;i<3;++i) { data[23+i]=0xFFFFFFFF; }
                RtlCopyMemory(static_cast<UCHAR*>(ring->Va)+0x5600,GmuA1Ib,sizeof(GmuA1Ib));
                st=GmuA1Vertices(words,0,TRUE); KeMemoryBarrier(); G->Prepared=1; G->IbBadCount=0;
                for (ULONG i=0;i<61;++i)
                {
                    const ULONG value=words[0x5600/4+i];
                    if (value!=GmuA1Ib[i])
                    { ++G->IbBadCount; if (G->IbFirstBad==0xFFFFFFFF) { G->IbFirstBad=i; G->IbBadValue=value; } }
                }
                for (ULONG i=0;i<3;++i) { if (data[23+i]!=0xFFFFFFFF) { st=STATUS_IO_DEVICE_ERROR; } }
                if (G->IbBadCount) { st=STATUS_IO_DEVICE_ERROR; }
                if (!NT_SUCCESS(st)) { C->Reason=13; }
            }
        }
        if (NT_SUCCESS(st))
        {
            C->ShadowAfter=C->ShadowBefore; C->WptrAfter=C->WptrBefore;
            ULONGLONG firstPublish=0;
            for (ULONG f=0;f<GmuA1Frames;++f)
            {
                timing->Frame=f; timing->FrameWaitUs=0;
                // Only coarse progress writes; never flush the registry inside a frame's fence wait.
                if ((f%16)==0) { st=GmuG2Guard(S,Params,Cc,T,C,0x1B40+f/16); }
                else if (!GmuG2Live(S,Cc,T,C)) { st=STATUS_INVALID_DEVICE_STATE; }
                if (NT_SUCCESS(st))
                {
                    G->MaskAfter=READ_REGISTER_ULONG(gpu+0x38);
                    if (G->MaskAfter!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                }
                if (NT_SUCCESS(st) && f!=0)
                { st=GmuA1Vertices(words,f%120,FALSE); if (!NT_SUCCESS(st)) { C->Reason=13; } }
                if (NT_SUCCESS(st))
                {
                    KeMemoryBarrier();
                    for (ULONG i=0;i<9;++i) { words[109+9*f+i]=i<8 ? GmuA1Packet[i] : (0xA1000000UL|f); }
                    KeMemoryBarrier();
                    for (ULONG i=0;i<9;++i) if (words[109+9*f+i]!=(i<8 ? GmuA1Packet[i] : (0xA1000000UL|f)))
                    { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
                }
                if (NT_SUCCESS(st))
                {
                    const ULONGLONG begin=GmuA1Now();
                    if (!C->Attempted) { firstPublish=begin; }
                    C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,109+9*(f+1)); KeMemoryBarrier(); ++C->WptrWrites;
                    st=GmuA1FrameWait(S,Cc,T,G,cp,gpu,rptr,data,f,begin);
                    const ULONGLONG end=GmuA1Now();
                    const ULONG us=GmuA1Us(end-begin);
                    if (us>G->FenceMaxUs) { G->FenceMaxUs=us; } G->FenceTotalUs+=us;
                    G->ElapsedMs=static_cast<ULONG>((end-firstPublish)/10000);
                    timing->ElapsedUs=GmuA1Us(end-firstPublish); timing->FrameWaitUs=us;
                    if (us>timing->FrameMaxWaitUs) { timing->FrameMaxWaitUs=us; }
                    if (NT_SUCCESS(st)) { ++G->FramesDone; }
                }
                if (!NT_SUCCESS(st))
                {
                    timing->FailFrame=f;
                    timing->ElapsedUs=C->Attempted ? GmuA1Us(GmuA1Now()-firstPublish) : 0;
                    G->ElapsedMs=timing->ElapsedUs/1000;
                    if (C->Reason==16) { ++timing->Timeouts; }
                    G->FailFrame=f; G->FailData25=data[25]; G->FailRptr=C->Rptr; G->FailWptr=C->WptrAfter; break;
                }
                st=GmuA1Pause(16);
                if (!NT_SUCCESS(st))
                {
                    timing->FailFrame=f;
                    timing->ElapsedUs=GmuA1Us(GmuA1Now()-firstPublish); G->ElapsedMs=timing->ElapsedUs/1000;
                    C->Reason=17; G->FailFrame=f; G->FailData25=data[25]; G->FailRptr=C->Rptr; G->FailWptr=C->WptrAfter; break;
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
            sampled=GmuG2Guard(S,Params,Cc,T,C,0x1B10+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        const ULONG prior=C->Reason;
        sampled=GmuG2Guard(S,Params,Cc,T,C,0x1B20);
        if (NT_SUCCESS(sampled)) { G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter); }
        if (!NT_SUCCESS(st)) { C->Reason=prior; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<3;++i) { G->DataAfter[i]=data[23+i]; }
        if (G->Prepared)
        {
            const ULONG errors=(1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24);
            if (G->FramesDone==GmuA1Frames && data[25]==0xA10000F0 && C->ShadowAfter==GmuA1WptrEnd && C->Rptr==GmuA1WptrEnd && C->WptrAfter==GmuA1WptrEnd && !(C->IntStatus&errors) &&
                !(C->RbbmStatus&~1UL) && !(C->CxBusy&(1UL<<23))) { G->Checks|=2; }
            if (G->DataAfter[0]==0xCAFE0015 && G->DataAfter[1]==0xCAFE0016) { G->Checks|=4; }
        }
        if (band!=NULL && NT_SUCCESS(G->BackupStatus))
        {
            G->SqGoodEven=0; G->SqGoodOdd=0; G->SqBad=0; G->BgGoodEven=0; G->BgGoodOdd=0; G->BgBad=0; G->OutsideChanged=0;
            for (ULONG i=0;i<3;++i) { G->MaxErr[i]=0; }
            for (ULONG i=0;i<0x120000/4;++i)
            {
                const ULONG offset=i*4,fb=0x462000+offset,y=fb/4320,x=(fb%4320)/4;
                const ULONG value=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i);
                if (x>=412 && x<668 && y>=1072 && y<1328)
                {
                    const ULONG v=(y-1072)/2;
                    if (x>=461 && x<=618 && v>=25 && v<=102)
                    {
                        const ULONG expected=GmuA1Expected(x,v);
                        if (GmuV1WithinTolerance(value,expected,G->MaxErr))
                        { if (y&1) { ++G->SqGoodOdd; } else { ++G->SqGoodEven; } }
                        else
                        { ++G->SqBad; if (G->SqFirst==0xFFFFFFFF) { G->SqFirst=offset; G->SqValue=value; G->SqExpected=expected; } }
                    }
                    else if (x<=458 || x>=621 || v<=22 || v>=105)
                    {
                        if (GmuV1WithinTolerance(value,0xFF202020,G->MaxErr))
                        { if (y&1) { ++G->BgGoodOdd; } else { ++G->BgGoodEven; } }
                        else { ++G->BgBad; if (G->BgFirst==0xFFFFFFFF) { G->BgFirst=offset; G->BgValue=value; } }
                    }
                }
                else if (value!=backup[i])
                {
                    ++G->OutsideChanged;
                    if (G->OutsideFirst==0xFFFFFFFF) { G->OutsideFirst=offset; G->OutsideOld=backup[i]; G->OutsideNew=value; }
                }
            }
            const ULONG sample[][2]={{540,64},{463,27},{616,27},{616,100},{463,100},{500,44},{580,84},{414,2},{665,125}};
            for (ULONG i=0;i<9;++i) for (ULONG parity=0;parity<2;++parity)
            { G->Sample[i*2+parity]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+((1072+sample[i][1]*2+parity)*4320+sample[i][0]*4-0x462000)/4); }
            if (G->SqGoodEven==12324 && G->SqGoodOdd==12324) { G->Checks|=8; }
            if (G->BgGoodEven==19484 && G->BgGoodOdd==19484 && G->OutsideChanged==0) { G->Checks|=16; }
        }
    }
    KeMemoryBarrier(); G->ScanCount=0; G->ScanDwords=0;
    for (ULONG off=0;off<0x8000;off+=4)
    {
        if (off<GmuA1WptrEnd*4 || (off>=0x5600 && off<0x5B80) || (off>=0x5100 && off<0x52CC) || (off>=0x5400 && off<0x5560) || (off>=0x4500 && off<0x4620) || (off>=0x4A00 && off<0x4AC0) || (off>=0x4000 && off<0x44E8) || (off>=0x4800 && off<0x4920) ||
            (off>=0x4C00 && off<0x5040) || (off>=0x6000 && off<0x6240) || (off>=0x6300 && off<0x6400) ||
            (off>=0x6800 && off<0x6880) || (off>=0x7000 && off<0x7068) ||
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
        if (C->Attempted && G->FramesDone==GmuA1Frames && NT_SUCCESS(st))
        {
            C->Status=st;
            NTSTATUS held=GmuStep(Params,0x1B30);
            if (NT_SUCCESS(held)) { held=EpiSetValue(Diag,L"GpuGmuA1",REG_BINARY,G,sizeof(*G)); }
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
        NTSTATUS restored=GmuStep(Params,0x1B31);
        for (ULONG i=0;i<0x120000/4;++i) { WRITE_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i,backup[i]); }
        KeMemoryBarrier();
        const NTSTATUS verified=GmuStep(Params,0x1B32);
        G->RestoreMismatch=0;
        for (ULONG i=0;i<0x120000/4;++i) if (READ_REGISTER_ULONG(static_cast<volatile ULONG*>(band)+i)!=backup[i])
        { ++G->RestoreMismatch; if (G->RestoreFirst==0xFFFFFFFF) { G->RestoreFirst=i*4; } }
        if (NT_SUCCESS(restored) && !NT_SUCCESS(verified)) { restored=verified; }
        if (G->RestoreMismatch==0) { G->Checks|=32; }
        else if (NT_SUCCESS(restored)) { restored=STATUS_IO_DEVICE_ERROR; }
        G->RestoreStatus=restored;
        if (NT_SUCCESS(st) && !NT_SUCCESS(restored)) { st=restored; C->Reason=13; }
    }
    GmuCleanupStep(Params,0x1B33,&st,&C->Reason); // restore/verify finished
    if (band!=NULL) { MmUnmapIoSpace(band,0x120000); }
    GmuCleanupStep(Params,0x1B34,&st,&C->Reason); // framebuffer unmapped
    if (backup!=NULL) { ExFreePoolWithTag(backup,EPI_GMU_TAG); }
    GmuCleanupStep(Params,0x1B35,&st,&C->Reason); // backup freed
    if (NT_SUCCESS(st) && G->Checks!=0x3F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<2;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    EpiSetValue(Diag,L"GpuGmuA1Timing",REG_BINARY,timing,sizeof(*timing));
    return st;
}
