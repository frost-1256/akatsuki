// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_GX_INIT_TRACE {
    ULONG Attempted, Reason, Gdscr, GxHm, Count;
    NTSTATUS Status;
    ULONG Before[16], After[16];
};
static_assert(sizeof(GMU_GX_INIT_TRACE)==152,"GX init diagnostic ABI");
static VOID GmuGxInitTraceInit(GMU_GX_INIT_TRACE* t)
{
    RtlZeroMemory(t,sizeof(*t)); t->Reason=GX_REG_NOT_REACHED; t->Status=STATUS_NOT_FOUND;
    t->Gdscr=0xFFFFFFFF; t->GxHm=0xFFFFFFFF;
    for (ULONG i=0;i<16;++i) { t->Before[i]=0xFFFFFFFF; t->After[i]=0xFFFFFFFF; }

}
static NTSTATUS GmuGxSecvid(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc,
                             const GMU_GX_TRACE* T, GMU_GX_INIT_TRACE* I)
{
    // Only stage A is enabled: one page, no ADDR_MODE/TRUST_CNTL/hwcg accesses.
    const ULONG offsets[]={3,0,1,2}; // TSB_CNTL, TRUSTED_BASE low/high, TRUSTED_SIZE
    GMU_GX_REG_TRACE guard={};
    const BOOLEAN readyToMap=GmuGxRegReady(Cc,S,T,&guard);
    I->Gdscr=guard.Gdscr; I->GxHm=guard.GxHm;
    if (!readyToMap) { I->Reason=guard.Reason; return STATUS_INVALID_DEVICE_STATE; }
    PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+0x3E000;
    PVOID map=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
    if (map==NULL) { I->Reason=GX_REG_MAP_FAILED; return STATUS_INSUFFICIENT_RESOURCES; }
    NTSTATUS st=STATUS_SUCCESS;
    for (ULONG phase=0;phase<2 && NT_SUCCESS(st);++phase)
    {
        for (ULONG i=0;i<RTL_NUMBER_OF(offsets);++i)
        {
            st=GmuStep(Params,(phase==0 ? 0x800 : 0x810)+i);
            if (!NT_SUCCESS(st)) { I->Reason=GX_REG_BREADCRUMB_FAILED; break; }
            const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
            I->Gdscr=guard.Gdscr; I->GxHm=guard.GxHm;
            if (!ready) { I->Reason=guard.Reason; st=STATUS_INVALID_DEVICE_STATE; break; }
            volatile ULONG* reg=static_cast<volatile ULONG*>(map)+offsets[i];
            if (phase==0) { I->Before[i]=READ_REGISTER_ULONG(reg); continue; }
            I->Attempted=1;
            WRITE_REGISTER_ULONG(reg,0);
            I->After[i]=READ_REGISTER_ULONG(reg); // drain the posted write immediately
            I->Count=i+1;
            if (I->After[i]!=0) { I->Reason=7; st=STATUS_IO_DEVICE_ERROR; break; }
        }
    }
    if (NT_SUCCESS(st)) { I->Reason=0; }
    MmUnmapIoSpace(map,PAGE_SIZE);
    return st;
}
static NTSTATUS GmuGxAddrMode(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc,
                               const GMU_GX_TRACE* T, GMU_GX_INIT_TRACE* I)
{
    if (I->Reason!=0 || I->Count!=4)
    { I->Reason=8; return STATUS_INVALID_DEVICE_STATE; }
    const ULONG dwords[]={0x0842,0x0C01,0x8601,0x8E05,0x9E01,0xBE05,
                          0xA601,0x9601,0x0E00,0xAE01,0xB601,0xF810};
    const ULONG pages[]={0x02000,0x03000,0x21000,0x23000,0x27000,0x2F000,
                         0x29000,0x25000,0x2B000,0x2D000,0x3E000};
    const ULONG pageIndex[]={0,1,2,3,4,5,6,7,1,8,9,10};
    PVOID maps[RTL_NUMBER_OF(pages)]={};
    GMU_GX_REG_TRACE guard={};
    const BOOLEAN readyToMap=GmuGxRegReady(Cc,S,T,&guard);
    I->Gdscr=guard.Gdscr; I->GxHm=guard.GxHm;
    if (!readyToMap) { I->Reason=guard.Reason; return STATUS_INVALID_DEVICE_STATE; }
    NTSTATUS st=STATUS_SUCCESS;
    for (ULONG i=0;i<RTL_NUMBER_OF(pages);++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+pages[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { I->Reason=GX_REG_MAP_FAILED; st=STATUS_INSUFFICIENT_RESOURCES; break; }
    }
    // Save every original in this stage before writing any ADDR_MODE register.
    for (ULONG phase=0;phase<2 && NT_SUCCESS(st);++phase)
    {
        for (ULONG i=0;i<RTL_NUMBER_OF(dwords);++i)
        {
            st=GmuStep(Params,(phase==0 ? 0x820 : 0x830)+i);
            if (!NT_SUCCESS(st)) { I->Reason=GX_REG_BREADCRUMB_FAILED; break; }
            const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
            I->Gdscr=guard.Gdscr; I->GxHm=guard.GxHm;
            if (!ready) { I->Reason=guard.Reason; st=STATUS_INVALID_DEVICE_STATE; break; }
            volatile ULONG* reg=static_cast<volatile ULONG*>(maps[pageIndex[i]])+((dwords[i]*4)&0xFFF)/4;
            if (phase==0) { I->Before[4+i]=READ_REGISTER_ULONG(reg); continue; }
            I->Attempted=1;
            WRITE_REGISTER_ULONG(reg,1);
            I->After[4+i]=READ_REGISTER_ULONG(reg);
            I->Count=5+i;
            if (I->After[4+i]!=1) { I->Reason=7; st=STATUS_IO_DEVICE_ERROR; break; }
        }
    }
    if (NT_SUCCESS(st)) { I->Reason=0; }
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i)
    { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
struct GMU_GX_HWCG_TRACE {
    ULONG Attempted, Reason, Gdscr, GxHm, Count;
    NTSTATUS Status;
    ULONG Skipped, CgcBefore[3], CgcAfter[3], ClockCntlBefore, ClockCntlAfter;
    ULONG SptpracBefore, SptpracAfterClear, SptpracAfterSet, Before[49], After[49], CgcRestored[3];
    NTSTATUS CgcRestoreStatus;
};
static_assert(sizeof(GMU_GX_HWCG_TRACE)==480,"GX hwcg diagnostic ABI");
static const ULONG GmuHwcgTable[][2]={
    {0x0B0,0x02222222},{0x0B4,0x02222220},{0x0B8,0x00000080},{0x0BC,0x0000F3CF},
    {0x0C0,0x22222222},{0x0C4,0x22222222},{0x0C8,0x22222222},{0x0CC,0x00022222},
    {0x0D0,0x11111111},{0x0D4,0x11111111},{0x0D8,0x11111111},{0x0DC,0x00011111},
    {0x0E0,0x77777777},{0x0E4,0x77777777},{0x0E8,0x77777777},{0x0EC,0x00077777},
    {0x0F0,0x22222222},{0x0F4,0x01002222},{0x0F8,0x00002220},{0x100,0x00040F00},
    {0x104,0x25222022},{0x105,0x00005555},{0x106,0x00000011},{0x107,0x00445044},
    {0x108,0x04222222},{0x111,0x00002222},{0x114,0x00222222},{0x117,0x00000002},
    {0x11B,0x00002222},{0x109,0x00004000},{0x112,0x00002222},{0x115,0x00000200},
    {0x11C,0x00000000},{0x10A,0x00000000},{0x113,0x00000000},{0x116,0x04104004},
    {0x11D,0x00000000},{0x120,0x00000222},{0x121,0x00000111},{0x122,0x00000000},
    {0x10B,0x22222222},{0x110,0x00000004},{0x10F,0x00000002},{0x533,0x00000182},
    {0x044,0x00000000},{0x042,0x00000000},{0x118,0x00000222},{0x119,0x00000111},
    {0x11A,0x00000555}
};
static_assert(RTL_NUMBER_OF(GmuHwcgTable)==49,"hwcg table count");
static const ULONG GmuHwcgCgc[]={0x20202,0x10111,0x5555};
static VOID GmuGxHwcgTraceInit(GMU_GX_HWCG_TRACE* t)
{

    RtlFillMemory(t,sizeof(*t),0xFF);
    t->Attempted=0; t->Reason=GX_REG_NOT_REACHED; t->Count=0; t->Skipped=0;
    t->Status=STATUS_NOT_FOUND; t->CgcRestoreStatus=STATUS_NOT_FOUND;

}
static NTSTATUS GmuGxHwcgGuard(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                                const GMU_GX_TRACE* T,GMU_GX_HWCG_TRACE* H,ULONG Step)
{
    const NTSTATUS st=GmuStep(Params,Step);
    if (!NT_SUCCESS(st)) { H->Reason=GX_REG_BREADCRUMB_FAILED; return st; }
    GMU_GX_REG_TRACE guard={};
    const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
    H->Gdscr=guard.Gdscr; H->GxHm=guard.GxHm;
    if (!ready) { H->Reason=guard.Reason; return STATUS_INVALID_DEVICE_STATE; }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuGxHwcg(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                           const GMU_GX_TRACE* T,GMU_GX_HWCG_TRACE* H)
{
    PVOID maps[3]={};
    const ULONGLONG physical[]={EPI_GMU_GPU_BASE,EPI_GMU_GPU_BASE+0x1000,EPI_GMU_GPU_BASE+0x6A000};
    NTSTATUS st=GmuGxHwcgGuard(S,Params,Cc,T,H,0x840);
    if (!NT_SUCCESS(st)) { return st; }
    for (ULONG i=0;i<3;++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=physical[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; H->Reason=GX_REG_MAP_FAILED; break; }
    }
    volatile ULONG* regs[54]={};
    ULONG* before[54]={};
    BOOLEAN spTouched=FALSE;
    if (NT_SUCCESS(st))
    {
        for (ULONG i=0;i<3;++i) { regs[i]=GmuReg(S,0x23B09+i); before[i]=&H->CgcBefore[i]; }
        regs[3]=static_cast<volatile ULONG*>(maps[0])+0xAE; before[3]=&H->ClockCntlBefore;
        regs[4]=static_cast<volatile ULONG*>(maps[2])+0x200/4; before[4]=&H->SptpracBefore;
        for (ULONG i=0;i<49;++i)
        {
            const ULONG off=GmuHwcgTable[i][0];
            regs[5+i]=static_cast<volatile ULONG*>(maps[off>=0x400 ? 1 : 0])+(off&0x3FF);
            before[5+i]=&H->Before[i];
        }
        for (ULONG i=0;i<54;++i)
        {
            st=GmuGxHwcgGuard(S,Params,Cc,T,H,0x840+i);
            if (!NT_SUCCESS(st)) { break; }
            *before[i]=READ_REGISTER_ULONG(regs[i]);
        }
    }
    if (NT_SUCCESS(st) && H->ClockCntlBefore==0x8AA8AA82)
    { H->Skipped=1; H->Reason=0; goto done; }
    for (ULONG i=0;i<3 && NT_SUCCESS(st);++i)
    {
        st=GmuGxHwcgGuard(S,Params,Cc,T,H,0x880+i); if (!NT_SUCCESS(st)) { break; }
        H->Attempted=1;
        WRITE_REGISTER_ULONG(regs[i],GmuHwcgCgc[i]);
        H->CgcAfter[i]=READ_REGISTER_ULONG(regs[i]); ++H->Count;
        if (H->CgcAfter[i]!=GmuHwcgCgc[i]) { H->Reason=7; st=STATUS_IO_DEVICE_ERROR; }
    }
    if (NT_SUCCESS(st))
    {
        st=GmuGxHwcgGuard(S,Params,Cc,T,H,0x883);
        if (NT_SUCCESS(st))
        {
            const ULONG value=READ_REGISTER_ULONG(regs[4])&~1UL;
            spTouched=TRUE; // publication attempt requires unconditional re-enable below
            WRITE_REGISTER_ULONG(regs[4],value);
            H->SptpracAfterClear=READ_REGISTER_ULONG(regs[4]);
            // SPTPRAC readback is diagnostic only; continue even if it differs.
        }
    }
    for (ULONG i=0;i<49 && NT_SUCCESS(st);++i)
    {
        st=GmuGxHwcgGuard(S,Params,Cc,T,H,0x890+i); if (!NT_SUCCESS(st)) { break; }
        WRITE_REGISTER_ULONG(regs[5+i],GmuHwcgTable[i][1]);
        H->After[i]=READ_REGISTER_ULONG(regs[5+i]); ++H->Count;
        // Some table bits may not read back as written. Record all 49 without comparing.
    }
    if (spTouched)
    {
        // Recovery is mandatory even if the breadcrumb/guard fails; do not let that skip SP re-enable.
        const ULONG priorReason=H->Reason;
        const NTSTATUS recovery=GmuGxHwcgGuard(S,Params,Cc,T,H,0x8C1);
        const ULONG value=READ_REGISTER_ULONG(regs[4])|1UL;
        WRITE_REGISTER_ULONG(regs[4],value);
        H->SptpracAfterSet=READ_REGISTER_ULONG(regs[4]);
        // Keep the first failure; neither SP readback nor a later recovery guard replaces it.
        if (!NT_SUCCESS(st)) { H->Reason=priorReason; }
        else if (!NT_SUCCESS(recovery)) { st=recovery; }
    }
    if (NT_SUCCESS(st))
    {
        st=GmuGxHwcgGuard(S,Params,Cc,T,H,0x8C2);
        if (NT_SUCCESS(st))
        {
            WRITE_REGISTER_ULONG(regs[3],0x8AA8AA82);
            H->ClockCntlAfter=READ_REGISTER_ULONG(regs[3]); ++H->Count;
            if (H->ClockCntlAfter!=0x8AA8AA82) { H->Reason=7; st=STATUS_IO_DEVICE_ERROR; }
        }
    }
    if (NT_SUCCESS(st)) { H->Reason=0; }
done:
    for (ULONG i=0;i<3;++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
static NTSTATUS GmuGxHwcgRestore(GMU_TEST* S,HANDLE Params,GMU_GX_HWCG_TRACE* H)
{
    NTSTATUS result=STATUS_SUCCESS;
    for (ULONG i=0;i<3 && i<H->Count;++i)
    {
        const NTSTATUS step=GmuStep(Params,0x8D0+i);
        WRITE_REGISTER_ULONG(GmuReg(S,0x23B09+i),H->CgcBefore[i]);
        H->CgcRestored[i]=READ_REGISTER_ULONG(GmuReg(S,0x23B09+i));
        const NTSTATUS st=H->CgcRestored[i]==H->CgcBefore[i] ? step : STATUS_IO_DEVICE_ERROR;
        if (!NT_SUCCESS(st) && NT_SUCCESS(result)) { result=st; }
    }
    return result;
}
struct GMU_GX_CFG_TRACE {
    ULONG Attempted, Reason;
    NTSTATUS Status;
    ULONG Count, Gdscr, GxHm;
    struct ENTRY { ULONG Reg, Value, Before, After; } Writes[30];
    ULONG CxBefore[3], CxRestored[3];
    NTSTATUS CxRestoreStatus;
    ULONG CxWritten;
};
static_assert(sizeof(GMU_GX_CFG_TRACE)==536,"GX stage D diagnostic ABI");
static const ULONG GmuGxCfgTable[][2]={
    {0x011,3},{0x50B,0xFFFFFFFF},
    {0xE05,0xFFFFFFC0},{0xE06,0x0001FFFF},{0xE09,0xFFFFF000},{0xE0A,0x0001FFFF},
    {0xE07,0xFFFFF000},{0xE08,0x0001FFFF},{0xE18,0x804},{0xE17,4},
    {0x8C2,0x02000140},{0x8C1,0x8040362C},{0xB34,0x20},{0x8C3,0x80},{0x9E00,0x00200200},
    // CP_AHB_CNTL (0x98D) is deliberately omitted, including original reads.
    {0x500,1},{0x8D0,0},{0x01F,0x401FFFFF},{0xE19,0x81},
    {0xB608,0},{0xB609,0x3FE05FF4},{0xB60A,0x3FA0EBEE},{0xB60B,0x3F5193ED},{0xB60C,0x3F0243F0},
    {0x23B0E,0xFF000000},{0x1F841,0x20},{0x1F840,1},{0x841,1},{0x011,0},{0x844,0x6E}
};
static_assert(RTL_NUMBER_OF(GmuGxCfgTable)==30,"stage D count");
static const ULONG GmuGxCfgCx[]={0x23B0E,0x1F841,0x1F840};
static VOID GmuGxCfgTraceInit(GMU_GX_CFG_TRACE* t)
{

    RtlFillMemory(t,sizeof(*t),0xFF);
    t->Attempted=0; t->Reason=GX_REG_NOT_REACHED; t->Status=STATUS_NOT_FOUND; t->Count=0; t->CxWritten=0;
    t->CxRestoreStatus=STATUS_NOT_FOUND;
    for (ULONG i=0;i<RTL_NUMBER_OF(t->Writes);++i)
    { t->Writes[i].Reg=GmuGxCfgTable[i][0]; t->Writes[i].Value=GmuGxCfgTable[i][1]; }

}
static NTSTATUS GmuGxCfgGuard(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                               const GMU_GX_TRACE* T,GMU_GX_CFG_TRACE* D,ULONG Step)
{
    const NTSTATUS st=GmuStep(Params,Step);
    if (!NT_SUCCESS(st)) { D->Reason=GX_REG_BREADCRUMB_FAILED; return st; }
    GMU_GX_REG_TRACE guard={};
    const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
    D->Gdscr=guard.Gdscr; D->GxHm=guard.GxHm;
    if (!ready) { D->Reason=guard.Reason; return STATUS_INVALID_DEVICE_STATE; }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuGxCfg(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                          const GMU_GX_TRACE* T,GMU_GX_CFG_TRACE* D)
{
    const ULONG pages[]={0,0x1000,0x2000,0x3000,0x27000,0x2D000};
    PVOID maps[RTL_NUMBER_OF(pages)]={};
    volatile ULONG* regs[30]={};
    NTSTATUS st=GmuGxCfgGuard(S,Params,Cc,T,D,0x900);
    if (!NT_SUCCESS(st)) { return st; }
    for (ULONG i=0;i<RTL_NUMBER_OF(pages);++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+pages[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { D->Reason=GX_REG_MAP_FAILED; st=STATUS_INSUFFICIENT_RESOURCES; break; }
    }
    if (NT_SUCCESS(st))
    {
        for (ULONG i=0;i<RTL_NUMBER_OF(D->Writes);++i)
        {
            const ULONG reg=D->Writes[i].Reg;
            if (reg>=0x1F800) { regs[i]=GmuReg(S,reg); }
            else for (ULONG j=0;j<RTL_NUMBER_OF(pages);++j)
            { if ((reg*4&~0xFFFUL)==pages[j]) { regs[i]=static_cast<volatile ULONG*>(maps[j])+(reg&0x3FF); break; } }
            NT_ASSERT(regs[i]!=NULL);
            st=GmuGxCfgGuard(S,Params,Cc,T,D,0x900+i); if (!NT_SUCCESS(st)) { break; }
            D->Writes[i].Before=READ_REGISTER_ULONG(regs[i]);
            for (ULONG j=0;j<3;++j) { if (reg==GmuGxCfgCx[j]) { D->CxBefore[j]=D->Writes[i].Before; } }
            if (reg==0x1F841) { D->Writes[i].Value=(D->Writes[i].Before&~0xFFUL)|0x20; }
        }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(D->Writes) && NT_SUCCESS(st);++i)
    {
        st=GmuGxCfgGuard(S,Params,Cc,T,D,0x940+i); if (!NT_SUCCESS(st)) { break; }
        D->Attempted=1;
        for (ULONG j=0;j<3;++j) { if (D->Writes[i].Reg==GmuGxCfgCx[j]) { D->CxWritten|=1UL<<j; } }
        WRITE_REGISTER_ULONG(regs[i],D->Writes[i].Value);
        D->Writes[i].After=READ_REGISTER_ULONG(regs[i]); D->Count=i+1;
        // All stage D readbacks, including the two QOS writes, are diagnostic only.
    }
    if (NT_SUCCESS(st)) { D->Reason=0; }
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
static NTSTATUS GmuGxCfgRestore(GMU_TEST* S,HANDLE Params,GMU_GX_CFG_TRACE* D,GMU_GX_TRACE* T)
{
    NTSTATUS result=STATUS_SUCCESS;
    for (ULONG i=0;i<3;++i)
    {
        if (!(D->CxWritten&(1UL<<i))) { continue; }
        const NTSTATUS step=GmuStep(Params,0x9A0+i);
        volatile ULONG* reg=GmuReg(S,GmuGxCfgCx[i]);
        // ENABLE is normally already cleared by slumber. Avoid a duplicate write when it matches.
        if (READ_REGISTER_ULONG(reg)!=D->CxBefore[i]) { WRITE_REGISTER_ULONG(reg,D->CxBefore[i]); }
        D->CxRestored[i]=READ_REGISTER_ULONG(reg);
        const NTSTATUS st=D->CxRestored[i]==D->CxBefore[i] ? step : STATUS_IO_DEVICE_ERROR;
        if (i==2) { T->PowerCounterRestoreStatus=st; }
        if (!NT_SUCCESS(st) && NT_SUCCESS(result)) { result=st; }
    }
    return result;
}
struct GMU_GX_STAGE_E_TRACE {
    ULONG Attempted, Reason;
    NTSTATUS Status;
    ULONG Count, Gdscr, GxHm;
    struct ENTRY { ULONG Reg, Value, Before, After; } Writes[47];
};
static_assert(sizeof(GMU_GX_STAGE_E_TRACE)==776,"GX stage E diagnostic ABI");
static const ULONG GmuGxStageETable[][2]={
    {0x8E08,0x12},{0xB604,2},{0xAE02,0x22},{0xE01,0x00200000},{0x534,1},{0x84F,0xB},
    {0x850,0x13FC0000},{0x851,0x00140501},{0x852,0x0BD0050B},{0x853,0x8000050E},
    {0x854,0x80000510},{0x855,0x80000534},{0x856,0x82080800},{0x857,0x802008A0},
    {0x858,0x809008AB},{0x859,0x02B808DE},{0x85A,0x81340900},{0x85B,0x89C8098D},
    {0x85C,0x80040E00},{0x85D,0x80300E03},{0x85E,0x830C3C00},{0x85F,0x7FFC3CC4},
    {0x860,0x873C8630},{0x861,0x80008E00},{0x862,0x80008E08},{0x863,0x807C8E50},
    {0x864,0x89FC8E80},{0x865,0x876C9624},{0x866,0x80449E60},{0x867,0x861C9E78},
    {0x868,0x873CA630},{0x869,0x8000AE02},{0x86A,0x84BCAE50},{0x86B,0x8000B604},
    {0x86C,0x8018B608},{0x86D,0x8004BE02},{0x86E,0x857CBE20},{0x86F,0x97FCD000},
    {0x870,0xAFFCF000},{0x871,0x7FFCFC00},{0x872,0xFFFD8400},{0x873,0xFFFDA400},
    {0x874,0x910DF400},{0x875,0x01EDF844},{0x876,0x8001F860},{0x877,0x806DF887},
    {0x87F,0x8001F8C0}
};
static_assert(RTL_NUMBER_OF(GmuGxStageETable)==47,"stage E count");
static VOID GmuGxStageETraceInit(GMU_GX_STAGE_E_TRACE* t)
{

    RtlFillMemory(t,sizeof(*t),0xFF);
    t->Attempted=0; t->Reason=GX_REG_NOT_REACHED; t->Status=STATUS_NOT_FOUND; t->Count=0;
    for (ULONG i=0;i<RTL_NUMBER_OF(t->Writes);++i)
    { t->Writes[i].Reg=GmuGxStageETable[i][0]; t->Writes[i].Value=GmuGxStageETable[i][1]; }

}
static NTSTATUS GmuGxStageEGuard(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                                  const GMU_GX_TRACE* T,GMU_GX_STAGE_E_TRACE* E,ULONG Step)
{
    const NTSTATUS st=GmuStep(Params,Step);
    if (!NT_SUCCESS(st)) { E->Reason=GX_REG_BREADCRUMB_FAILED; return st; }
    GMU_GX_REG_TRACE guard={};
    const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
    E->Gdscr=guard.Gdscr; E->GxHm=guard.GxHm;
    if (!ready) { E->Reason=guard.Reason; return STATUS_INVALID_DEVICE_STATE; }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuGxStageE(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                             const GMU_GX_TRACE* T,GMU_GX_STAGE_E_TRACE* E)
{
    const ULONG pages[]={0x1000,0x2000,0x3000,0x23000,0x2B000,0x2D000};
    PVOID maps[RTL_NUMBER_OF(pages)]={};
    volatile ULONG* regs[47]={};
    NTSTATUS st=GmuGxStageEGuard(S,Params,Cc,T,E,0xA00);
    if (!NT_SUCCESS(st)) { return st; }
    for (ULONG i=0;i<RTL_NUMBER_OF(pages);++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+pages[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { E->Reason=GX_REG_MAP_FAILED; st=STATUS_INSUFFICIENT_RESOURCES; break; }
    }
    if (NT_SUCCESS(st))
    {
        for (ULONG i=0;i<RTL_NUMBER_OF(E->Writes);++i)
        {
            const ULONG reg=E->Writes[i].Reg;
            for (ULONG j=0;j<RTL_NUMBER_OF(pages);++j)
            { if (((reg*4)&~0xFFFUL)==pages[j]) { regs[i]=static_cast<volatile ULONG*>(maps[j])+(reg&0x3FF); break; } }
            NT_ASSERT(regs[i]!=NULL);
            st=GmuGxStageEGuard(S,Params,Cc,T,E,0xA00+i); if (!NT_SUCCESS(st)) { break; }
            E->Writes[i].Before=READ_REGISTER_ULONG(regs[i]);
        }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(E->Writes) && NT_SUCCESS(st);++i)
    {
        st=GmuGxStageEGuard(S,Params,Cc,T,E,0xA40+i); if (!NT_SUCCESS(st)) { break; }
        E->Attempted=1;
        WRITE_REGISTER_ULONG(regs[i],E->Writes[i].Value);
        E->Writes[i].After=READ_REGISTER_ULONG(regs[i]); E->Count=i+1;
    }
    if (NT_SUCCESS(st)) { E->Reason=0; }
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
struct GMU_GX_STAGE_F_TRACE {
    ULONG Attempted, Reason;
    NTSTATUS Status;
    ULONG Count, Gdscr, GxHm, Before, After, Check[4];
};
static_assert(sizeof(GMU_GX_STAGE_F_TRACE)==48,"GX stage F diagnostic ABI");
static VOID GmuGxStageFTraceInit(GMU_GX_STAGE_F_TRACE* t)
{

    RtlFillMemory(t,sizeof(*t),0xFF);
    t->Attempted=0; t->Reason=GX_REG_NOT_REACHED; t->Status=STATUS_NOT_FOUND; t->Count=0;

}
static NTSTATUS GmuGxStageFGuard(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                                  const GMU_GX_TRACE* T,GMU_GX_STAGE_F_TRACE* F,ULONG Step)
{
    const NTSTATUS st=GmuStep(Params,Step);
    if (!NT_SUCCESS(st)) { F->Reason=GX_REG_BREADCRUMB_FAILED; return st; }
    GMU_GX_REG_TRACE guard={};
    const BOOLEAN ready=GmuGxRegReady(Cc,S,T,&guard);
    F->Gdscr=guard.Gdscr; F->GxHm=guard.GxHm;
    if (!ready) { F->Reason=guard.Reason; return STATUS_INVALID_DEVICE_STATE; }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuGxStageF(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,
                             const GMU_GX_TRACE* T,GMU_GX_STAGE_F_TRACE* F)
{
    PVOID maps[4]={};
    NTSTATUS st=GmuGxStageFGuard(S,Params,Cc,T,F,0xB00);
    if (!NT_SUCCESS(st)) { return st; }
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+i*PAGE_SIZE;
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { F->Reason=GX_REG_MAP_FAILED; st=STATUS_INSUFFICIENT_RESOURCES; break; }
    }
    if (NT_SUCCESS(st))
    {
        volatile ULONG* ahb=static_cast<volatile ULONG*>(maps[2])+(0x98D&0x3FF);
        st=GmuGxStageFGuard(S,Params,Cc,T,F,0xB01);
        if (NT_SUCCESS(st)) { F->Before=READ_REGISTER_ULONG(ahb); }
        if (NT_SUCCESS(st))
        {
            st=GmuGxStageFGuard(S,Params,Cc,T,F,0xB02);
            if (NT_SUCCESS(st))
            {
                F->Attempted=1;
                WRITE_REGISTER_ULONG(ahb,1);
                F->After=READ_REGISTER_ULONG(ahb);
            }
        }
        const ULONG regs[]={0x011,0x500,0xE17,0x84F};
        for (ULONG i=0;i<RTL_NUMBER_OF(regs) && NT_SUCCESS(st);++i)
        {
            st=GmuGxStageFGuard(S,Params,Cc,T,F,0xB10+i); if (!NT_SUCCESS(st)) { break; }
            F->Check[i]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(maps[regs[i]/0x400])+(regs[i]&0x3FF));
            F->Count=i+1; // count only completed post-write diagnostic reads
        }
    }
    if (NT_SUCCESS(st)) { F->Reason=0; }
    for (ULONG i=0;i<RTL_NUMBER_OF(maps);++i) { if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); } }
    return st;
}
