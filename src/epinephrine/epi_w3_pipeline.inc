// SPDX-License-Identifier: MIT
// W-3b-2 owner pipeline. Included after the W-3 helpers in epi_gmu.cxx.
// PASSIVE_LEVEL, owner thread only. No pointers from this state are used by ISR.
static ULONG GmuW3PipeTail(const GMU_P2_CTX* X)
{ return (1363+9*X->W->Submitted+X->W->W2Extra)%4096; }

// Reserve against BOTH hardware RPTR and its NC shadow. Fence writes do not
// release command words. Keep one word unused to distinguish empty from full.
static NTSTATUS GmuW3PipeRoom(GMU_P2_CTX* X,ULONG Need,BOOLEAN* Ready)
{
    *Ready=FALSE;
    GMU_W3_PIPE* p=&X->S->Pipe; GMU_W3_PIPE_TRACE* t=&p->T;
    NTSTATUS st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    GMU_G2_TRACE* c=&X->G->Cp;
    const ULONG tail=GmuW3PipeTail(X);
    if (c->WptrAfter!=tail) { return STATUS_INVALID_DEVICE_STATE; }
    if (!p->Initialized)
    {
        if (c->Rptr!=tail || c->ShadowAfter!=tail || X->W->Heap.RetirePending ||
            READ_REGISTER_ULONG(X->Cp+0x12A)!=0 || (READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL))
        { return STATUS_INVALID_DEVICE_STATE; }
        t->RingHead=t->RingTail=tail; t->RingUsed=0; p->Initialized=TRUE;
    }
    if (t->RingTail!=tail) { return STATUS_INVALID_DEVICE_STATE; }
    const ULONG read=(c->Rptr+4096-t->RingHead)%4096;
    const ULONG shadow=(c->ShadowAfter+4096-t->RingHead)%4096;
    if (read>t->RingUsed || shadow>t->RingUsed) { return STATUS_IO_DEVICE_ERROR; }
    const ULONG consumed=read<shadow ? read : shadow;
    if (consumed)
    {
        t->RingHead=(t->RingHead+consumed)%4096; t->RingUsed-=consumed;
        p->DrainBegin=GmuW3Now();
    }
    *Ready=Need<=4095-t->RingUsed;
    if (!*Ready) { ++t->RingWaits; }
    return STATUS_SUCCESS;
}

// Oldest GPU job owns the deadline, including after partial/cumulative fence
// progress. A later post never restarts its timer. Seq is contiguous across CPU
// drains as well: Take can return a job that DXGK already reported.
static NTSTATUS GmuW3PipeService(GMU_P2_CTX* X)
{
    GMU_TEST* s=X->S; GMU_W3_PIPE* p=&s->Pipe; GMU_W3_PIPE_TRACE* q=&p->T;
    if (q->InFlight) { s->W3Job=p->Slots[p->Head].Job; }
    if (!p->Initialized) { return STATUS_SUCCESS; }
    BOOLEAN room=FALSE;
    NTSTATUS st=GmuW3PipeRoom(X,0,&room); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* region=GmuFind(s,GmuW3FenceIova,PAGE_SIZE);
    if (region==NULL || region->Va==NULL || !region->Mapped) { return STATUS_INVALID_DEVICE_STATE; }
    KeMemoryBarrier(); const ULONG seen=*static_cast<volatile ULONG*>(region->Va);
    q->FenceSeen=seen; s->W3Irq.FenceSeen=seen; s->W3->FenceAfter=seen;
    if (seen<p->CompletedSeq || seen>q->LastSeq) { return STATUS_IO_DEVICE_ERROR; }
    if (q->LastSeq==0) { return STATUS_SUCCESS; } // empty mailbox before the first baseline
    // Fault checks cover the whole batch; post snapshots must not be reset for
    // every append while earlier work is still outstanding.
    EPI_W2B_JOB unused={};
    st=GmuW2FaultSnapshot(s->Smmu,&unused,&s->W3->Fault,TRUE,NULL);
    if (!NT_SUCCESS(st)) { return st; }
    st=GmuW2FaultCheck(&s->W3->Fault,TRUE); if (!NT_SUCCESS(st)) { return st; }
    while (q->InFlight && p->Slots[p->Head].Job.Seq<=seen)
    {
        EPI_W3_JOB done=p->Slots[p->Head].Job;
        done.Status=STATUS_SUCCESS; done.FenceSeen=seen;
        done.Rptr=X->G->Cp.Rptr; done.Wptr=X->G->Cp.WptrAfter; done.GpuUs=0;
        s->W3->Last=done; ++s->W3->Good;
        p->CompletedSeq=static_cast<ULONG>(done.Seq); s->W3->LastSeq=p->CompletedSeq;
        p->Head=(p->Head+1)%8; --q->InFlight;
    }
    s->W3Irq.Pending=q->InFlight ? 1 : 0;
    const ULONGLONG now=GmuW3Now();
    if (q->InFlight)
    {
        GMU_W3_PIPE_SLOT* oldest=&p->Slots[p->Head];
        s->W3Job=oldest->Job; s->W3Job.FenceSeen=seen;
        if (now-oldest->Begin>=1000000)
        { ++q->Watchdogs; ++s->W3Irq.Watchdogs; X->G->Cp.Reason=16; return STATUS_IO_TIMEOUT; }
    }
    // A fence may retire before its packet drains. Even with no pending jobs,
    // bound a stuck read/shadow cursor so it cannot pin command space forever.
    const BOOLEAN busy=READ_REGISTER_ULONG(X->Cp+0x12A)!=0 || (READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL)!=0;
    if ((q->RingUsed || busy) && now-p->DrainBegin>=1000000)
    { ++q->DrainTimeouts; ++s->W3Irq.DrainTimeouts; X->G->Cp.Reason=16; return STATUS_IO_TIMEOUT; }
    return STATUS_SUCCESS;
}

static BOOLEAN GmuW3PipeBusy(const GMU_P2_CTX* X)
{
    const GMU_W3_PIPE_TRACE* q=&X->S->Pipe.T;
    return q->InFlight!=0 || q->RingUsed!=0 ||
        READ_REGISTER_ULONG(X->Cp+0x12A)!=0 || (READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL)!=0;
}

// W-3c, W-4a, W-5a, W-2b and P-2 build their own packets and need an idle ring. A fence packet drains within
// microseconds, but nothing wakes the owner when it does: the fence interrupt wakes the WDDM worker. Going back to
// the event wait here cost such a request one timer period (GmuFencePollMs, or GmuIdleWaitMs when only the busy bit
// was left), so wait for the pipeline on the CPU, like the packets of these users do. The owner is the only
// submitter, so the ring cannot refill meanwhile. Bounded; the watchdogs of GmuW3PipeService keep running.
static const ULONG GmuW3DrainStepUs=10;
static const ULONGLONG GmuW3DrainLimit=40000; // 4 ms
static NTSTATUS GmuW3PipeDrain(GMU_P2_CTX* X,BOOLEAN* Busy)
{
    GMU_W3_PIPE_TRACE* q=&X->S->Pipe.T;
    const ULONGLONG begin=GmuW3Now();
    ULONGLONG spent=0;
    do
    {
        KeStallExecutionProcessor(GmuW3DrainStepUs);
        const NTSTATUS st=GmuW3PipeService(X); if (!NT_SUCCESS(st)) { return st; }
        *Busy=GmuW3PipeBusy(X);
        spent=GmuW3Now()-begin;
    } while (*Busy && spent<GmuW3DrainLimit);
    const ULONG us=static_cast<ULONG>(spent/10);
    ++q->SerialDrains; if (*Busy) { ++q->SerialRetries; }
    if (us>q->SerialDrainMaxUs) { q->SerialDrainMaxUs=us; }
    return STATUS_SUCCESS;
}

static NTSTATUS GmuW3PipePost(GMU_P2_CTX* X,const EPI_W3_JOB* J)
{
    GMU_TEST* s=X->S; GMU_W3_PIPE* p=&s->Pipe; GMU_W3_PIPE_TRACE* q=&p->T;
    s->W3Job=*J; p->FailureValid=TRUE; // a preflight failure also needs exactly one failure Complete
    if (J->Seq==0 || J->Seq>0xFFFFFFFFULL || J->Seq!=static_cast<ULONGLONG>(q->LastSeq)+1 ||
        J->Flags || J->Kind>2 || J->Reserved || q->InFlight>=8)
    { return STATUS_INVALID_PARAMETER; }
    if (!s->Irq.TrialDone || EpiGpuIrqExpectedMask()!=EPI_GPU_IRQ_BIT) { return STATUS_DEVICE_NOT_READY; }
    BOOLEAN room=FALSE;
    NTSTATUS st=GmuW3PipeRoom(X,5,&room); if (!NT_SUCCESS(st)) { return st; }
    if (!room) { return STATUS_DEVICE_BUSY; } // Submit checks BEFORE Take; no taken job is silently dropped
    st=GmuW2CheckBases(X); if (!NT_SUCCESS(st)) { return st; }
    st=EpiSmmuVerifyWddmBoot(s->Smmu); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* region=GmuFind(s,GmuW3FenceIova,PAGE_SIZE);
    if (region==NULL || region->Va==NULL || region->External || !region->Mapped ||
        region->Size!=PAGE_SIZE || region->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE))
    { return STATUS_INVALID_DEVICE_STATE; }
    KeMemoryBarrier(); const ULONG seen=*static_cast<volatile ULONG*>(region->Va);
    if (seen<p->CompletedSeq || seen>q->LastSeq) { return STATUS_IO_DEVICE_ERROR; }
    GMU_W3_TRACE* t=s->W3;
    if (!q->InFlight)
    {
        RtlZeroMemory(&t->Fault,sizeof(t->Fault)); t->Fault.Version=1; t->Fault.Bytes=sizeof(t->Fault);
        EPI_W2B_JOB unused={};
        st=GmuW2FaultSnapshot(s->Smmu,&unused,&t->Fault,FALSE,NULL); if (!NT_SUCCESS(st)) { return st; }
        st=GmuW2FaultCheck(&t->Fault,FALSE); if (!NT_SUCCESS(st)) { return st; }
    }
    const ULONG seq=static_cast<ULONG>(J->Seq),pos=q->RingTail,target=(pos+5)%4096;
    const ULONG packet[]={0x70460004,0x80000004,GmuW3FenceIova,0xFFFFFFFFUL,seq};
    for (ULONG i=0;i<5;++i) { X->Words[(pos+i)%4096]=packet[i]; }
    KeMemoryBarrier();
    for (ULONG i=0;i<5;++i) if (X->Words[(pos+i)%4096]!=packet[i]) { return STATUS_IO_DEVICE_ERROR; }
    const ULONGLONG begin=GmuW3Now(),ahb=KeQueryInterruptTime();
    GMU_W3_PIPE_SLOT* slot=&p->Slots[(p->Head+q->InFlight)%8];
    slot->Job=*J; slot->Job.GpuUs=0; slot->Begin=begin;
    ++q->InFlight; if (q->InFlight>q->MaxInFlight) { q->MaxInFlight=q->InFlight; }
    if (!q->RingUsed) { p->DrainBegin=begin; }
    q->RingUsed+=5; if (q->RingUsed>q->MaxRingUsed) { q->MaxRingUsed=q->RingUsed; }
    q->RingTail=target; q->LastSeq=seq;
    ++s->W3Irq.IrqFences; s->W3Irq.Pending=1; s->W3Irq.LastSeq=seq; s->W3Irq.FenceSeen=seen;
    t->RingPos=pos; t->RingTarget=target; t->Polls=0; t->Last=*J;
    X->W->W2Extra+=5; // reserve BEFORE publishing WPTR, also on AHB failure
    WRITE_REGISTER_ULONG(X->Cp+7,target); ++X->G->Cp.WptrWrites;
    return GmuP1Ahb(s,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow,target,ahb);
}

static NTSTATUS GmuW3PipeSubmit(GMU_P2_CTX* X)
{
    GMU_W3_PIPE* p=&X->S->Pipe;
    // Bound each batch even if worker/ISR immediately recycles the DXGK ring.
    // The following owner turn services watchdogs and other serial ring users.
    for (ULONG n=0;n<8 && p->T.InFlight<8;++n)
    {
        BOOLEAN room=FALSE;
        NTSTATUS st=GmuW3PipeRoom(X,5,&room); if (!NT_SUCCESS(st)) { return st; }
        if (!room) { break; }
        EPI_W3_JOB job={};
        if (!EpiW3Take(&job)) { break; }
        ++X->S->W3->Jobs;
        st=GmuW3PipePost(X,&job); if (!NT_SUCCESS(st)) { return st; }
    }
    return STATUS_SUCCESS;
}
