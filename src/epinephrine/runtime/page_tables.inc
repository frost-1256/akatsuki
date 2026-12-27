// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// W-2b: SQE/ring/RPTR use TTBR1 aliases from G-1, BEFORE CP startup.
// Avoid the live-base rewrite suspected of resetting RPTR in the v127 test.
static NTSTATUS GmuW2CheckBases(GMU_P2_CTX* X)
{
    const ULONG regs[]={0x31,1,5};
    for (ULONG i=0;i<RTL_NUMBER_OF(regs);++i)
    { if ((READ_REGISTER_ULONG(X->Cp+regs[i])&0x1FFFF)!=0x1FFFF) { return STATUS_INVALID_DEVICE_STATE; } }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuW2FaultSnapshot(EPI_SMMU* S,EPI_W2B_JOB* J,EPI_W2B_FAULT_TRACE* F,BOOLEAN After,HANDLE Diag)
{
    EPI_W2B_BANK_FAULT* banks=After ? F->After : F->Before;
    ULONG* valid=After ? &F->AfterValid : &F->BeforeValid;
    NTSTATUS st=STATUS_SUCCESS;
    for (ULONG i=0;i<2;++i)
    {
        ULONGLONG address=0; ULONG fsr=0,syn=0;
        const NTSTATUS sampled=EpiSmmuQueryBankFault(S,i,&fsr,&address,&syn);
        if (NT_SUCCESS(sampled))
        {
            *valid|=1UL<<i;
            banks[i].Fsr=fsr; banks[i].FarLow=static_cast<ULONG>(address);
            banks[i].FarHigh=static_cast<ULONG>(address>>32); banks[i].Fsynr=syn;
            if (i==0) { J->Fsr=fsr; J->FarLow=banks[i].FarLow; J->FarHigh=banks[i].FarHigh; J->Fsynr=syn; }
        }
        else if (NT_SUCCESS(st)) { st=sampled; }
    }
    const NTSTATUS global=EpiSmmuQueryGlobalFault(S,After ? F->GlobalAfter : F->GlobalBefore);
    if (NT_SUCCESS(global)) { *valid|=4; }
    else if (NT_SUCCESS(st)) { st=global; }
    if (After) { F->AfterStatus=st; } else { F->BeforeStatus=st; }
    // Persist the preflight data even when a real fault will reject the job.
    // Do this before publishing WPTR, so a hang still leaves both baselines.
    if (Diag!=NULL)
    {
        const NTSTATUS saved=EpiSetValue(Diag,L"GpuWddmMmuFault",REG_BINARY,F,sizeof(*F));
        const NTSTATUS flushed=NT_SUCCESS(saved) ? ZwFlushKey(Diag) : saved;
        if (NT_SUCCESS(st) && !NT_SUCCESS(flushed)) { st=flushed; }
    }
    return st;
}
static NTSTATUS GmuW2FaultCheck(const EPI_W2B_FAULT_TRACE* F,BOOLEAN After)
{
    if ((After ? F->AfterValid : F->BeforeValid)!=7) { return STATUS_INVALID_DEVICE_STATE; }
    const EPI_W2B_BANK_FAULT* banks=After ? F->After : F->Before;
    for (ULONG i=0;i<2;++i)
    {
        if ((banks[i].Fsr&EPI_SMMU_FSR_FAULT_MASK)!=0) { return STATUS_IO_DEVICE_ERROR; }
        if (After && (banks[i].FarLow!=F->Before[i].FarLow || banks[i].FarHigh!=F->Before[i].FarHigh ||
                      banks[i].Fsynr!=F->Before[i].Fsynr)) { return STATUS_IO_DEVICE_ERROR; }
    }
    const ULONG* global=After ? F->GlobalAfter : F->GlobalBefore;
    if (global[0]!=0) { return STATUS_IO_DEVICE_ERROR; } // sGFSR, not its retained syndrome registers
    if (After) for (ULONG i=1;i<4;++i)
    { if (global[i]!=F->GlobalBefore[i]) { return STATUS_IO_DEVICE_ERROR; } }
    return STATUS_SUCCESS;
}
// Fails if GX is not live: the caller must not write the doorbell then, and must not report the job as done.
static NTSTATUS GmuW2CpSnapshot(GMU_P2_CTX* X,EPI_W2B_CP_TRACE* T,BOOLEAN After,HANDLE Diag)
{
    EPI_W2B_CP_STATE* v=After ? &T->After : &T->Before;
    ULONG* valid=After ? &T->AfterValid : &T->BeforeValid;
    RtlFillMemory(v,sizeof(*v),0xFF);
    const GMU_G2_TRACE* c=&X->G->Cp;
    v->Rptr=c->Rptr; v->Wptr=c->WptrAfter; v->Shadow=c->ShadowAfter;
    KeMemoryBarrier(); v->Done=X->Words[0x7FC0/4]; *valid=1;
    // Preserve Reason18's prohibition on further GX reads; RAM remains safe.
    NTSTATUS live=STATUS_INVALID_DEVICE_STATE;
    if (c->Reason!=18 && GmuG2Live(X->S,X->Cc,X->T,&X->G->Cp))
    {
        v->IbRemaining=READ_REGISTER_ULONG(X->Cp+0x12A);
        v->RbbmStatus=READ_REGISTER_ULONG(X->Gpu+0x210);
        v->SqeCntl=READ_REGISTER_ULONG(X->Cp+8);
        const ULONG regs[]={0x31,1,5};
        for (ULONG i=0;i<3;++i) { v->BaseHigh[i]=READ_REGISTER_ULONG(X->Cp+regs[i]); }
        *valid|=2; live=STATUS_SUCCESS;
    }
    if (Diag==NULL) { return live; }
    NTSTATUS st=EpiSetValue(Diag,L"GpuWddmMmuCp",REG_BINARY,T,sizeof(*T));
    if (NT_SUCCESS(st)) { st=ZwFlushKey(Diag); }
    return NT_SUCCESS(live) ? st : live;
}
static NTSTATUS GmuW2Run(GMU_P2_CTX* X,EPI_W2B_JOB* J,HANDLE Diag=NULL,EPI_W2B_FAULT_TRACE* Faults=NULL,
                          EPI_W2B_CP_TRACE* CpTrace=NULL)
{
    EPI_W2B_FAULT_TRACE local={};
    EPI_W2B_FAULT_TRACE* f=Faults!=NULL ? Faults : &local;
    RtlZeroMemory(f,sizeof(*f)); f->Version=1; f->Bytes=sizeof(*f);
    f->BeforeStatus=f->AfterStatus=STATUS_NOT_FOUND;
    EPI_W2B_CP_TRACE localCp={};
    EPI_W2B_CP_TRACE* cpTrace=CpTrace!=NULL ? CpTrace : &localCp;
    RtlZeroMemory(cpTrace,sizeof(*cpTrace)); cpTrace->Version=1; cpTrace->Bytes=sizeof(*cpTrace);
    ULONGLONG boot=0;
    NTSTATUS st=EpiSmmuQueryWddm(X->S->Smmu,&boot);
    if (!NT_SUCCESS(st)) { return st; }
    if (J->RootPa==0 || (J->RootPa&511)!=0 || J->RootPa>=(1ULL<<36) ||
        J->GpuVa>=(1ULL<<36) || (J->GpuVa&3)!=0) { return STATUS_INVALID_PARAMETER; }
    st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    st=GmuW2CheckBases(X); if (!NT_SUCCESS(st)) { return st; }
    J->Rptr=X->G->Cp.Rptr; J->Wptr=X->G->Cp.WptrAfter;
    const ULONG pos=(1363+9*X->W->Submitted+X->W->W2Extra)%4096;
    if (X->G->Cp.Rptr!=pos || X->G->Cp.ShadowAfter!=pos || X->G->Cp.WptrAfter!=pos ||
        X->W->Heap.RetirePending!=0 || READ_REGISTER_ULONG(X->Cp+0x12A)!=0 ||
        (READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL)!=0) { return STATUS_INVALID_DEVICE_STATE; }
    st=GmuW2FaultSnapshot(X->S->Smmu,J,f,FALSE,Diag); if (!NT_SUCCESS(st)) { return st; }
    st=GmuW2FaultCheck(f,FALSE); if (!NT_SUCCESS(st)) { return st; }
    st=EpiSmmuVerifyWddmBoot(X->S->Smmu); if (!NT_SUCCESS(st)) { return st; }
    J->Checks=1;
    // Only reserved tail slots in the existing 32KB ring allocation are used.
    // IB: CP_MEM_WRITE into the WDDM allocation, then WAIT_FOR_IDLE.
    volatile ULONG* ib=X->Words+0x7E00/4;
    ib[0]=0x703D8003; ib[1]=static_cast<ULONG>(J->GpuVa);
    ib[2]=static_cast<ULONG>(J->GpuVa>>32); ib[3]=J->Pattern; ib[4]=0x70268000;
    volatile ULONG* done=X->Words+0x7FC0/4; *done=0;
    const ULONG hi=0xFFFFFFFFUL;
    // SMMU_TABLE_UPDATE includes TLB invalidate/sync, even for an unchanged root.
    // User ASID2 and boot ASID1 are deliberately reused only with this packet.
    const ULONG packet[]={
        0x70D30004,static_cast<ULONG>(J->RootPa),static_cast<ULONG>(J->RootPa>>32)|0x20000UL,0,0,
        0x70460001,0x31, // UCHE CACHE_INVALIDATE
        0x70BF8003,0x70017E00,hi,J->GpuVa!=0 ? 5UL : 0UL,
        0x70460004,4,0x70017FC0,hi,1,0x70268000,
        0x70D30004,static_cast<ULONG>(boot),static_cast<ULONG>(boot>>32),0,0,
        0x70460001,0x31,
        0x70460004,4,0x70017FC0,hi,2,0x70268000
    };
    // TLB-only jobs execute a one-word NOP/WFI IB rather than an empty IB.
    if (J->GpuVa==0) { ib[0]=0x70268000; }
    for (ULONG i=0;i<RTL_NUMBER_OF(packet);++i)
    { X->Words[(pos+i)%4096]=(i==10 && J->GpuVa==0) ? 1UL : packet[i]; }
    KeMemoryBarrier();
    for (ULONG i=0;i<RTL_NUMBER_OF(packet);++i)
    { if (X->Words[(pos+i)%4096]!=((i==10 && J->GpuVa==0) ? 1UL : packet[i])) { return STATUS_IO_DEVICE_ERROR; } }
    st=GmuW2CpSnapshot(X,cpTrace,FALSE,Diag); if (!NT_SUCCESS(st)) { return st; }
    if (Diag!=NULL)
    {
        // The hive flush may have taken long enough for the sample to be worthless.
        st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow); if (!NT_SUCCESS(st)) { return st; }
    }
    const ULONG target=(pos+RTL_NUMBER_OF(packet))%4096;
    const ULONGLONG begin=KeQueryInterruptTime();
    WRITE_REGISTER_ULONG(X->Cp+7,target); ++X->G->Cp.WptrWrites;
    st=GmuP1Ahb(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow,target,begin);
    while (NT_SUCCESS(st))
    {
        st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow);
        if (!NT_SUCCESS(st)) { break; }
        KeMemoryBarrier();
        if (*done==2 && X->G->Cp.Rptr==target && X->G->Cp.ShadowAfter==target &&
            X->G->Cp.WptrAfter==target && READ_REGISTER_ULONG(X->Cp+0x12A)==0 &&
            !(READ_REGISTER_ULONG(X->Gpu+0x210)&~1UL)) { break; }
        if (KeQueryInterruptTime()-begin>=1000000) { X->G->Cp.Reason=16; st=STATUS_IO_TIMEOUT; break; }
        KeStallExecutionProcessor(20);
    }
    J->Rptr=X->G->Cp.Rptr; J->Wptr=X->G->Cp.WptrAfter;
    const ULONG reason=X->G->Cp.Reason;
    const NTSTATUS cpSampled=GmuW2CpSnapshot(X,cpTrace,TRUE,Diag);
    if (!NT_SUCCESS(st)) { X->G->Cp.Reason=reason; } // the first failure, not what the snapshot found
    const NTSTATUS sampled=GmuW2FaultSnapshot(X->S->Smmu,J,f,TRUE,Diag);
    if (!NT_SUCCESS(st)) { return st; } // no speculative base/root restoration after a hang
    if (!NT_SUCCESS(cpSampled)) { return cpSampled; }
    if (!NT_SUCCESS(sampled)) { return sampled; }
    st=EpiSmmuVerifyWddmBoot(X->S->Smmu); if (!NT_SUCCESS(st)) { return st; }
    X->W->W2Extra+=RTL_NUMBER_OF(packet); J->Checks|=2;
    st=GmuW2FaultCheck(f,TRUE); if (!NT_SUCCESS(st)) { return st; }
    J->Checks|=4; return STATUS_SUCCESS;
}
