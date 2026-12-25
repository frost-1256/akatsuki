// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
struct GMU_BOOT_SETTING { ULONG Reg, Original, Value, Readback, CmpMask; };
struct GMU_BOOT_RSCC_SETTING { ULONG Dword, Original, Value, Readback, Restored; };
static const GMU_BOOT_SETTING GmuBootSetup[] = {
        {0x23B06,0,0xFFFFFFFF,0xFFFFFFFF,0x3F}, // only six implemented IRQ mask bits
        {0x1F993,0,0xFFFFFFFF,0xFFFFFFFF,0}, // GMU2HOST_INTR_MASK: readback only until implemented bits are measured
        {R_CX_FALNEXT_INTF,0,1,0xFFFFFFFF,0xFFFFFFFF},
        {R_CX_FAL_INTF,0,1,0xFFFFFFFF,0xFFFFFFFF}, {R_GENERAL_7,0,1,0xFFFFFFFF,0xFFFFFFFF},
        {R_CM3_FW_INIT_RESULT,0,0,0xFFFFFFFF,0xFFFFFFFF}, {R_CM3_BOOT_CONFIG,0,2,0xFFFFFFFF,0xFFFFFFFF},
        {R_HFI_QTBL_ADDR,0,EPI_GMU_HFI_IOVA,0xFFFFFFFF,0xFFFFFFFF}, {R_HFI_QTBL_INFO,0,1,0xFFFFFFFF,0xFFFFFFFF},
        {R_AHB_FENCE_RANGE_0,0,V_AHB_FENCE_RANGE_0,0xFFFFFFFF,0xFFFFFFFF}, {R_CM3_CFG,0,V_CM3_CFG,0xFFFFFFFF,0xFFFFFFFF},
        {R_HFI_SFR_ADDR,0,V_GMU_CHIPID,0xFFFFFFFF,0xFFFFFFFF}, {R_PWR_COL_CP_MSG,0,EPI_GMU_LOG_IOVA|3,0xFFFFFFFF,0xFFFFFFFF},
        {R_SYS_BUS_CONFIG,0,1,0xFFFFFFFF,0xFFFFFFFF}, {R_ICACHE_CONFIG,0,1,0xFFFFFFFF,0xFFFFFFFF},
        {R_DCACHE_CONFIG,0,1,0xFFFFFFFF,0xFFFFFFFF},
        {R_PWR_COL_IFRAME_CTRL,0,V_IFRAME_CTRL,0xFFFFFFFF,0xFFFFFFFF}, {R_PWR_COL_CP_RESP,0,0,0xFFFFFFFF,0xFFFFFFFF},
        {R_GMU_RPMH_CTRL,0,0xF11,0xFFFFFFFF,0xFFFFFFFF}
    };
static const GMU_BOOT_RSCC_SETTING GmuBootRscc[] = {
        {0x004,0,0x01000000,0xFFFFFFFF,0xFFFFFFFF},
        {0x00E,0,0,0xFFFFFFFF,0xFFFFFFFF}, {0x010,0,0,0xFFFFFFFF,0xFFFFFFFF},
        {0x012,0,0x80000000,0xFFFFFFFF,0xFFFFFFFF}, {0x100,0,0,0xFFFFFFFF,0xFFFFFFFF},
        {0x180,0,0xEAAAE5A0,0xFFFFFFFF,0xFFFFFFFF}, {0x181,0,0xE1A1EBAB,0xFFFFFFFF,0xFFFFFFFF},
        {0x182,0,0xA2E0A581,0xFFFFFFFF,0xFFFFFFFF}, {0x183,0,0xECAC82E2,0xFFFFFFFF,0xFFFFFFFF},
        {0x184,0,0x0020EDAD,0xFFFFFFFF,0xFFFFFFFF}
    };
// CPU-only diagnostics: no pointer from GMU_TEST or hardware may reference this block.
struct GMU_BOOT_TRACES {
    GMU_GX_REG_TRACE gxReg;
    GMU_GX_HALT_TRACE gxHalt;
    GMU_GX_INIT_TRACE gxInit;
    GMU_GX_HWCG_TRACE gxHwcg;
    GMU_GX_CFG_TRACE gxCfg;
    GMU_GX_STAGE_E_TRACE gxStageE;
    GMU_GX_STAGE_F_TRACE gxStageF;
    GMU_G1_TRACE g1;
    GMU_G2_TRACE g2;
    GMU_G3_TRACE g3;
    GMU_G3B_TRACE g3b;
    GMU_G3C_TRACE g3c;
    GMU_G4_TRACE g4;
    GMU_G5_TRACE g5;
    GMU_G5B_TRACE g5b;
    GMU_Z1_TRACE z1;
    GMU_S1_TRACE s1;
    GMU_R1_TRACE r1;
    GMU_D1_TRACE d1;
    GMU_V1_TRACE v1;
    GMU_A1_TRACE a1;
    GMU_T1_TRACE t1;
    GMU_W1_TRACE w1;
    GMU_M1_TRACE m1;
    GMU_Q1_TRACE q1;
    GMU_H1_TRACE h1;
    GMU_B1_TRACE b1;
    GMU_P1_TRACE p1;
    GMU_P2_TRACE p2;
    GMU_W3_TRACE w3;
    GMU_H1_WORK h1Work;
    GMU_GX_TRACE gx;
    GMU_CLOCK_TRACE clocks;
    GMU_HFI_TRACE hfi;
    GMU_GBIF_TRACE gbif;
    GMU_BOOT_SETTING setup[RTL_NUMBER_OF(GmuBootSetup)];
    GMU_BOOT_RSCC_SETTING rscc[RTL_NUMBER_OF(GmuBootRscc)];
};
static VOID GmuBootTracesInit(GMU_BOOT_TRACES* p,BOOLEAN VoteGx,const ULONG* Disp,BOOLEAN W1,BOOLEAN W2b=FALSE)
{
    RtlFillMemory(&p->gxReg,sizeof(p->gxReg),0xFF);
    p->gxReg.Attempted=0; p->gxReg.Reason=GX_REG_NOT_REACHED; p->gxReg.Count=0;
    RtlZeroMemory(&p->gxHalt,sizeof(p->gxHalt)); p->gxHalt.Reason=GX_REG_NOT_REACHED;
    p->gxHalt.Gdscr=0xFFFFFFFF; p->gxHalt.GxHm=0xFFFFFFFF;
    p->gxHalt.Status=STATUS_NOT_FOUND; p->gxHalt.CxIdleStatus=STATUS_NOT_FOUND; p->gxHalt.CxPolls=0xFFFFFFFF;
    for (ULONG i=0;i<4;++i) { p->gxHalt.Before[i]=0xFFFFFFFF; p->gxHalt.After[i]=0xFFFFFFFF; }
    p->gxHalt.FinalCx[0]=0xFFFFFFFF; p->gxHalt.FinalCx[1]=0xFFFFFFFF;
    GmuGxInitTraceInit(&p->gxInit);
    GmuGxHwcgTraceInit(&p->gxHwcg);
    GmuGxCfgTraceInit(&p->gxCfg);
    GmuGxStageETraceInit(&p->gxStageE);
    GmuGxStageFTraceInit(&p->gxStageF);
    GmuG1TraceInit(&p->g1,W1,W2b);
    GmuG2TraceInit(&p->g2);
    GmuG3TraceInit(&p->g3);
    GmuG3bTraceInit(&p->g3b);
    GmuG3cTraceInit(&p->g3c);
    GmuG4TraceInit(&p->g4);
    GmuG5TraceInit(&p->g5);
    GmuG5bTraceInit(&p->g5b);
    GmuZ1TraceInit(&p->z1);
    GmuS1TraceInit(&p->s1);
    GmuR1TraceInit(&p->r1);
    GmuD1TraceInit(&p->d1, Disp);
    GmuV1TraceInit(&p->v1);
    GmuA1TraceInit(&p->a1);
    GmuT1TraceInit(&p->t1);
    GmuW1TraceInit(&p->w1);
    GmuM1TraceInit(&p->m1);
    GmuQ1TraceInit(&p->q1);
    GmuH1TraceInit(&p->h1);
    GmuB1TraceInit(&p->b1);
    GmuP1TraceInit(&p->p1);
    GmuP2TraceInit(&p->p2);
    GmuW3TraceInit(&p->w3);
    RtlZeroMemory(&p->h1Work,sizeof(p->h1Work)); p->h1Work.Completed=0xFFFFFFFF;
    RtlZeroMemory(&p->gx,sizeof(p->gx));
    p->gx.OobStatus=STATUS_NOT_FOUND; p->gx.HaltStatus=STATUS_NOT_FOUND; p->gx.SlumberStatus=STATUS_NOT_FOUND;
    p->gx.BusyStatus=STATUS_NOT_FOUND; p->gx.RpmhStopStatus=STATUS_NOT_FOUND; p->gx.IdleStatus=STATUS_NOT_FOUND;
    p->gx.PowerCounterRestoreStatus=STATUS_NOT_FOUND; p->gx.BreadcrumbStatus=STATUS_SUCCESS;
    p->gx.OobPolls=0xFFFFFFFF; p->gx.OobInfo=0xFFFFFFFF; p->gx.BusyPolls=0xFFFFFFFF;
    p->gx.PowerCounterOriginal=0xFFFFFFFF; p->gx.RpmhStopPolls=0xFFFFFFFF; p->gx.IdlePolls=0xFFFFFFFF;
    p->gx.IdleLast=0xFFFFFFFF; p->gx.BusyLast=0xFFFFFFFF; p->gx.RpmhStopLast=0xFFFFFFFF;
    for (ULONG i=0;i<2;++i)
    { p->gx.HaltPolls[i]=0xFFFFFFFF; p->gx.HaltAck[i]=0xFFFFFFFF; p->gx.QueueEmpty[i]=0xFFFFFFFF; }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->gx.Snap);++i)
    {
        p->gx.Snap[i][0]=i;
        for (ULONG j=1;j<RTL_NUMBER_OF(p->gx.Snap[i]);++j) { p->gx.Snap[i][j]=0xFFFFFFFF; }
    }
    RtlZeroMemory(&p->clocks,sizeof(p->clocks)); p->clocks.Status=STATUS_NOT_FOUND; p->clocks.RestoreStatus=STATUS_NOT_FOUND;
    for (ULONG i=0;i<6;++i) { p->clocks.Gcc[i]=0xFFFFFFFF; }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->clocks.Rcgs);++i)
    {
        GMU_CLOCK_RCG* r=&p->clocks.Rcgs[i];
        r->CmdOffset=i==0 ? 0x1120 : 0x117C; r->CfgOffset=r->CmdOffset+4;
        r->TargetCfg=i==0 ? 0x602 : 0x603;
        r->OriginalCmd=0xFFFFFFFF; r->OriginalCfg=0xFFFFFFFF;
        r->SetCmd=0xFFFFFFFF; r->SetCfg=0xFFFFFFFF; r->SetPolls=0xFFFFFFFF;
        r->RestoreCmd=0xFFFFFFFF; r->RestoreCfg=0xFFFFFFFF;
        r->RestorePolls=0xFFFFFFFF; r->PendingPolls=0xFFFFFFFF;
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->clocks.Branches);++i)
    { for (ULONG j=0;j<RTL_NUMBER_OF(p->clocks.Branches[i]);++j) { p->clocks.Branches[i][j]=0xFFFFFFFF; } }
    RtlZeroMemory(&p->hfi,sizeof(p->hfi)); p->hfi.Status=STATUS_NOT_FOUND; p->hfi.CtrlStatus=0xFFFFFFFF;
    p->hfi.ExtraEnabled=VoteGx; p->hfi.ExtraStatus=STATUS_NOT_FOUND;
    RtlZeroMemory(&p->gbif,sizeof(p->gbif)); p->gbif.Status=STATUS_NOT_FOUND; p->gbif.RestoreStatus=STATUS_NOT_FOUND;
    p->gbif.BadIndex=0xFFFFFFFF; p->gbif.RestoreBadIndex=0xFFFFFFFF;
    for (ULONG i=0;i<RTL_NUMBER_OF(p->gbif.Entries);++i)
    {
        p->gbif.Entries[i].Reg=0x3C03+i; p->gbif.Entries[i].Value=0x00071620;
        p->gbif.Entries[i].Original=0xFFFFFFFF; p->gbif.Entries[i].Readback=0xFFFFFFFF; p->gbif.Entries[i].Restored=0xFFFFFFFF;
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->hfi.Messages);++i) { p->hfi.Messages[i].Status=STATUS_NOT_FOUND; }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->hfi.Queues);++i)
    {
        p->hfi.Queues[i][0]=i;
        for (ULONG j=1;j<RTL_NUMBER_OF(p->hfi.Queues[i]);++j) { p->hfi.Queues[i][j]=0xFFFFFFFF; }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->hfi.Power);++i)
    {
        p->hfi.Power[i][0]=i;
        for (ULONG j=1;j<RTL_NUMBER_OF(p->hfi.Power[i]);++j) { p->hfi.Power[i][j]=0xFFFFFFFF; }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->hfi.Rscc);++i)
    {
        p->hfi.Rscc[i][0]=i;
        for (ULONG j=1;j<RTL_NUMBER_OF(p->hfi.Rscc[i]);++j) { p->hfi.Rscc[i][j]=0xFFFFFFFF; }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(p->hfi.Extra);++i)
    {
        p->hfi.Extra[i][0]=i;
        for (ULONG j=1;j<RTL_NUMBER_OF(p->hfi.Extra[i]);++j) { p->hfi.Extra[i][j]=0xFFFFFFFF; }
    }
    RtlCopyMemory(p->setup,GmuBootSetup,sizeof(p->setup));
    RtlCopyMemory(p->rscc,GmuBootRscc,sizeof(p->rscc));
}
