// SPDX-License-Identifier: MIT
// W-3c owner: independent PM4 construction from register/packet facts; no
// imported Mesa/Linux implementation. PASSIVE_LEVEL, serialized by GMU owner.
static ULONG GmuW3cOdd(ULONG Value)
{
    Value^=Value>>16; Value^=Value>>8; Value^=Value>>4; Value^=Value>>2; Value^=Value>>1;
    return (~Value)&1;
}
static VOID GmuW3cPut(GMU_W3C_WORK* W,ULONG Value)
{ if (W->Count<RTL_NUMBER_OF(W->Words)) { W->Words[W->Count]=Value; } ++W->Count; }
static VOID GmuW3cReg(GMU_W3C_WORK* W,ULONG Reg,ULONG Value)
{
    GmuW3cPut(W,0x40000001UL|(Reg<<8)|(GmuW3cOdd(Reg)<<27)); GmuW3cPut(W,Value);
}
static VOID GmuW3cPkt(GMU_W3C_WORK* W,ULONG Op,ULONG Count)
{ GmuW3cPut(W,0x70000000UL|(Op<<16)|(GmuW3cOdd(Op)<<23)|Count|(GmuW3cOdd(Count)<<15)); }
static VOID GmuW3cIdle(GMU_W3C_WORK* W) { GmuW3cPkt(W,0x26,0); }
static VOID GmuW3cEvent(GMU_W3C_WORK* W,ULONG Event)
{ GmuW3cPkt(W,0x46,1); GmuW3cPut(W,Event); }
static VOID GmuW3cStamp(GMU_W3C_WORK* W,ULONG Event,ULONG Offset,ULONG Value)
{
    GmuW3cPkt(W,0x46,4); GmuW3cPut(W,Event);
    GmuW3cPut(W,GmuW3FenceIova+Offset); GmuW3cPut(W,0xFFFFFFFF); GmuW3cPut(W,Value);
}
static VOID GmuW3cRoot(GMU_W3C_WORK* W,ULONGLONG Root)
{
    // CP_SMMU_TABLE_UPDATE performs TLB invalidation; emit even if Root was
    // previously selected. UCHE must separately discard VA-tagged old data.
    GmuW3cPkt(W,0x53,4); GmuW3cPut(W,static_cast<ULONG>(Root));
    GmuW3cPut(W,static_cast<ULONG>(Root>>32)); GmuW3cPut(W,0); GmuW3cPut(W,0);
    GmuW3cEvent(W,0x31); GmuW3cIdle(W);
}
static VOID GmuW3cFlush(GMU_W3C_WORK* W)
{
    GmuW3cStamp(W,0x1D,12,0); // PC_CCU_FLUSH_COLOR_TS, dummy page DWORD3
    GmuW3cIdle(W); GmuW3cEvent(W,0x19); GmuW3cIdle(W);
}
// One R32_UINT scanline. Aligned bases plus pixel coordinates allow arbitrary
// 4-byte alignment; both source and destination must fit the 0x4000 limit.
static ULONG GmuW3cBuild(GMU_W3C_WORK* W,const EPI_W3C_JOB* J,ULONGLONG Dst,ULONGLONG Src,
                        ULONGLONG Left,BOOLEAN First)
{
    W->Count=0;
    const BOOLEAN copy=J->Op==EPI_W3C_OP_COPY;
    const ULONG dx=static_cast<ULONG>(Dst&63)/4,sx=copy ? static_cast<ULONG>(Src&63)/4 : 0;
    ULONGLONG count=Left/4;
    if (count>0x4000-dx) { count=0x4000-dx; }
    if (copy && count>0x4000-sx) { count=0x4000-sx; }
    const ULONG width=static_cast<ULONG>(count);
    if (First)
    {
        // Clear any previous-context CCU data before changing address spaces.
        GmuW3cFlush(W);
        GmuW3cStamp(W,4,12,0); GmuW3cIdle(W); // UCHE clean before table update
        GmuW3cRoot(W,J->RootPa|(2ULL<<48));
    }
    W->PartialFlush=(Dst&63)!=0 || ((count*4)&63)!=0;
    if (W->PartialFlush) { GmuW3cFlush(W); }
    GmuW3cReg(W,0x8E07,0x10000000); // existing sysmem CCU mode, after WFI above / preceding drained chunk
    GmuW3cReg(W,0x8C01,0); // no blend or ROP
    const ULONG control=(7UL<<24)|(15UL<<20)|(0x4BUL<<8)|(copy ? 0 : 0x80UL);
    GmuW3cReg(W,0x8C00,control); GmuW3cReg(W,0x8400,control);
    GmuW3cReg(W,0xACC0,0xF000|(0x4BUL<<3)|(2UL<<1)); // UINT output, R32_UINT, RGBA mask
    if (copy)
    {
        GmuW3cReg(W,0xB4C0,0x0050004B); // linear R32_UINT + required unk20/unk22
        GmuW3cReg(W,0xB4C1,(sx+width)|(1UL<<15));
        GmuW3cReg(W,0xB4C2,static_cast<ULONG>(Src&~63ULL));
        GmuW3cReg(W,0xB4C3,static_cast<ULONG>(Src>>32)); GmuW3cReg(W,0xB4C4,0);
        GmuW3cReg(W,0x8401,sx<<8); GmuW3cReg(W,0x8402,(sx+width-1)<<8);
        GmuW3cReg(W,0x8403,0); GmuW3cReg(W,0x8404,0);
    }
    else
    {
        GmuW3cReg(W,0x8C2C,J->Pattern); // SRC_SOLID_C0 / current name CLEAR_COLOR_DW0
        GmuW3cReg(W,0x8C2D,0); GmuW3cReg(W,0x8C2E,0); GmuW3cReg(W,0x8C2F,0);
    }
    GmuW3cReg(W,0x8C17,0x4B);
    GmuW3cReg(W,0x8C18,static_cast<ULONG>(Dst&~63ULL));
    GmuW3cReg(W,0x8C19,static_cast<ULONG>(Dst>>32)); GmuW3cReg(W,0x8C1A,0);
    GmuW3cReg(W,0x8405,dx); GmuW3cReg(W,0x8406,dx+width-1);
    GmuW3cIdle(W); GmuW3cPkt(W,0x2C,1); GmuW3cPut(W,3); // CP_BLIT SCALE, existing A6xx WFI quirk
    GmuW3cStamp(W,0x1D,12,0); GmuW3cIdle(W);
    GmuW3cStamp(W,4,8,1); GmuW3cIdle(W); // data flush completed, no IRQ, DWORD0 Seq untouched
    return width*4;
}
static VOID GmuW3cDiag(GMU_TEST* S,HANDLE Diag)
{
    if (S->W3c.Ops) { EpiSetValue(Diag,L"GpuWddmBlit",REG_BINARY,&S->W3c.Trace,sizeof(S->W3c.Trace));
        EpiSetValue(Diag,L"GpuWddmTiming",REG_BINARY,&S->W3c.Timing,sizeof(S->W3c.Timing));
        if (S->W3c.HandoffAfter==18)
        {
            EpiSetValue(Diag,L"GpuWddmSamples",REG_BINARY,S->W3c.History.Rows,sizeof(S->W3c.History.Rows));
        }
        else if (!S->W3c.HandoffAfter)
        {
            // Publish the counter and circular buffer in one registry value.
            S->W3c.History.Version=1;
            EpiSetValue(Diag,L"GpuWddmHistory",REG_BINARY,&S->W3c.History,sizeof(S->W3c.History));
        }
    }
}
static VOID GmuW3cRecord(GMU_TEST* S,NTSTATUS Status)
{
    GMU_W3C_WORK* w=&S->W3c; w->Job.Status=Status; w->Trace.Last=w->Job;
    if (w->Trace.Jobs)
    {
        auto& h=w->History;
        h.Version=1; h.Total=w->Trace.Jobs;
        if (w->Job.Op==EPI_W3C_OP_FILL) { ++h.Fills; }
        if (w->Job.Op==EPI_W3C_OP_COPY) { ++h.Copies; }
        auto& row=h.Rows[(h.Total-1)%RTL_NUMBER_OF(h.Rows)];
        row.Op=w->Job.Op; row.Bytes=static_cast<ULONG>(w->Job.Size);
        row.Status=static_cast<ULONG>(Status); row.GpuUs=w->Job.GpuUs;
        row.Packets=w->Timing.Packets; row.PeakUs=w->Timing.PeakUs;
        row.GapUs=w->Timing.MaxGapUs; row.Stage=w->Trace.Stage;
    }
    if (w->Job.GpuUs>w->Trace.MaxUs) { w->Trace.MaxUs=w->Job.GpuUs; }
    w->Trace.SumUs+=w->Job.GpuUs;
    if (NT_SUCCESS(Status)) { ++w->Trace.Good; }
    else if (w->Trace.Failed++==0) { w->Trace.FirstBad=w->Job; }
}
static NTSTATUS GmuW3cFault(GMU_P2_CTX* X,BOOLEAN After)
{
    EPI_W2B_JOB unused={};
    NTSTATUS st=GmuW2FaultSnapshot(X->S->Smmu,&unused,&X->S->W3c.Trace.Fault,After,NULL);
    return NT_SUCCESS(st) ? GmuW2FaultCheck(&X->S->W3c.Trace.Fault,After) : st;
}
// All packets are placed only when the preceding serial packet drained; no
// W-3b job, heartbeat, W-2b or P-2 executes under the borrowed TTBR0.
static NTSTATUS GmuW3cPacket(GMU_P2_CTX* X,volatile ULONG* Done,ULONG Expected)
{
    GMU_W3C_WORK* w=&X->S->W3c; GMU_W3C_TRACE* t=&w->Trace;
    if (w->Count==0 || w->Count>RTL_NUMBER_OF(w->Words)) { return STATUS_INVALID_PARAMETER; }
    if (w->Issued && GmuW3Now()-w->Begin>=1000000) { return STATUS_IO_TIMEOUT; }
    NTSTATUS st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    const ULONG pos=GmuW3PipeTail(X),target=(pos+w->Count)%4096;
    GMU_G2_TRACE* c=&X->G->Cp;
    if (c->Rptr!=pos || c->WptrAfter!=pos || c->ShadowAfter!=pos ||
        READ_REGISTER_ULONG(X->Cp+0x12A)!=0 || (READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL))
    { return STATUS_INVALID_DEVICE_STATE; }
    *Done=0; KeMemoryBarrier();
    for (ULONG i=0;i<w->Count;++i) { X->Words[(pos+i)%4096]=w->Words[i]; }
    KeMemoryBarrier();
    for (ULONG i=0;i<w->Count;++i) if (X->Words[(pos+i)%4096]!=w->Words[i]) { return STATUS_IO_DEVICE_ERROR; }
    t->RingPos=pos; t->RingTarget=target;
    const ULONGLONG ahb=KeQueryInterruptTime();
    const ULONGLONG packetBegin=GmuW3Now();
    auto& timing=w->Timing;
    if (!w->Issued) { w->Begin=packetBegin; w->Issued=TRUE; }
    else {
        const ULONG gap=GmuA1Us(packetBegin-w->LastEnd);
        if (gap>timing.MaxGapUs) { timing.MaxGapUs=gap; }
    }
    ++timing.Packets; timing.StartUs=GmuA1Us(packetBegin-w->Begin);
    timing.Polls=0; timing.Ready=0;
    X->W->W2Extra+=w->Count; X->S->Pipe.Initialized=FALSE;
    if (t->Stage==1) { ++t->Blits; if (w->PartialFlush) { ++t->PreFlushes; } }
    WRITE_REGISTER_ULONG(X->Cp+7,target); ++c->WptrWrites;
    st=GmuP1Ahb(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow,target,ahb);
    while (NT_SUCCESS(st))
    {
        st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
        if (!NT_SUCCESS(st)) { break; }
        st=GmuW3cFault(X,TRUE); if (!NT_SUCCESS(st)) { break; }
        KeMemoryBarrier(); t->FenceSeen=*Done;
        ++timing.Polls;
        const bool expired=GmuW3Now()-w->Begin>=1000000;
        // Record fence and pointer convergence even on the deadline poll.
        timing.Ready=(t->FenceSeen==Expected && c->Rptr==target &&
                      c->WptrAfter==target && c->ShadowAfter==target) ? 1u : 0u;
        if (expired) { c->Reason=16; st=STATUS_IO_TIMEOUT; break; }
        if (timing.Ready && READ_REGISTER_ULONG(X->Cp+0x12A)==0 &&
            !(READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL)) { break; }
        KeStallExecutionProcessor(20);
    }
    // Preserve pre/post state for all failure paths, without base/root writes.
    w->LastEnd=GmuW3Now();
    w->Job.GpuUs=GmuA1Us(w->LastEnd-w->Begin);
    timing.LastUs=GmuA1Us(w->LastEnd-packetBegin);
    if (timing.LastUs>timing.PeakUs) { timing.PeakUs=timing.LastUs; timing.PeakPacket=timing.Packets; }
    GmuW2CpSnapshot(X,&t->Cp,TRUE,NULL); t->Cp.After.Done=*Done; GmuW3cFault(X,TRUE);
    return st;
}
static NTSTATUS GmuW3cRunInner(GMU_P2_CTX* X,EPI_W3C_JOB* J)
{
    GMU_W3C_WORK* w=&X->S->W3c; GMU_W3C_TRACE* t=&w->Trace;
    ++t->Jobs;
    w->Timing={}; w->Timing.Version=1; w->Timing.Job=t->Jobs;
    t->Stage=0; w->Issued=FALSE; J->GpuUs=0; w->Job=*J;
    RtlZeroMemory(&t->Fault,sizeof(t->Fault)); t->Fault.Version=1; t->Fault.Bytes=sizeof(t->Fault);
    t->Fault.BeforeStatus=t->Fault.AfterStatus=STATUS_NOT_FOUND;
    RtlZeroMemory(&t->Cp,sizeof(t->Cp)); t->Cp.Version=1; t->Cp.Bytes=sizeof(t->Cp);
    const BOOLEAN copy=J->Op==EPI_W3C_OP_COPY;
    const ULONGLONG limit=1ULL<<36;
    if ((J->Op!=EPI_W3C_OP_FILL && !copy) || !(w->Ops&J->Op) || J->Flags || J->Reserved ||
        J->RootPa==0 || (J->RootPa&511) || J->RootPa>=limit || J->DstVa==0 || (J->DstVa&3) ||
        J->DstVa>=limit || J->Size<4096 || (J->Size&3) || J->Size>limit-J->DstVa ||
        (copy && (J->SrcVa==0 || (J->SrcVa&3) || J->SrcVa>=limit || J->Size>limit-J->SrcVa ||
                  !(J->SrcVa+J->Size<=J->DstVa || J->DstVa+J->Size<=J->SrcVa))) || (!copy && J->SrcVa))
    { return STATUS_INVALID_PARAMETER; }
    if (X->S->Pipe.T.InFlight || X->S->Pipe.T.RingUsed) { return STATUS_DEVICE_BUSY; }
    ULONGLONG boot=0;
    NTSTATUS st=EpiSmmuQueryWddm(X->S->Smmu,&boot); if (!NT_SUCCESS(st)) { return st; }
    st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow); if (!NT_SUCCESS(st)) { return st; }
    if (!X->S->Irq.TrialDone || EpiGpuIrqExpectedMask()!=EPI_GPU_IRQ_BIT) { return STATUS_DEVICE_NOT_READY; }
    st=GmuW2CheckBases(X); if (!NT_SUCCESS(st)) { return st; }
    st=EpiSmmuVerifyWddmBoot(X->S->Smmu); if (!NT_SUCCESS(st)) { return st; }
    st=GmuW3cFault(X,FALSE); if (!NT_SUCCESS(st)) { return st; }
    st=GmuW2CpSnapshot(X,&t->Cp,FALSE,NULL); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* region=GmuFind(X->S,GmuW3FenceIova,PAGE_SIZE);
    if (region==NULL || region->Va==NULL || !region->Mapped || region->External || region->Size!=PAGE_SIZE)
    { return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* done=static_cast<volatile ULONG*>(region->Va)+2;
    t->Cp.Before.Done=*done;
    ULONGLONG dst=J->DstVa,src=J->SrcVa,left=J->Size;
    while (left)
    {
        const ULONG chunk=GmuW3cBuild(w,J,dst,src,left,left==J->Size);
        if (chunk==0) { return STATUS_INVALID_PARAMETER; }
        t->Stage=1;
        st=GmuW3cPacket(X,done,1); J->GpuUs=w->Job.GpuUs; if (!NT_SUCCESS(st)) { return st; }
        dst+=chunk; if (copy) { src+=chunk; } left-=chunk;
    }
    // Flush and wait above completed under the user root. Only now restore
    // boot TTBR0, invalidate UCHE, stamp a separate restoration fence and drain.
    w->Count=0; GmuW3cRoot(w,boot); GmuW3cStamp(w,4,8,2); GmuW3cIdle(w);
    t->Stage=2; st=GmuW3cPacket(X,done,2); J->GpuUs=w->Job.GpuUs; if (!NT_SUCCESS(st)) { return st; }
    st=EpiSmmuVerifyWddmBoot(X->S->Smmu); if (!NT_SUCCESS(st)) { return st; }
    t->Stage=3; J->GpuUs=w->Job.GpuUs;
    return STATUS_SUCCESS;
}

static NTSTATUS GmuW3cRun(GMU_P2_CTX* X,EPI_W3C_JOB* J)
{
    NTSTATUS st=GmuW3cRunInner(X,J);
    if (X->S->W3c.Issued)
    {
        const ULONGLONG elapsed=GmuW3Now()-X->S->W3c.Begin;
        J->GpuUs=GmuA1Us(elapsed);
        if (NT_SUCCESS(st) && elapsed>=1000000) { X->G->Cp.Reason=16; st=STATUS_IO_TIMEOUT; }
    }
    X->S->W3c.Job=*J;
    return st;
}

// This is called exclusively beyond the successful SMMU detach boundary.
static VOID GmuW3cDetached(GMU_TEST* S,HANDLE Diag)
{
    if (!S->W3c.Ops) { return; }
    if (S->W3c.Pending) { EpiW3cComplete(&S->W3c.Job); S->W3c.Pending=FALSE; }
    EpiW3cClose(); GmuW3cDiag(S,Diag);
}
