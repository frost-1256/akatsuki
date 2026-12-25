// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_GBIF_TRACE {
    struct SETTING { ULONG Reg, Original, Value, Readback, Restored; } Entries[4];
    BOOLEAN Attempted;
    ULONG Written, BadIndex, RestoreBadIndex;
    NTSTATUS Status, RestoreStatus;
};
static VOID GmuGbifDiag(HANDLE Diag, const GMU_GBIF_TRACE* T)
{
    EpiSetValue(Diag,L"GpuGmuGbifSetup",REG_BINARY,T->Entries,sizeof(T->Entries));
    EpiSetDword(Diag,L"GpuGmuGbifStatus",static_cast<ULONG>(T->Status));
    EpiSetDword(Diag,L"GpuGmuGbifRestoreStatus",static_cast<ULONG>(T->RestoreStatus));
    EpiSetDword(Diag,L"GpuGmuGbifBadIndex",T->BadIndex);
    EpiSetDword(Diag,L"GpuGmuGbifRestoreBadIndex",T->RestoreBadIndex);
}
static NTSTATUS GmuGbifSetup(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc, GMU_GBIF_TRACE* T)
{
    T->Attempted=TRUE;
    if ((READ_REGISTER_ULONG(Cc+0x100C/4)&0x80000001UL)!=1 ||
        (READ_REGISTER_ULONG(GmuReg(S,0x1F8D0))&0xC0)!=0xC0 ||
        READ_REGISTER_ULONG(GmuReg(S,R_CM3_SYSRESET))!=1) { return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* g=static_cast<volatile ULONG*>(S->Maps[6]);
    // Read all originals and validate all four before the first write.
    for (ULONG i=0;i<RTL_NUMBER_OF(T->Entries);++i)
    {
        const NTSTATUS st=GmuStep(Params,0x6A0+i);
        if (!NT_SUCCESS(st)) { T->BadIndex=i; return st; }
        T->Entries[i].Original=READ_REGISTER_ULONG(g+3+i);
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(T->Entries);++i)
    {
        const ULONG v=T->Entries[i].Original;
        if (v==0xFFFFFFFFUL || (v&0xFFFF0000UL)==0xDEAD0000UL)
        { T->BadIndex=i; return STATUS_IO_DEVICE_ERROR; }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(T->Entries);++i)
    {
        const NTSTATUS st=GmuStep(Params,0x6C0+i);
        if (!NT_SUCCESS(st)) { T->BadIndex=i; return st; }
        T->Written=i+1;
        WRITE_REGISTER_ULONG(g+3+i,T->Entries[i].Value);
        T->Entries[i].Readback=READ_REGISTER_ULONG(g+3+i);
        if (T->Entries[i].Readback!=T->Entries[i].Value)
        { T->BadIndex=i; return STATUS_IO_DEVICE_ERROR; }
    }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuGbifRestore(GMU_TEST* S, HANDLE Params, GMU_GBIF_TRACE* T)
{
    NTSTATUS result=STATUS_SUCCESS;
    volatile ULONG* g=static_cast<volatile ULONG*>(S->Maps[6]);
    for (ULONG i=T->Written;i-- > 0;)
    {
        NTSTATUS st=GmuStep(Params,0x6D0+i);
        // Restoration remains mandatory even if breadcrumb persistence fails.
        WRITE_REGISTER_ULONG(g+3+i,T->Entries[i].Original);
        T->Entries[i].Restored=READ_REGISTER_ULONG(g+3+i);
        if (T->Entries[i].Restored!=T->Entries[i].Original) { st=STATUS_IO_DEVICE_ERROR; }
        if (!NT_SUCCESS(st) && NT_SUCCESS(result)) { result=st; T->RestoreBadIndex=i; }
    }
    return result;
}
