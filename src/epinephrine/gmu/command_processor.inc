// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
static BOOLEAN GmuG1BasesMatch(const GMU_G1_TRACE* G)
{
    for (ULONG i=0;i<7;++i)
    {
        const ULONG mask=(i==1 || i==3 || i==6) ? 0x1FFFFUL : 0xFFFFFFFFUL;
        if ((G->After[i]&mask)!=(G->Value[i]&mask)) { return FALSE; }
    }
    return TRUE;
}
static NTSTATUS GmuG1Registers(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                                const GMU_GX_TRACE* T,GMU_G1_TRACE* G)
{
    const ULONG regs[]={0x830,0x831,0x800,0x801,0x802,0x804,0x805};
    if (G->Value[1]!=0)
    {
        // Enable installs TTBR1 before G-1; never start the CP with high bases
        // unless those boot mappings are live. CP remains stopped throughout G-1.
        const NTSTATUS configured=EpiSmmuVerifyWddmBoot(S->Smmu);
        if (!NT_SUCCESS(configured)) { G->Reason=12; return configured; }
    }
    PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+0x2000;
    GMU_GX_REG_TRACE guard={};
    const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
    G->Gdscr=guard.Gdscr; G->GxHm=guard.GxHm;
    if (!ready) { G->Reason=guard.Reason; return STATUS_INVALID_DEVICE_STATE; }
    PVOID map=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
    if (map==NULL) { G->Reason=GX_REG_MAP_FAILED; return STATUS_INSUFFICIENT_RESOURCES; }
    NTSTATUS st=STATUS_SUCCESS;
    for (ULONG phase=0;phase<2 && NT_SUCCESS(st);++phase)
    {
        for (ULONG i=0;i<7;++i)
        {
            st=GmuStep(Params,(phase==0 ? 0xC10 : 0xC20)+i);
            if (!NT_SUCCESS(st)) { G->Reason=GX_REG_BREADCRUMB_FAILED; break; }
            const BOOLEAN live=GmuGxRegReady(Cc,S,T,&guard);
            G->Gdscr=guard.Gdscr; G->GxHm=guard.GxHm;
            if (!live) { G->Reason=guard.Reason; st=STATUS_INVALID_DEVICE_STATE; break; }
            volatile ULONG* reg=static_cast<volatile ULONG*>(map)+(regs[i]&0x3FF);
            if (phase==0) { G->Before[i]=READ_REGISTER_ULONG(reg); continue; }
            WRITE_REGISTER_ULONG(reg,G->Value[i]);
            G->After[i]=READ_REGISTER_ULONG(reg); G->Count=i+1;
        }
    }
    if (NT_SUCCESS(st) && G->Value[1]!=0 && !GmuG1BasesMatch(G)) { G->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
    if (NT_SUCCESS(st)) { G->Reason=0; }
    MmUnmapIoSpace(map,PAGE_SIZE); return st;
}
struct GMU_G2_TRACE {
    ULONG Requested, Attempted, Reason;
    NTSTATUS Status;
    ULONG SqeWritten, WptrWrites, FenceStatus, Polls, ShadowBefore, ShadowAfter;
    ULONG SqeBefore, SqeAfter, WptrBefore, WptrAfter, Rptr, RbbmStatus, IntStatus, CpHwFault, CxBusy, Gdscr, GxHm;
    NTSTATUS FaultStatus;
    ULONG Fsr, FarLow, FarHigh, Fsynr, Packet[9];
};
static_assert(sizeof(GMU_G2_TRACE)==140,"G-2 diagnostic ABI");
static VOID GmuG2TraceInit(GMU_G2_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF);
    t->Requested=1; t->Attempted=0; t->Reason=1; t->Status=STATUS_NOT_FOUND;
    t->SqeWritten=0; t->WptrWrites=0; t->FaultStatus=STATUS_NOT_FOUND;

}
static BOOLEAN GmuG2Live(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_G2_TRACE* C)
{
    GMU_GX_REG_TRACE guard={};
    const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
    C->Gdscr=guard.Gdscr; C->GxHm=guard.GxHm;
    // The caller will stop the session, but the VSync interrupt keeps calling the GPU ISR until the disarm.
    if (!ready) { EpiGpuIrqSuspend(); C->Reason=guard.Reason; }
    return ready;
}
static NTSTATUS GmuG2Guard(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                             const GMU_GX_TRACE* T,GMU_G2_TRACE* C,ULONG Step)
{
    const NTSTATUS st=GmuStep(Params,Step);
    if (!NT_SUCCESS(st)) { C->Reason=GX_REG_BREADCRUMB_FAILED; return st; }
    return GmuG2Live(S,Cc,T,C) ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE;
}
static NTSTATUS GmuCpFenceWait(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,
                                 GMU_G2_TRACE* C,volatile ULONG* Wptr,ULONG Target,
                                 volatile ULONG* Mask=NULL,ULONG* MaskReadback=NULL)
{
    for (ULONG i=0;;++i)
    {
        C->FenceStatus=READ_REGISTER_ULONG(GmuReg(S,0x23B13));
        if (!(C->FenceStatus&1)) { return STATUS_SUCCESS; }
        if (i==200) { C->Reason=10; return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(10);
        if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
        if (Mask!=NULL)
        {
            const ULONG mask=READ_REGISTER_ULONG(Mask);
            if (MaskReadback!=NULL) { *MaskReadback=mask; }
            if (mask!=0) { C->Reason=15; return STATUS_INVALID_DEVICE_STATE; }
        }
        WRITE_REGISTER_ULONG(Wptr,Target); KeMemoryBarrier(); ++C->WptrWrites;
    }
}
static NTSTATUS GmuCpIdleWait(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,
                                GMU_G2_TRACE* C,volatile ULONG* Shadow,volatile ULONG* Gpu,
                                ULONG Target,ULONG ErrorMask=0)
{
    for (ULONG i=0;;++i)
    {
        C->Polls=i;
        if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
        KeMemoryBarrier(); C->ShadowAfter=*Shadow;
        C->RbbmStatus=READ_REGISTER_ULONG(Gpu+0x210);
        C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
        if (C->IntStatus&ErrorMask) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
        if (C->ShadowAfter==Target && (C->RbbmStatus&~1UL)==0 && (C->CxBusy&(1UL<<23))==0) { return STATUS_SUCCESS; }
        if (i==10000) { C->Reason=9; return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(100);
    }
}
static NTSTATUS GmuG2Start(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                             const GMU_GX_TRACE* T,GMU_G2_TRACE* C)
{
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0xD00); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    GMU_REGION* sqe=GmuFind(S,GmuG1Iova[0],GmuG1Size[0]);
    if (S->Smmu==NULL || sqe==NULL || ring==NULL || shadow==NULL ||
        sqe->Va==NULL || ring->Va==NULL || shadow->Va==NULL || !sqe->Mapped || !ring->Mapped || !shadow->Mapped ||
        sqe->Flags!=GmuG1Flags[0] || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2])
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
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
        st=GmuG2Guard(S,Params,Cc,T,C,0xD01);
        if (NT_SUCCESS(st))
        {
            KeMemoryBarrier(); C->ShadowBefore=*rptr;
            C->SqeBefore=READ_REGISTER_ULONG(cp+8); C->WptrBefore=READ_REGISTER_ULONG(cp+7);
            BOOLEAN empty=C->ShadowBefore==0 && C->WptrBefore==0;
            for (ULONG i=0;i<9;++i) { if (static_cast<volatile ULONG*>(ring->Va)[i]!=0) { empty=FALSE; } }
            if (!empty) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xD02);
            if (NT_SUCCESS(st))
            {
                C->Attempted=1; C->SqeWritten=1;
                WRITE_REGISTER_ULONG(cp+8,1);
                KeMemoryBarrier(); C->SqeAfter=READ_REGISTER_ULONG(cp+8);
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xD03);
            if (NT_SUCCESS(st))
            {
                const ULONG packet[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
                RtlCopyMemory(ring->Va,packet,sizeof(packet)); KeMemoryBarrier();
                RtlCopyMemory(C->Packet,ring->Va,sizeof(C->Packet));
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xD04);
            if (NT_SUCCESS(st)) { WRITE_REGISTER_ULONG(cp+7,9); KeMemoryBarrier(); ++C->WptrWrites; }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xD05);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,9); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xD06);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,9); }
        }
        // Only sample GX registers while the OOB lease and power guard still hold. Preserve the first error.
        const ULONG firstReason=C->Reason;
        const NTSTATUS sampled=GmuG2Guard(S,Params,Cc,T,C,0xD07);
        if (NT_SUCCESS(sampled))
        {
            C->ShadowAfter=*rptr; C->Rptr=READ_REGISTER_ULONG(cp+6); C->WptrAfter=READ_REGISTER_ULONG(cp+7);
            C->CpHwFault=READ_REGISTER_ULONG(cp+0x21);
            C->RbbmStatus=READ_REGISTER_ULONG(gpu+0x210); C->IntStatus=READ_REGISTER_ULONG(gpu+0x201);
            C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
    }
    if (S->Smmu!=NULL)
    {
        ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
        C->FaultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
        if (NT_SUCCESS(C->FaultStatus))
        { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
    }
    if (NT_SUCCESS(st)) { C->Reason=0; }
    for (ULONG i=0;i<2;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
