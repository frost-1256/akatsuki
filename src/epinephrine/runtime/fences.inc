// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
static const ULONG GmuW3FenceIova=0x70300000;
struct GMU_W3_TRACE {
    ULONG Version,Bytes,State,Checks; // State 0 requested, 1 open, 2 stopping, 3 detached/closed
    ULONG FenceIova,FenceHigh,FencePaLow,FencePaHigh;
    ULONG Jobs,Good,Failed,WakeJobs;
    ULONGLONG SumGpuUs;
    ULONG MaxGpuUs,LastSeq;
    EPI_W3_JOB Last,FirstBad;
    EPI_W2B_CP_TRACE Cp;
    EPI_W2B_FAULT_TRACE Fault;
    ULONG FenceBefore,FenceAfter,RingPos,RingTarget,Polls;
};
static_assert(sizeof(GMU_W3_TRACE)==432,"W-3a owner diagnostic ABI v1");
static VOID GmuW3TraceInit(GMU_W3_TRACE* T)
{
    RtlZeroMemory(T,sizeof(*T)); T->Version=1; T->Bytes=sizeof(*T);
    T->FenceIova=GmuW3FenceIova; T->FenceHigh=0xFFFFFFFF;
    T->Last.Status=T->FirstBad.Status=STATUS_NOT_FOUND;
}
static BOOLEAN GmuW3Plan(GMU_TEST* S)
{ return GmuAdd(S,GmuW3FenceIova,PAGE_SIZE,EPI_SMMU_READ|EPI_SMMU_WRITE); }
static VOID GmuW3Diag(HANDLE Diag,const GMU_W3_TRACE* T,BOOLEAN Flush=FALSE)
{
    if (T==NULL) { return; }
    EpiSetValue(Diag,L"GpuWddmFence",REG_BINARY,T,sizeof(*T));
    if (Flush) { ZwFlushKey(Diag); }
}
static NTSTATUS GmuW3CpSnapshot(GMU_P2_CTX* X,GMU_W3_TRACE* T,BOOLEAN After,volatile ULONG* Fence)
{
    const NTSTATUS st=GmuW2CpSnapshot(X,&T->Cp,After,NULL);
    KeMemoryBarrier();
    (After ? T->Cp.After : T->Cp.Before).Done=*Fence;
    return st;
}
static ULONGLONG GmuW3Now()
{
#ifdef EPI_GMU_HOST_TEST
    return KeQueryInterruptTime();
#else
    // GpuUs must resolve sub-millisecond fences, not scheduler tick boundaries.
    ULONGLONG qpc=0;
    return KeQueryInterruptTimePrecise(&qpc);
#endif
}
// One outstanding fence-only job; CPU work is already finished. No WDDM VA,
// root, allocation, DXGK callback or render IB is ever consumed here.
static NTSTATUS GmuW3Run(GMU_P2_CTX* X,EPI_W3_JOB* J,GMU_W3_TRACE* T)
{
    GMU_G2_TRACE* C=&X->G->Cp;
    if (X->S->W3b1 && X->S->W3Irq.Pending) { return STATUS_DEVICE_BUSY; }
    T->Checks=0; T->Polls=0;
    RtlZeroMemory(&T->Cp,sizeof(T->Cp)); T->Cp.Version=1; T->Cp.Bytes=sizeof(T->Cp);
    RtlZeroMemory(&T->Fault,sizeof(T->Fault)); T->Fault.Version=1; T->Fault.Bytes=sizeof(T->Fault);
    T->Fault.BeforeStatus=T->Fault.AfterStatus=STATUS_NOT_FOUND;
    J->FenceSeen=J->GpuUs=0; J->Rptr=J->Wptr=0xFFFFFFFF;
    // A 32-bit monotonically increasing fence cannot represent Seq wrap. Stop
    // using this session before reuse could mistake a stale write for completion.
    if (J->Seq==0 || J->Seq>0xFFFFFFFFULL || J->Seq<=T->LastSeq || J->Flags!=0 || J->Kind>2 || J->Reserved!=0)
    { return STATUS_INVALID_PARAMETER; }
    GMU_REGION* region=GmuFind(X->S,GmuW3FenceIova,PAGE_SIZE);
    if (region==NULL || region->Va==NULL || region->External || !region->Mapped || region->Size!=PAGE_SIZE ||
        region->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE)) { return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* fence=static_cast<volatile ULONG*>(region->Va);
    T->FencePaLow=static_cast<ULONG>(region->Pa.QuadPart);
    T->FencePaHigh=static_cast<ULONG>(static_cast<ULONGLONG>(region->Pa.QuadPart)>>32);
    NTSTATUS st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
    J->Rptr=C->Rptr; J->Wptr=C->WptrAfter;
    if (!NT_SUCCESS(st)) { return st; }
    st=GmuW2CheckBases(X); if (!NT_SUCCESS(st)) { return st; }
    st=EpiSmmuVerifyWddmBoot(X->S->Smmu); if (!NT_SUCCESS(st)) { return st; }
    const ULONG pos=(1363+9*X->W->Submitted+X->W->W2Extra)%4096;
    T->RingPos=pos; T->RingTarget=(pos+5)%4096;
    if (C->Rptr!=pos || C->ShadowAfter!=pos || C->WptrAfter!=pos ||
        X->W->Heap.RetirePending!=0 || READ_REGISTER_ULONG(X->Cp+0x12A)!=0 ||
        (READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL)!=0) { return STATUS_INVALID_DEVICE_STATE; }
    EPI_W2B_JOB unused={};
    st=GmuW2FaultSnapshot(X->S->Smmu,&unused,&T->Fault,FALSE,NULL); if (!NT_SUCCESS(st)) { return st; }
    st=GmuW2FaultCheck(&T->Fault,FALSE); if (!NT_SUCCESS(st)) { return st; }
    KeMemoryBarrier(); J->FenceSeen=*fence; T->FenceBefore=J->FenceSeen;
    if (J->FenceSeen!=T->LastSeq) { return STATUS_IO_DEVICE_ERROR; }
    st=GmuW3CpSnapshot(X,T,FALSE,fence); if (!NT_SUCCESS(st)) { return st; }
    T->Checks=1;
    const ULONG seq=static_cast<ULONG>(J->Seq);
    if (X->S->W3b1 && (!X->S->Irq.TrialDone || !EpiGpuIrqExpectedMask()))
    { return STATUS_DEVICE_NOT_READY; }
    const ULONG packet[]={0x70460004,X->S->W3b1 ? 0x80000004UL : 4UL,GmuW3FenceIova,0xFFFFFFFFUL,seq};
    for (ULONG i=0;i<5;++i) { X->Words[(pos+i)%4096]=packet[i]; }
    KeMemoryBarrier();
    for (ULONG i=0;i<5;++i) if (X->Words[(pos+i)%4096]!=packet[i]) { return STATUS_IO_DEVICE_ERROR; }
    const ULONGLONG ahbBegin=KeQueryInterruptTime(),begin=GmuW3Now();
    if (X->S->W3b1)
    {
        X->S->W3Job=*J; X->S->W3Begin=begin;
        X->S->W3Irq.Pending=1; X->S->W3Irq.LastSeq=seq;
        X->S->W3Irq.FenceSeen=*fence; ++X->S->W3Irq.IrqFences;
    }
    WRITE_REGISTER_ULONG(X->Cp+7,T->RingTarget); ++C->WptrWrites; T->Checks|=2;
    st=GmuP1Ahb(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow,T->RingTarget,ahbBegin);
    if (X->S->W3b1)
    {
        // Only AHB write acceptance is checked above. No fence/IRQ completion
        // wait, Complete call or completion polling on this submission path.
        X->W->W2Extra+=5; return st;
    }
    while (NT_SUCCESS(st))
    {
        st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
        if (!NT_SUCCESS(st)) { break; }
        KeMemoryBarrier(); J->FenceSeen=*fence; ++T->Polls;
        if (J->FenceSeen==seq)
        {
            if (!(T->Checks&4)) { J->GpuUs=static_cast<ULONG>((GmuW3Now()-begin+9)/10); T->Checks|=4; }
            // Drain the five words before allowing a heartbeat or next job to
            // reuse the shared ring. Shadow may trail the event write briefly.
            if (C->Rptr==T->RingTarget && C->ShadowAfter==T->RingTarget && C->WptrAfter==T->RingTarget &&
                READ_REGISTER_ULONG(X->Cp+0x12A)==0 && !(READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL))
            { T->Checks|=8; break; }
        }
        else if (J->FenceSeen!=T->LastSeq) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; break; }
        if (GmuW3Now()-begin>=1000000) { C->Reason=16; st=STATUS_IO_TIMEOUT; break; }
        KeStallExecutionProcessor(20);
    }
    J->Rptr=C->Rptr; J->Wptr=C->WptrAfter;
    if (!(T->Checks&4)) { J->GpuUs=static_cast<ULONG>((GmuW3Now()-begin+9)/10); }
    KeMemoryBarrier(); T->FenceAfter=*fence; J->FenceSeen=T->FenceAfter;
    const ULONG reason=C->Reason;
    const NTSTATUS cpSampled=GmuW3CpSnapshot(X,T,TRUE,fence);
    if (!NT_SUCCESS(st)) { C->Reason=reason; }
    const NTSTATUS sampled=GmuW2FaultSnapshot(X->S->Smmu,&unused,&T->Fault,TRUE,NULL);
    if (!NT_SUCCESS(st)) { return st; }
    if (!NT_SUCCESS(cpSampled)) { return cpSampled; }
    if (!NT_SUCCESS(sampled)) { return sampled; }
    st=GmuW2FaultCheck(&T->Fault,TRUE); if (!NT_SUCCESS(st)) { return st; }
    T->Checks|=16; X->W->W2Extra+=5; T->LastSeq=seq;
    return STATUS_SUCCESS;
}
// Once per owner wake, never a completion wait loop. A subsequent job wake can
// retire the preceding owner copy even when its mailbox request is already gone.
static NTSTATUS GmuCheckFenceTimeout(GMU_P2_CTX* X)
{
    GMU_TEST* s=X->S;
    if (!s->W3Irq.Pending) { return STATUS_SUCCESS; }
    GMU_W3_TRACE* t=s->W3; EPI_W3_JOB* j=&s->W3Job;
    NTSTATUS st=GmuP1Live(s,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* region=GmuFind(s,GmuW3FenceIova,PAGE_SIZE);
    if (region==NULL || region->Va==NULL || !region->Mapped) { return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* fence=static_cast<volatile ULONG*>(region->Va);
    KeMemoryBarrier(); j->FenceSeen=*fence;
    s->W3Irq.FenceSeen=j->FenceSeen; t->FenceAfter=j->FenceSeen;
    j->Rptr=X->G->Cp.Rptr; j->Wptr=X->G->Cp.WptrAfter;
    const ULONGLONG elapsed=GmuW3Now()-s->W3Begin;
    if (j->FenceSeen!=static_cast<ULONG>(j->Seq))
    {
        if (j->FenceSeen!=t->LastSeq) { X->G->Cp.Reason=13; return STATUS_IO_DEVICE_ERROR; }
        if (elapsed>=1000000)
        { ++s->W3Irq.Watchdogs; X->G->Cp.Reason=16; return STATUS_IO_TIMEOUT; }
        return STATUS_SUCCESS;
    }
    t->Checks|=4;
    // Event write can precede RPTR/shadow advancement. Defer other ring users
    // until it drains; do not busy-wait or complete the worker from observation.
    if (j->Rptr!=t->RingTarget || j->Wptr!=t->RingTarget || X->G->Cp.ShadowAfter!=t->RingTarget ||
        READ_REGISTER_ULONG(X->Cp+0x12A)!=0 || (READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL))
    {
        if (elapsed>=1000000)
        { ++s->W3Irq.DrainTimeouts; X->G->Cp.Reason=16; return STATUS_IO_TIMEOUT; }
        return STATUS_SUCCESS;
    }
    t->Checks|=8;
    st=GmuW3CpSnapshot(X,t,TRUE,fence); if (!NT_SUCCESS(st)) { return st; }
    EPI_W2B_JOB unused={};
    st=GmuW2FaultSnapshot(s->Smmu,&unused,&t->Fault,TRUE,NULL); if (!NT_SUCCESS(st)) { return st; }
    st=GmuW2FaultCheck(&t->Fault,TRUE); if (!NT_SUCCESS(st)) { return st; }
    j->Status=STATUS_SUCCESS;
    // This measures watchdog observation, not GPU/ISR latency. ISR timing is
    // available in WddmTrace; leave GpuUs=0 rather than report a scheduler delay.
    t->Checks|=16; t->LastSeq=static_cast<ULONG>(j->Seq); t->Last=*j; ++t->Good;
    s->W3Irq.Pending=0;
    return STATUS_SUCCESS;
}
#include "../epi_w3_pipeline.inc"
#include "../epi_w3c_owner.inc"
#include "../epi_w4a_owner.inc"
#include "../epi_w5_owner.inc"

static BOOLEAN GmuW3bLive(PVOID Context)
{
    GMU_P2_CTX* x=static_cast<GMU_P2_CTX*>(Context);
    return GmuG2Live(x->S,x->Cc,x->T,&x->G->Cp);
}
static VOID GmuW3bDiag(GMU_TEST* S,HANDLE Diag)
{
    if (!S->W3b0) { return; }
    EpiGpuIrqSnapshot(&S->Irq);
    EpiSetValue(Diag,L"GpuWddmIrq",REG_BINARY,&S->Irq,sizeof(S->Irq));
    ULONG first=0;
    EpiSetDword(Diag,L"GpuIrqFaultMask",EpiGpuIrqFaultMask(&first));
    EpiSetDword(Diag,L"GpuIrqFirstFault",first);
    if (S->W3b1) { EpiSetValue(Diag,L"GpuWddmIrqFence",REG_BINARY,&S->W3Irq,sizeof(S->W3Irq)); }
    if (S->W3b2) { EpiSetValue(Diag,L"GpuWddmIrqQueue",REG_BINARY,&S->Pipe.T,sizeof(S->Pipe.T)); }
}
// One five-DWORD IRQ event, serialized with W-3a/W-2b/heartbeat on the owner.
static NTSTATUS GmuW3bTrial(GMU_P2_CTX* X,volatile ULONG* Fence)
{
    EPI_GPU_IRQ_TRACE* t=&X->S->Irq;
    EpiGpuIrqSnapshot(t); const ULONG baseline=t->Isrs;
    NTSTATUS st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    st=GmuW2CheckBases(X); if (!NT_SUCCESS(st)) { return st; }
    st=EpiSmmuVerifyWddmBoot(X->S->Smmu); if (!NT_SUCCESS(st)) { return st; }
    const ULONG pos=(1363+9*X->W->Submitted+X->W->W2Extra)%4096,target=(pos+5)%4096;
    GMU_G2_TRACE* c=&X->G->Cp;
    if (c->Rptr!=pos || c->WptrAfter!=pos || c->ShadowAfter!=pos ||
        READ_REGISTER_ULONG(X->Cp+0x12A)!=0 || (READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL))
    { return STATUS_INVALID_DEVICE_STATE; }
    t->Marker=0xB3000001; t->RingPos=pos; t->RingTarget=target;
    Fence[1]=0;
    const ULONG packet[]={0x70460004,0x80000004,GmuW3FenceIova+4,0xFFFFFFFFUL,0xB3000001};
    for (ULONG i=0;i<5;++i) { X->Words[(pos+i)%4096]=packet[i]; }
    KeMemoryBarrier();
    for (ULONG i=0;i<5;++i) if (X->Words[(pos+i)%4096]!=packet[i]) { return STATUS_IO_DEVICE_ERROR; }
    const ULONGLONG ahb=KeQueryInterruptTime(); t->SubmittedAt=GmuW3Now(); t->TrialIssued=1;
    WRITE_REGISTER_ULONG(X->Cp+7,target); ++c->WptrWrites;
    st=GmuP1Ahb(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow,target,ahb);
    while (NT_SUCCESS(st))
    {
        st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
        if (!NT_SUCCESS(st)) { break; }
        KeMemoryBarrier(); t->MarkerSeen=Fence[1];
        if (t->MarkerSeen==t->Marker && c->Rptr==target && c->ShadowAfter==target && c->WptrAfter==target &&
            READ_REGISTER_ULONG(X->Cp+0x12A)==0 && !(READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL)) { break; }
        if (GmuW3Now()-t->SubmittedAt>=1000000) { st=STATUS_IO_TIMEOUT; break; }
        KeStallExecutionProcessor(20);
    }
    if (!NT_SUCCESS(st)) { return st; }
    X->W->W2Extra+=5;
    return EpiGpuIrqWaitDelivery(GmuW3bLive,X,t,baseline);
}
