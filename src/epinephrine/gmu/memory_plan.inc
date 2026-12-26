// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
static SIZE_T GmuMapLength(ULONG Index)
{
    return Index==5 ? EPI_GMU_RSCC_SIZE : ((Index==3 || Index==4) ? EPI_GMU_TCM_SIZE : PAGE_SIZE);
}

static BOOLEAN GmuRange(ULONG Addr, ULONG Size, ULONG Base, ULONG Length)
{
    return Size != 0 && Addr >= Base && Size <= Length && Addr-Base <= Length-Size;
}
static GMU_REGION* GmuFind(GMU_TEST* S, ULONG Addr, ULONG Size)
{
    for (ULONG i = 0; i < S->Count; ++i)
    { if (GmuRange(Addr, Size, S->Regions[i].Iova, S->Regions[i].Size)) { return &S->Regions[i]; } }
    return NULL;
}
static BOOLEAN GmuAdd(GMU_TEST* S, ULONG Addr, ULONG Size, ULONG Flags)
{
    if (Size == 0 || Size > 0x40000 || (Addr & 0xFFF) != 0 || S->Count == EPI_GMU_MAX_REGIONS)
    { return FALSE; }
    const ULONG rounded = (Size+0xFFF) & ~0xFFFUL;
    if (static_cast<ULONGLONG>(Addr)+rounded > (1ULL<<32)) { return FALSE; }
    if (GmuFind(S, Addr, rounded) != NULL) { return TRUE; }
    for (ULONG i = 0; i < S->Count; ++i)
    {
        const GMU_REGION* r = &S->Regions[i];
        if (static_cast<ULONGLONG>(Addr) < static_cast<ULONGLONG>(r->Iova)+r->Size &&
            static_cast<ULONGLONG>(r->Iova) < static_cast<ULONGLONG>(Addr)+rounded) { return FALSE; }
    }
    GMU_REGION* r = &S->Regions[S->Count++];
    r->Iova = Addr; r->Size = rounded; r->Flags = Flags; r->External=FALSE;
    return TRUE;
}
static BOOLEAN GmuD1Plan(GMU_TEST* S, BOOLEAN Offscreen = FALSE)
{
    if (S->Count==EPI_GMU_MAX_REGIONS) { return FALSE; }
    for (ULONG i=0;i<S->Count;++i)
    {
        const GMU_REGION* r=&S->Regions[i];
        if (0x71000000ULL<static_cast<ULONGLONG>(r->Iova)+r->Size && r->Iova<0x71120000ULL) { return FALSE; }
    }
    GMU_REGION* r=&S->Regions[S->Count++];
    r->Iova=0x71000000; r->Size=0x120000; r->Flags=EPI_SMMU_READ|EPI_SMMU_WRITE;
    r->Va=NULL; r->Mapped=FALSE;
    if (Offscreen) { r->Pa.QuadPart=0; r->External=FALSE; }
    else { r->Pa.QuadPart=0xE1462000; r->External=TRUE; }
    return TRUE;
}
static BOOLEAN GmuD1BandOk(const GMU_TEST* S)
{
    const GMU_REGION* ext=GmuFind(const_cast<GMU_TEST*>(S),0x71000000,0x120000);
    if (ext==NULL || !ext->Mapped || ext->Size!=0x120000 ||
        ext->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE)) { return FALSE; }
    if (S->OffscreenDiag) { return !ext->External && ext->Va!=NULL; }
    return ext->External && ext->Pa.QuadPart==0xE1462000;
}
static PVOID GmuD1BandMap(GMU_TEST* S)
{
    if (S->OffscreenDiag)
    {
        GMU_REGION* ext=GmuFind(S,0x71000000,0x120000);
        return (ext!=NULL && !ext->External) ? ext->Va : NULL;
    }
    PHYSICAL_ADDRESS pa; pa.QuadPart=0xE1462000;
    return MmMapIoSpaceEx(pa,0x120000,PAGE_READWRITE|PAGE_NOCACHE);
}
static VOID GmuD1BandUnmap(const GMU_TEST* S, PVOID Band)
{
    if (Band!=NULL && !S->OffscreenDiag) { MmUnmapIoSpace(Band,0x120000); }
}
static VOID GmuD1BandBackup(const GMU_TEST* S, PVOID Band, ULONG* Backup)
{
    if (S->OffscreenDiag)
    {
        RtlZeroMemory(Band,0x120000);
        RtlZeroMemory(Backup,0x120000);
        KeMemoryBarrier();
        return;
    }
    for (ULONG i=0;i<0x120000/4;++i) { Backup[i]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(Band)+i); }
    KeMemoryBarrier();
}
// No MMIO or allocation. Validate the complete stream before using any data block.
static BOOLEAN GmuPlan(GMU_TEST* S, const UCHAR* Fw, ULONG Length)
{
    const ULONG priv = EPI_SMMU_READ|EPI_SMMU_WRITE|EPI_SMMU_PRIVILEGED;
    if (Fw == NULL || Length == 0 || Length > 0x40000) { return FALSE; }
    if (!GmuAdd(S, EPI_GMU_DUMMY_IOVA, EPI_GMU_DUMMY_SIZE, priv) ||
        !GmuAdd(S, EPI_GMU_DEBUG_IOVA, EPI_GMU_DEBUG_SIZE, priv) ||
        !GmuAdd(S, EPI_GMU_LOG_IOVA, EPI_GMU_LOG_SIZE, EPI_SMMU_READ|EPI_SMMU_WRITE) ||
        !GmuAdd(S, EPI_GMU_HFI_IOVA, EPI_GMU_HFI_SIZE, EPI_SMMU_READ|EPI_SMMU_WRITE)) { return FALSE; }
    for (ULONG off = 0; off < Length;)
    {
        if (Length-off < sizeof(EPI_GMU_FBLK)) { return FALSE; }
        EPI_GMU_FBLK b; RtlCopyMemory(&b, Fw+off, sizeof(b));
        if (b.Size > Length-off-sizeof(b) || ((b.Addr|b.Size) & 3) != 0 ||
            static_cast<ULONGLONG>(b.Addr)+b.Size > (1ULL<<32)) { return FALSE; }
        if (b.Size == 0)
        {
            if (b.Value == 0 || (b.Type != 1 && b.Type != 7)) { return FALSE; }
            const BOOLEAN tcm = GmuRange(b.Addr,b.Value,EPI_GMU_ITCM_BASE,EPI_GMU_TCM_SIZE) ||
                                GmuRange(b.Addr,b.Value,EPI_GMU_DTCM_BASE,EPI_GMU_TCM_SIZE);
            if (!tcm && !GmuAdd(S,b.Addr,b.Value,priv)) { return FALSE; }
        }
        off += sizeof(b)+b.Size;
    }
    BOOLEAN code = FALSE, vector = FALSE, version = FALSE;
    for (ULONG off = 0; off < Length;)
    {
        EPI_GMU_FBLK b; RtlCopyMemory(&b,Fw+off,sizeof(b));
        if (b.Size != 0)
        {
            BOOLEAN tcm = GmuRange(b.Addr,b.Size,EPI_GMU_ITCM_BASE,EPI_GMU_TCM_SIZE) ||
                          GmuRange(b.Addr,b.Size,EPI_GMU_DTCM_BASE,EPI_GMU_TCM_SIZE);
            if (!tcm && GmuFind(S,b.Addr,b.Size) == NULL) { return FALSE; }
            if (b.Addr == 0 && b.Size >= 8) { vector = TRUE; }
            if (b.Addr == 0x4000) { code = TRUE; }
            const ULONG verAddr = EPI_GMU_DTCM_BASE+EPI_GMU_VER_DTCM_OFF;
            if (GmuRange(verAddr,4,b.Addr,b.Size))
            {
                ULONG v; RtlCopyMemory(&v,Fw+off+sizeof(b)+verAddr-b.Addr,4);
                version = v == 0x30010008; // this probe is for the measured v3.1.8 image
            }
        }
        off += sizeof(b)+b.Size;
    }
    return code && vector && version;
}
static VOID GmuQueues(GMU_TEST* S)
{
    GMU_REGION* r = GmuFind(S,EPI_GMU_HFI_IOVA,EPI_GMU_HFI_SIZE);
    ULONG* h = static_cast<ULONG*>(r->Va);
    // Wire layout: 6-word table header, then three 12-word queue headers.
    // Table size is 168 BYTES (the firmware ABI), offsets/header sizes are DWORDs.
    h[0]=0; h[1]=168; h[2]=6; h[3]=12; h[4]=3; h[5]=3;
    for (ULONG i = 0; i < 3; ++i)
    {
        ULONG* q = h+6+i*12;
        q[0]=1; q[1]=r->Iova+(i+1)*0x1000; q[2]=0xA00|i; q[3]=0x400;
        q[6]=1; q[7]=1; q[8]=1;
    }
    KeMemoryBarrier();
}
static NTSTATUS GmuG1Plan(GMU_TEST* S,const UCHAR* Sqe,ULONG Length)
{
    if (Sqe==NULL || Length!=EPI_GMU_SQE_FILE_SIZE || S->Count>EPI_GMU_MAX_REGIONS-3)
    { return STATUS_INVALID_PARAMETER; }
    ULONG header[2]; RtlCopyMemory(header,Sqe,sizeof(header));
    if (header[0]!=0 || header[1]!=0x016DC094) { return STATUS_INVALID_PARAMETER; }
    // Refuse even an exact/contained overlap: GPU allocations must never alias firmware regions.
    for (ULONG i=0;i<3;++i) for (ULONG j=0;j<S->Count;++j)
    {
        const GMU_REGION* r=&S->Regions[j];
        if (static_cast<ULONGLONG>(GmuG1Iova[i])<static_cast<ULONGLONG>(r->Iova)+r->Size &&
            static_cast<ULONGLONG>(r->Iova)<static_cast<ULONGLONG>(GmuG1Iova[i])+GmuG1Size[i])
        { return STATUS_CONFLICTING_ADDRESSES; }
    }
    for (ULONG i=0;i<3;++i)
    { if (!GmuAdd(S,GmuG1Iova[i],GmuG1Size[i],GmuG1Flags[i])) { return STATUS_CONFLICTING_ADDRESSES; } }
    return STATUS_SUCCESS;
}
static VOID GmuG1Diag(GMU_TEST* S,HANDLE Diag,GMU_G1_TRACE* T)
{
    for (ULONG i=0;i<3;++i)
    {
        const GMU_REGION* r=GmuFind(S,GmuG1Iova[i],GmuG1Size[i]);
        if (r==NULL) { continue; }
        T->Regions[i][3]=r->Va!=NULL ? static_cast<ULONG>(r->Pa.QuadPart) : 0xFFFFFFFF;
        T->Regions[i][4]=r->Va!=NULL ? static_cast<ULONG>(static_cast<ULONGLONG>(r->Pa.QuadPart)>>32) : 0xFFFFFFFF;
        T->Regions[i][5]=r->Mapped ? 1 : 0;
    }
    EpiSetValue(Diag,L"GpuGmuG1",REG_BINARY,T,sizeof(*T));
    EPI_SMMU_GPU_STREAMS_TRACE streams;
    if (S->Smmu!=NULL && NT_SUCCESS(EpiSmmuQueryGpuStreams(S->Smmu,&streams)))
    { EpiSetValue(Diag,L"GpuSmmuGpuStreams",REG_BINARY,&streams,sizeof(streams)); }
}
static volatile ULONG* GmuReg(GMU_TEST* S, ULONG Dword)
{
    ULONG page = 0, first = 0x1F400;
    if (Dword >= 0x23800) { page=2; first=0x23800; }
    else if (Dword >= 0x1F800) { page=1; first=0x1F800; }
    NT_ASSERT(Dword >= first && Dword-first < 0x400);
    return static_cast<volatile ULONG*>(S->Maps[page])+Dword-first;
}
