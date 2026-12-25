// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// GX probe diagnostic ABI: all fields are DWORDs; no compiler-dependent BOOLEAN padding.
struct GMU_GX_TRACE {
    ULONG Attempted;
    NTSTATUS OobStatus;
    ULONG OobPolls, OobInfo;
    NTSTATUS HaltStatus;
    ULONG HaltPolls[2], HaltAck[2];
    NTSTATUS SlumberStatus, BusyStatus;
    ULONG BusyPolls, PowerCounterOriginal, QueueEmpty[2];
    NTSTATUS RpmhStopStatus;
    ULONG RpmhStopPolls;
    NTSTATUS IdleStatus;
    ULONG IdlePolls, IdleLast, BusyLast, RpmhStopLast;
    NTSTATUS BreadcrumbStatus;
    ULONG PowerCounterSaved;
    NTSTATUS PowerCounterRestoreStatus;
    ULONG Snap[5][12];
};
static_assert(sizeof(GMU_GX_TRACE)==340,"GX diagnostic ABI");
static NTSTATUS GmuGxStep(HANDLE Params, ULONG Step, GMU_GX_TRACE* T)
{
    const NTSTATUS st=GmuStep(Params,Step);
    if (!NT_SUCCESS(st) && NT_SUCCESS(T->BreadcrumbStatus)) { T->BreadcrumbStatus=st; }
    return st;
}
static VOID GmuGxSnap(GMU_TEST* S, volatile ULONG* Cc, GMU_GX_TRACE* T, ULONG Stage)
{
    // The caller stamps the phase once; all accesses stay in CX/RSCC/GPU_CC, never RBBM/CP.
    ULONG* v=T->Snap[Stage];
    volatile ULONG* r=static_cast<volatile ULONG*>(S->Maps[5]);
    v[1]=READ_REGISTER_ULONG(Cc+0x100C/4);
    v[2]=READ_REGISTER_ULONG(GmuReg(S,0x1F8D0));
    v[3]=READ_REGISTER_ULONG(GmuReg(S,R_GMU_RPMH_POWER_STATE));
    const ULONG offsets[]={0xD18,0xFB8,0x1258,0x14F8};
    for (ULONG i=0;i<RTL_NUMBER_OF(offsets);++i) { v[4+i]=READ_REGISTER_ULONG(r+offsets[i]/4); }
    v[8]=READ_REGISTER_ULONG(r+0x101); v[9]=READ_REGISTER_ULONG(r+0x004);
    v[10]=READ_REGISTER_ULONG(GmuReg(S,0x23B0C)); v[11]=READ_REGISTER_ULONG(Cc);
    ULONG cbar=0xFFFFFFFF;
    S->SmmuCbar[Stage][1]=static_cast<ULONG>(EpiSmmuQueryCbar(S->Smmu,&cbar));
    S->SmmuCbar[Stage][2]=cbar;
}
static NTSTATUS GmuGxWait(volatile ULONG* Reg, ULONG Mask, ULONG Value, ULONG DelayUs, ULONG Limit,
                           ULONG* Polls, ULONG* Last)
{
    for (ULONG i=0;i<=Limit;++i)
    {
        *Polls=i; *Last=READ_REGISTER_ULONG(Reg);
        if ((*Last&Mask)==Value) { return STATUS_SUCCESS; }
        if (i!=Limit) { KeStallExecutionProcessor(DelayUs); }
    }
    return STATUS_IO_TIMEOUT;
}
enum GMU_GX_REG_REASON {
    GX_REG_READ=0, GX_REG_NOT_REACHED=1, GX_REG_NO_ACK=2, GX_REG_GDSC_OFF=3,
    GX_REG_HM_OFF=4, GX_REG_MAP_FAILED=5, GX_REG_BREADCRUMB_FAILED=6
};
struct GMU_GX_REG_TRACE { ULONG Attempted, Reason, Gdscr, GxHm, Count, Value[6]; };
static_assert(sizeof(GMU_GX_REG_TRACE)==44,"GX register diagnostic ABI");
struct GMU_GX_HALT_TRACE {
    ULONG Attempted, Reason, Gdscr, GxHm, Count;
    NTSTATUS Status, CxIdleStatus;
    ULONG Before[4], After[4], FinalCx[2], CxPolls;
};
static_assert(sizeof(GMU_GX_HALT_TRACE)==72,"GX halt-clear diagnostic ABI");
static BOOLEAN GmuGxRegReady(volatile ULONG* Cc, GMU_TEST* S, const GMU_GX_TRACE* T, GMU_GX_REG_TRACE* R)
{
    R->Gdscr=READ_REGISTER_ULONG(Cc+0x100C/4);
    R->GxHm=READ_REGISTER_ULONG(GmuReg(S,0x1F8D0));
    if (!NT_SUCCESS(T->OobStatus)) { R->Reason=GX_REG_NO_ACK; return FALSE; }
    if (!(R->Gdscr&0x80000000UL)) { R->Reason=GX_REG_GDSC_OFF; return FALSE; }
    if (R->GxHm&0xC0) { R->Reason=GX_REG_HM_OFF; return FALSE; }
    return TRUE;
}
static NTSTATUS GmuGxClearHalt(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc,
                               const GMU_GX_TRACE* T, volatile ULONG* Gpu, GMU_GX_HALT_TRACE* H)
{
    volatile ULONG* cx=static_cast<volatile ULONG*>(S->Maps[6])+0x45;
    volatile ULONG* regs[]={cx,cx+1,Gpu+0x016,Gpu+0x017};
    for (ULONG phase=0;phase<3;++phase)
    {
        const NTSTATUS st=GmuStep(Params,phase==0 ? 0x7CE : 0x7D5+phase);
        if (!NT_SUCCESS(st)) { H->Reason=GX_REG_BREADCRUMB_FAILED; return st; }
        GMU_GX_REG_TRACE guard={};
        const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
        H->Gdscr=guard.Gdscr; H->GxHm=guard.GxHm;
        if (!ready) { H->Reason=guard.Reason; return STATUS_INVALID_DEVICE_STATE; }
        if (phase==0)
        {
            for (ULONG i=0;i<4;++i) { H->Before[i]=READ_REGISTER_ULONG(regs[i]); }
            continue;
        }
        const ULONG i=(phase-1)*2;
        H->Attempted=1;
        WRITE_REGISTER_ULONG(regs[i],0);
        // Immediate readback drains the posted write; no persistence/guard operation in between.
        H->After[i]=READ_REGISTER_ULONG(regs[i]);
        H->After[i+1]=READ_REGISTER_ULONG(regs[i+1]);
        H->Count=phase;
        if (H->After[i]!=0) { H->Reason=7; return STATUS_IO_DEVICE_ERROR; }
    }
    H->Reason=0; return STATUS_SUCCESS;
}
static NTSTATUS GmuGxCxHaltIdle(GMU_TEST* S, HANDLE Params, GMU_GX_HALT_TRACE* H)
{
    const NTSTATUS st=GmuStep(Params,0x7D8); if (!NT_SUCCESS(st)) { return st; }
    volatile ULONG* cx=static_cast<volatile ULONG*>(S->Maps[6])+0x45;
    for (ULONG i=0;i<=100;++i)
    {
        H->CxPolls=i;
        H->FinalCx[0]=READ_REGISTER_ULONG(cx); H->FinalCx[1]=READ_REGISTER_ULONG(cx+1);
        // ACK may remain asserted with HALT=0; retain it for diagnostics only.
        if (H->FinalCx[0]==0) { return STATUS_SUCCESS; }
        if (i!=100) { KeStallExecutionProcessor(100); }
    }
    return STATUS_IO_TIMEOUT;
}
static VOID GmuGxReadReg(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc,
                         const GMU_GX_TRACE* T, GMU_GX_REG_TRACE* R, GMU_GX_HALT_TRACE* Halt = NULL)
{
    if (!GmuGxRegReady(Cc,S,T,R)) { return; }
    PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE;
    PVOID map=MmMapIoSpaceEx(pa,PAGE_SIZE,(Halt!=NULL ? PAGE_READWRITE : PAGE_READONLY)|PAGE_NOCACHE);
    if (map==NULL) { R->Reason=GX_REG_MAP_FAILED; return; }
    // A failed diagnostic read preparation must not prevent the mandatory OOB release/slumber path.
    const ULONG dwords[]={0x210,0x213,0x201,0x0AE,0x016,0x017};
    static_assert(RTL_NUMBER_OF(dwords)==RTL_NUMBER_OF(R->Value),"GX register diagnostic count");
    for (ULONG i=0;i<RTL_NUMBER_OF(dwords);++i)
    {
        if (!NT_SUCCESS(GmuStep(Params,0x7C8+i))) { R->Reason=GX_REG_BREADCRUMB_FAILED; break; }
        if (!GmuGxRegReady(Cc,S,T,R)) { break; } // recheck after every flush, still under the same OOB lease
        R->Attempted=1; R->Reason=GX_REG_READ;
        R->Value[i]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(map)+dwords[i]);
        R->Count=i+1;
    }
    if (Halt!=NULL && R->Count==RTL_NUMBER_OF(R->Value) && R->Reason==GX_REG_READ)
    { Halt->Status=GmuGxClearHalt(S,Params,Cc,T,static_cast<volatile ULONG*>(map),Halt); }
    MmUnmapIoSpace(map,PAGE_SIZE);
}
