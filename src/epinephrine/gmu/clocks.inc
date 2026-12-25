// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_CLOCK_RCG {
    ULONG CmdOffset, CfgOffset, OriginalCmd, OriginalCfg, TargetCfg;
    ULONG SetCmd, SetCfg, SetPolls, RestoreCmd, RestoreCfg, RestorePolls, PendingPolls;
};
static_assert(sizeof(GMU_CLOCK_RCG)==48,"clock RCG diagnostic ABI");
struct GMU_CLOCK_TRACE {
    BOOLEAN Attempted, Saved, Changed[2];
    NTSTATUS Status, RestoreStatus;
    // Before enable, after enable, before disable, after disable, other-bit XORs (enable/disable),
    // vote added by us, enable write issued, disable write issued.
    ULONG Gcc[9];
    GMU_CLOCK_RCG Rcgs[2]; // GMU, hub
    ULONG Branches[3][3]; // before setup / after setup / after restore; cx_gmu, hub_cx_int, hub_aon
};
static VOID GmuClockDiag(HANDLE Diag, const GMU_CLOCK_TRACE* T)
{
    EpiSetDword(Diag,L"GpuGmuClockStatus",static_cast<ULONG>(T->Status));
    EpiSetDword(Diag,L"GpuGmuClockRestoreStatus",static_cast<ULONG>(T->RestoreStatus));
    EpiSetValue(Diag,L"GpuGmuClockGcc",REG_BINARY,T->Gcc,sizeof(T->Gcc));
    EpiSetValue(Diag,L"GpuGmuClockRcgs",REG_BINARY,T->Rcgs,sizeof(T->Rcgs));
    EpiSetValue(Diag,L"GpuGmuClockBranches",REG_BINARY,T->Branches,sizeof(T->Branches));
}
static VOID GmuClockBranches(volatile ULONG* Cc, GMU_CLOCK_TRACE* T, ULONG Stage)
{
    const ULONG offsets[]={0x1098,0x1204,0x1178};
    for (ULONG i=0;i<RTL_NUMBER_OF(offsets);++i)
    { T->Branches[Stage][i]=READ_REGISTER_ULONG(Cc+offsets[i]/4); }
}
static NTSTATUS GmuClockWait(volatile ULONG* Cmd, ULONG* Polls, ULONG* Last)
{
    for (ULONG i=0;i<=50;++i)
    {
        *Polls=i; *Last=READ_REGISTER_ULONG(Cmd);
        if (!(*Last&1)) { return STATUS_SUCCESS; }
        if (i!=50) { KeStallExecutionProcessor(10); }
    }
    return STATUS_IO_TIMEOUT;
}
static NTSTATUS GmuClockApply(HANDLE Params, volatile ULONG* Cc, GMU_CLOCK_TRACE* T,
                              ULONG Index, BOOLEAN Restore, ULONG Step)
{
    GMU_CLOCK_RCG* r=&T->Rcgs[Index];
    volatile ULONG* cmd=Cc+r->CmdOffset/4;
    volatile ULONG* cfg=Cc+r->CfgOffset/4;
    NTSTATUS st=GmuStep(Params,Step); if (!NT_SUCCESS(st)) { return st; }
    if (Restore)
    {
        // Do not rewrite a pending RCG transaction after an UPDATE timeout.
        st=GmuClockWait(cmd,&r->PendingPolls,&r->RestoreCmd);
        r->RestoreCfg=READ_REGISTER_ULONG(cfg);
        if (!NT_SUCCESS(st)) { return st; }
    }
    const ULONG value=Restore ? r->OriginalCfg : r->TargetCfg;
    if (!Restore) { T->Changed[Index]=TRUE; } // includes a shadow CFG write even if the later breadcrumb fails
    WRITE_REGISTER_ULONG(cfg,value);
    st=GmuStep(Params,Step+1); if (!NT_SUCCESS(st)) { return st; }
    WRITE_REGISTER_ULONG(cmd,READ_REGISTER_ULONG(cmd)|1UL);
    // Poll immediately: a registry flush between UPDATE and polling would distort the 500-us wait/count.
    ULONG last=0;
    st=GmuClockWait(cmd,Restore ? &r->RestorePolls : &r->SetPolls,&last);
    const ULONG readback=READ_REGISTER_ULONG(cfg);
    if (Restore) { r->RestoreCmd=last; r->RestoreCfg=readback; }
    else { r->SetCmd=last; r->SetCfg=readback; }
    if (!NT_SUCCESS(st)) { return st; }
    st=GmuStep(Params,Step+2); if (!NT_SUCCESS(st)) { return st; }
    return !(last&0x80000000UL) && readback==value ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
}
static NTSTATUS GmuClockSetup(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc, GMU_CLOCK_TRACE* T)
{
    T->Attempted=TRUE;
    NTSTATUS st=GmuStep(Params,0x6E0); if (!NT_SUCCESS(st)) { return st; }
    GmuClockBranches(Cc,T,0);
    if (READ_REGISTER_ULONG(GmuReg(S,R_CM3_SYSRESET))!=1 ||
        (READ_REGISTER_ULONG(Cc+0x100C/4)&0x80000001UL)!=1 ||
        (READ_REGISTER_ULONG(GmuReg(S,0x1F8D0))&0xC0)!=0xC0 ||
        (T->Branches[0][0]&0x80000000UL)!=0) { return STATUS_INVALID_DEVICE_STATE; }
    for (ULONG i=0;i<RTL_NUMBER_OF(T->Rcgs);++i)
    {
        T->Rcgs[i].OriginalCmd=READ_REGISTER_ULONG(Cc+T->Rcgs[i].CmdOffset/4);
        T->Rcgs[i].OriginalCfg=READ_REGISTER_ULONG(Cc+T->Rcgs[i].CfgOffset/4);
    }
    // This opt-in test owns an XO -> GPLL0_DIV -> XO transition only.
    for (ULONG i=0;i<RTL_NUMBER_OF(T->Rcgs);++i)
    { if ((T->Rcgs[i].OriginalCmd&1) || T->Rcgs[i].OriginalCfg!=0) { return STATUS_INVALID_DEVICE_STATE; } }
    T->Saved=TRUE;
    st=GmuStep(Params,0x6E1); if (!NT_SUCCESS(st)) { return st; }
    volatile ULONG* vote=static_cast<volatile ULONG*>(S->Maps[7]);
    T->Gcc[0]=READ_REGISTER_ULONG(vote); // fresh read after flushing; never replay an earlier shared-register snapshot
    if (!(T->Gcc[0]&0x10000UL))
    {
        T->Gcc[6]=1; T->Gcc[7]=1;
        WRITE_REGISTER_ULONG(vote,T->Gcc[0]|0x10000UL);
        T->Gcc[1]=READ_REGISTER_ULONG(vote);
        T->Gcc[4]=(T->Gcc[1]^T->Gcc[0])&~0x10000UL;
        if (!(T->Gcc[1]&0x10000UL)) { return STATUS_IO_DEVICE_ERROR; }
        KeStallExecutionProcessor(10); // BRANCH_HALT_DELAY, no halt-status register
    }
    else { T->Gcc[1]=T->Gcc[0]; T->Gcc[4]=0; }
    st=GmuClockApply(Params,Cc,T,0,FALSE,0x6E2); if (!NT_SUCCESS(st)) { return st; }
    st=GmuClockApply(Params,Cc,T,1,FALSE,0x6E5); if (!NT_SUCCESS(st)) { return st; }
    st=GmuStep(Params,0x6E8); if (!NT_SUCCESS(st)) { return st; }
    GmuClockBranches(Cc,T,1);
    for (ULONG i=0;i<RTL_NUMBER_OF(T->Rcgs);++i)
    {
        GMU_CLOCK_RCG* r=&T->Rcgs[i];
        r->SetCmd=READ_REGISTER_ULONG(Cc+r->CmdOffset/4); r->SetCfg=READ_REGISTER_ULONG(Cc+r->CfgOffset/4);
        if ((r->SetCmd&0x80000001UL)!=0 || r->SetCfg!=r->TargetCfg) { return STATUS_IO_DEVICE_ERROR; }
    }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuClockRestore(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc, GMU_CLOCK_TRACE* T)
{
    NTSTATUS result=STATUS_SUCCESS;
    // Reverse order. Keep the source vote if either RCG cannot be restored.
    for (ULONG i=2;i-- > 0;)
    {
        if (!T->Changed[i]) { continue; }
        const NTSTATUS st=GmuClockApply(Params,Cc,T,i,TRUE,i==1 ? 0x6F0 : 0x6F3);
        if (!NT_SUCCESS(st) && NT_SUCCESS(result)) { result=st; }
    }
    GmuClockBranches(Cc,T,2);
    if (!NT_SUCCESS(result)) { return result; }
    NTSTATUS st=GmuStep(Params,0x6F6); if (!NT_SUCCESS(st)) { return st; }
    for (ULONG i=0;i<RTL_NUMBER_OF(T->Rcgs);++i)
    {
        // Fresh verification of XO and UPDATE completion before touching the shared source vote.
        if (READ_REGISTER_ULONG(Cc+T->Rcgs[i].CfgOffset/4)!=0 ||
            (READ_REGISTER_ULONG(Cc+T->Rcgs[i].CmdOffset/4)&1)!=0) { return STATUS_IO_DEVICE_ERROR; }
    }
    volatile ULONG* vote=static_cast<volatile ULONG*>(S->Maps[7]);
    T->Gcc[2]=READ_REGISTER_ULONG(vote);
    T->Gcc[3]=T->Gcc[2]; T->Gcc[5]=0;
    if (T->Gcc[6] && (T->Gcc[2]&0x10000UL))
    {
        T->Gcc[8]=1;
        WRITE_REGISTER_ULONG(vote,T->Gcc[2]&~0x10000UL);
        T->Gcc[3]=READ_REGISTER_ULONG(vote);
        T->Gcc[5]=(T->Gcc[3]^T->Gcc[2])&~0x10000UL;
        if (T->Gcc[3]&0x10000UL) { return STATUS_IO_DEVICE_ERROR; }
    }
    return STATUS_SUCCESS;
}
