// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_G3_TRACE {
    GMU_G2_TRACE Cp;
    ULONG ScratchBefore, ScratchAfter, DataBefore[4], DataAfter[4], Packet[11];
    ULONG CpInterrupt, CpProtect, CpStatus1, Checks, Prepared;
};
static_assert(sizeof(GMU_G3_TRACE)==244,"G-3 diagnostic ABI");
static const ULONG GmuG3Packet[]={
    0x48088501,0xCAFE0001,
    0x703D8003,0x70017000,0,0xCAFE0002,
    0x703E8003,0x00040885,0x70017008,0,
    0x70268000
};
static_assert(RTL_NUMBER_OF(GmuG3Packet)==11,"G-3 packet count");
static VOID GmuG3TraceInit(GMU_G3_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF);
    GmuG2TraceInit(&t->Cp); t->Checks=0; t->Prepared=0;
}
static NTSTATUS GmuG3Submit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                              const GMU_GX_TRACE* T,GMU_G3_TRACE* G)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0xE00); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x7010 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* data=reinterpret_cast<volatile ULONG*>(static_cast<UCHAR*>(ring->Va)+0x7000);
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
        st=GmuG2Guard(S,Params,Cc,T,C,0xE01);
        if (NT_SUCCESS(st))
        {
            KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
            G->ScratchBefore=READ_REGISTER_ULONG(cp+0x85);
            const ULONG meInit[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
            BOOLEAN previous=C->ShadowBefore==9 && C->WptrBefore==9;
            for (ULONG i=0;i<9;++i)
            { if (static_cast<volatile ULONG*>(ring->Va)[i]!=meInit[i]) { previous=FALSE; } }
            if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xE02);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=0;i<4;++i) { data[i]=0xFFFFFFFF; G->DataBefore[i]=data[i]; }
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+9,GmuG3Packet,sizeof(GmuG3Packet));
                KeMemoryBarrier();
                RtlCopyMemory(G->Packet,static_cast<ULONG*>(ring->Va)+9,sizeof(G->Packet)); G->Prepared=1;
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xE03);
            if (NT_SUCCESS(st))
            { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,20); KeMemoryBarrier(); ++C->WptrWrites; }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xE04);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,20); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xE05);
            if (NT_SUCCESS(st))
            { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,20,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        // Each diagnostic GX read gets its own flushed breadcrumb; RAM remains safe to sample separately.
        volatile ULONG* diagRegs[]={cp+0x85,cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,gpu+0x210,gpu+0x201};
        ULONG* diagValues[]={&G->ScratchAfter,&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,
                             &G->CpProtect,&G->CpStatus1,&C->RbbmStatus,&C->IntStatus};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0xE10+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<4;++i) { G->DataAfter[i]=data[i]; }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        if (G->Prepared)
        {
            G->Checks=(G->ScratchAfter==0xCAFE0001 ? 1UL : 0) | (G->DataAfter[0]==0xCAFE0002 ? 2UL : 0) |
                      (G->DataAfter[2]==0xCAFE0001 ? 4UL : 0) | (G->DataAfter[1]==0xFFFFFFFF ? 8UL : 0) |
                      (G->DataAfter[3]==0xFFFFFFFF ? 16UL : 0);
        }
        if (NT_SUCCESS(st) && G->Checks!=0x1F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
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
struct GMU_G3B_TRACE {
    GMU_G2_TRACE Cp;
    ULONG ScratchBefore, ScratchAfter, DataBefore[6], DataAfter[6], Packet[5];
    ULONG CpInterrupt, CpProtect, CpStatus1, Checks, Prepared;
};
static_assert(sizeof(GMU_G3B_TRACE)==236,"G-3b diagnostic ABI");
static const ULONG GmuG3bPacket[]={0x70460004,0x00000004,0x70017010,0,0xCAFE0003};
static VOID GmuG3bTraceInit(GMU_G3B_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF);
    GmuG2TraceInit(&t->Cp); t->Checks=0; t->Prepared=0;
}
static NTSTATUS GmuG3bSubmit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                               const GMU_GX_TRACE* T,GMU_G3B_TRACE* G)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0xF00); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x7018 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* data=reinterpret_cast<volatile ULONG*>(static_cast<UCHAR*>(ring->Va)+0x7000);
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
        st=GmuG2Guard(S,Params,Cc,T,C,0xF01);
        if (NT_SUCCESS(st))
        {
            KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
            G->ScratchBefore=READ_REGISTER_ULONG(cp+0x85);
            const ULONG expected[]={0xCAFE0002,0xFFFFFFFF,0xCAFE0001,0xFFFFFFFF};
            const ULONG meInit[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
            BOOLEAN previous=C->ShadowBefore==20 && C->WptrBefore==20;
            for (ULONG i=0;i<4;++i)
            { G->DataBefore[i]=data[i]; if (G->DataBefore[i]!=expected[i]) { previous=FALSE; } }
            for (ULONG i=0;i<9;++i)
            { if (static_cast<volatile ULONG*>(ring->Va)[i]!=meInit[i]) { previous=FALSE; } }
            for (ULONG i=0;i<11;++i)
            { if (static_cast<volatile ULONG*>(ring->Va)[9+i]!=GmuG3Packet[i]) { previous=FALSE; } }
            if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xF02);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=4;i<6;++i) { data[i]=0xFFFFFFFF; G->DataBefore[i]=data[i]; }
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+20,GmuG3bPacket,sizeof(GmuG3bPacket));
                KeMemoryBarrier();
                RtlCopyMemory(G->Packet,static_cast<ULONG*>(ring->Va)+20,sizeof(G->Packet)); G->Prepared=1;
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xF03);
            if (NT_SUCCESS(st))
            { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,25); KeMemoryBarrier(); ++C->WptrWrites; }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xF04);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,25); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0xF05);
            if (NT_SUCCESS(st))
            { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,25,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        volatile ULONG* diagRegs[]={cp+0x85,cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,gpu+0x210,gpu+0x201};
        ULONG* diagValues[]={&G->ScratchAfter,&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,
                             &G->CpProtect,&G->CpStatus1,&C->RbbmStatus,&C->IntStatus};
        const ULONG firstReason=C->Reason;
        NTSTATUS sampled=STATUS_SUCCESS;
        for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
        {
            sampled=GmuG2Guard(S,Params,Cc,T,C,0xF10+i); if (!NT_SUCCESS(sampled)) { break; }
            *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
        }
        C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
        KeMemoryBarrier(); C->ShadowAfter=*rptr;
        for (ULONG i=0;i<6;++i) { G->DataAfter[i]=data[i]; }
        if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
        else if (!NT_SUCCESS(sampled)) { st=sampled; }
        if (G->Prepared)
        {
            for (ULONG i=0;i<4;++i) { if (G->DataAfter[i]==G->DataBefore[i]) { G->Checks|=1UL<<i; } }
            if (G->DataAfter[4]==0xCAFE0003) { G->Checks|=1UL<<4; }
            if (G->DataAfter[5]==0xFFFFFFFF) { G->Checks|=1UL<<5; }
        }
        if (NT_SUCCESS(st) && G->Checks!=0x3F) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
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
struct GMU_G3C_TRACE {
    GMU_G2_TRACE Cp;
    ULONG ScratchBefore, ScratchAfter, DataBefore[8], DataAfter[8], Packet[5];
    ULONG CpInterrupt, CpProtect, CpStatus1, Checks, Prepared;
    ULONG MaskBefore, MaskAtSubmit, MaskAfter, StatusBefore, UnmaskedBefore, IrqPolls;
    ULONG StatusFirst, UnmaskedFirst, StatusLast, UnmaskedLast, ClearAttempted, StatusAfterClear, UnmaskedAfterClear;
};
static_assert(sizeof(GMU_G3C_TRACE)==304,"G-3c diagnostic ABI");
static const ULONG GmuG3cPacket[]={0x70460004,0x80000004,0x70017018,0,0xCAFE0004};
static VOID GmuG3cTraceInit(GMU_G3C_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF);
    GmuG2TraceInit(&t->Cp); t->Checks=0; t->Prepared=0; t->ClearAttempted=0;
}
static NTSTATUS GmuG3cSubmit(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                               const GMU_GX_TRACE* T,GMU_G3C_TRACE* G)
{
    GMU_G2_TRACE* C=&G->Cp;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x1000); if (!NT_SUCCESS(st)) { return st; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x7020 || shadow->Iova!=0x70020000)
    { C->Reason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* data=reinterpret_cast<volatile ULONG*>(static_cast<UCHAR*>(ring->Va)+0x7000);
    PVOID maps[2]={}; const ULONG offsets[]={0,0x2000}; BOOLEAN maskVerified=FALSE;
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
        volatile ULONG* initialRegs[]={gpu+0x38,gpu+0x201,GmuReg(S,0x23B15)};
        ULONG* initialValues[]={&G->MaskBefore,&G->StatusBefore,&G->UnmaskedBefore};
        for (ULONG i=0;i<3;++i)
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1001+i); if (!NT_SUCCESS(st)) { break; }
            *initialValues[i]=READ_REGISTER_ULONG(initialRegs[i]);
        }
        if (NT_SUCCESS(st))
        {
            if (G->MaskBefore!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
            else { maskVerified=TRUE; }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1004);
            if (NT_SUCCESS(st))
            {
                KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7);
                G->ScratchBefore=READ_REGISTER_ULONG(cp+0x85);
                const ULONG expected[]={0xCAFE0002,0xFFFFFFFF,0xCAFE0001,0xFFFFFFFF,0xCAFE0003,0xFFFFFFFF};
                const ULONG meInit[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
                BOOLEAN previous=C->ShadowBefore==25 && C->WptrBefore==25;
                for (ULONG i=0;i<6;++i)
                { G->DataBefore[i]=data[i]; if (G->DataBefore[i]!=expected[i]) { previous=FALSE; } }
                for (ULONG i=0;i<9;++i)
                { if (static_cast<volatile ULONG*>(ring->Va)[i]!=meInit[i]) { previous=FALSE; } }
                for (ULONG i=0;i<11;++i)
                { if (static_cast<volatile ULONG*>(ring->Va)[9+i]!=GmuG3Packet[i]) { previous=FALSE; } }
                for (ULONG i=0;i<5;++i)
                { if (static_cast<volatile ULONG*>(ring->Va)[20+i]!=GmuG3bPacket[i]) { previous=FALSE; } }
                if (!previous) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1005);
            if (NT_SUCCESS(st))
            {
                for (ULONG i=6;i<8;++i) { data[i]=0xFFFFFFFF; G->DataBefore[i]=data[i]; }
                RtlCopyMemory(static_cast<ULONG*>(ring->Va)+25,GmuG3cPacket,sizeof(GmuG3cPacket));
                KeMemoryBarrier();
                RtlCopyMemory(G->Packet,static_cast<ULONG*>(ring->Va)+25,sizeof(G->Packet)); G->Prepared=1;
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1006);
            if (NT_SUCCESS(st))
            {
                G->MaskAtSubmit=READ_REGISTER_ULONG(gpu+0x38);
                if (G->MaskAtSubmit!=0) { C->Reason=15; st=STATUS_INVALID_DEVICE_STATE; }
                else { C->Attempted=1; WRITE_REGISTER_ULONG(cp+7,30); KeMemoryBarrier(); ++C->WptrWrites; }
            }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1007);
            if (NT_SUCCESS(st)) { st=GmuCpFenceWait(S,Cc,T,C,cp+7,30,gpu+0x38,&G->MaskAtSubmit); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1008);
            if (NT_SUCCESS(st)) { st=GmuCpIdleWait(S,Cc,T,C,rptr,gpu,30,(1UL<<1)|(1UL<<9)|(1UL<<24)); }
        }
        if (NT_SUCCESS(st))
        {
            st=GmuG2Guard(S,Params,Cc,T,C,0x1009);
            if (NT_SUCCESS(st)) for (ULONG i=0;;++i)
            {
                G->IrqPolls=i;
                if (!GmuG2Live(S,Cc,T,C)) { st=STATUS_INVALID_DEVICE_STATE; break; }
                G->UnmaskedLast=READ_REGISTER_ULONG(GmuReg(S,0x23B15));
                G->StatusLast=READ_REGISTER_ULONG(gpu+0x201);
                if ((G->StatusLast&(1UL<<20)) && G->StatusFirst==0xFFFFFFFF) { G->StatusFirst=i; }
                if ((G->UnmaskedLast&(1UL<<20)) && G->UnmaskedFirst==0xFFFFFFFF) { G->UnmaskedFirst=i; }
                if (G->StatusLast&(1UL<<23)) { C->Reason=11; st=STATUS_IO_DEVICE_ERROR; break; }
                if (G->StatusLast&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; st=STATUS_IO_DEVICE_ERROR; break; }
                if ((G->StatusFirst!=0xFFFFFFFF && G->UnmaskedFirst!=0xFFFFFFFF) || i==100) { break; }
                KeStallExecutionProcessor(10);
            }
        }
        if (C->Attempted)
        {
            // Clear only bit20 after any publication attempt, even if persistence fails; never access GX when unsafe.
            const ULONG firstReason=C->Reason;
            const NTSTATUS step=GmuStep(Params,0x100A);
            const BOOLEAN live=GmuG2Live(S,Cc,T,C);
            if (live)
            { G->ClearAttempted=1; WRITE_REGISTER_ULONG(gpu+0x37,1UL<<20); KeMemoryBarrier(); }
            if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
            else if (!NT_SUCCESS(step)) { C->Reason=GX_REG_BREADCRUMB_FAILED; st=step; }
            else if (!live) { st=STATUS_INVALID_DEVICE_STATE; }
            volatile ULONG* afterRegs[]={gpu+0x201,GmuReg(S,0x23B15)};
            ULONG* afterValues[]={&G->StatusAfterClear,&G->UnmaskedAfterClear};
            for (ULONG i=0;i<2;++i)
            {
                const ULONG prior=C->Reason;
                const NTSTATUS sampled=GmuG2Guard(S,Params,Cc,T,C,0x100B+i);
                if (NT_SUCCESS(sampled)) { *afterValues[i]=READ_REGISTER_ULONG(afterRegs[i]); }
                if (!NT_SUCCESS(st)) { C->Reason=prior; }
                else if (!NT_SUCCESS(sampled)) { st=sampled; }
                if (!NT_SUCCESS(sampled)) { break; }
            }
        }
        if (maskVerified)
        {
            const ULONG prior=C->Reason;
            const NTSTATUS sampled=GmuG2Guard(S,Params,Cc,T,C,0x100D);
            if (NT_SUCCESS(sampled)) { G->MaskAfter=READ_REGISTER_ULONG(gpu+0x38); }
            if (!NT_SUCCESS(st)) { C->Reason=prior; }
            else if (!NT_SUCCESS(sampled)) { st=sampled; }
            volatile ULONG* diagRegs[]={cp+0x85,cp+6,cp+7,cp+0x21,cp+0x23,cp+0x24,cp+0x25,gpu+0x210,gpu+0x201};
            ULONG* diagValues[]={&G->ScratchAfter,&C->Rptr,&C->WptrAfter,&C->CpHwFault,&G->CpInterrupt,
                                 &G->CpProtect,&G->CpStatus1,&C->RbbmStatus,&C->IntStatus};
            const ULONG firstReason=C->Reason;
            NTSTATUS sampledDiag=STATUS_SUCCESS;
            for (ULONG i=0;i<RTL_NUMBER_OF(diagRegs);++i)
            {
                sampledDiag=GmuG2Guard(S,Params,Cc,T,C,0x1010+i); if (!NT_SUCCESS(sampledDiag)) { break; }
                *diagValues[i]=READ_REGISTER_ULONG(diagRegs[i]);
            }
            C->CxBusy=READ_REGISTER_ULONG(GmuReg(S,0x23B0C));
            KeMemoryBarrier(); C->ShadowAfter=*rptr;
            for (ULONG i=0;i<8;++i) { G->DataAfter[i]=data[i]; }
            if (!NT_SUCCESS(st)) { C->Reason=firstReason; }
            else if (!NT_SUCCESS(sampledDiag)) { st=sampledDiag; }
            if (G->Prepared)
            {
                for (ULONG i=0;i<6;++i) { if (G->DataAfter[i]==G->DataBefore[i]) { G->Checks|=1UL<<i; } }
                if (G->DataAfter[6]==0xCAFE0004) { G->Checks|=1UL<<6; }
                if (G->DataAfter[7]==0xFFFFFFFF) { G->Checks|=1UL<<7; }
            }
            if (NT_SUCCESS(st) && G->Checks!=0xFF) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
        }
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
