// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
static NTSTATUS GmuGxOob(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc, GMU_GX_TRACE* T,
                         GMU_GX_REG_TRACE* GxReg = NULL, GMU_GX_HALT_TRACE* Halt = NULL,
                         GMU_GX_INIT_TRACE* Init = NULL, BOOLEAN AddrMode = FALSE, GMU_GX_HWCG_TRACE* Hwcg = NULL,
                         GMU_GX_CFG_TRACE* Cfg = NULL, GMU_GX_STAGE_E_TRACE* StageE = NULL,
                         GMU_GX_STAGE_F_TRACE* StageF = NULL, GMU_G1_TRACE* G1 = NULL, GMU_G2_TRACE* G2 = NULL,
                         GMU_G3_TRACE* G3 = NULL, GMU_G3B_TRACE* G3b = NULL, GMU_G3C_TRACE* G3c = NULL,
                         GMU_G4_TRACE* G4 = NULL, GMU_G5_TRACE* G5 = NULL, GMU_G5B_TRACE* G5b = NULL,
                         GMU_Z1_TRACE* Z1 = NULL,HANDLE Diag = NULL,const UCHAR* Zap = NULL,ULONG ZapLen = 0,
                         GMU_S1_TRACE* S1 = NULL, GMU_R1_TRACE* R1 = NULL, GMU_D1_TRACE* D1 = NULL, GMU_V1_TRACE* V1 = NULL, GMU_A1_TRACE* A1 = NULL, GMU_T1_TRACE* T1 = NULL, GMU_W1_TRACE* W1 = NULL, GMU_M1_TRACE* M1 = NULL, GMU_Q1_TRACE* Q1 = NULL, GMU_H1_TRACE* H1 = NULL, GMU_H1_WORK* H1Work = NULL, GMU_B1_TRACE* B1 = NULL, GMU_P1_TRACE* P1 = NULL, GMU_P2_TRACE* P2 = NULL)
{
    NTSTATUS st=GmuGxStep(Params,0x7C0,T);
    if (!NT_SUCCESS(st)) { T->OobStatus=st; return st; }
    WRITE_REGISTER_ULONG(GmuReg(S,R_GMU2HOST_INTR_CLR),0x80000000UL);
    GmuGxSnap(S,Cc,T,0);
    st=GmuGxStep(Params,0x7C1,T);
    if (!NT_SUCCESS(st)) { T->OobStatus=st; return st; }
    T->Attempted=1;
    WRITE_REGISTER_ULONG(GmuReg(S,R_HOST2GMU_INTR_SET),0x40000000UL);
    GmuGxStep(Params,0x7C2,T);
    T->OobStatus=GmuGxWait(GmuReg(S,R_GMU2HOST_INTR_INFO),0x80000000UL,0x80000000UL,
                            100,100,&T->OobPolls,&T->OobInfo);
    // Clear/release are mandatory after publication, even if persistence or ACK waiting failed.
    GmuGxStep(Params,0x7C3,T);
    WRITE_REGISTER_ULONG(GmuReg(S,R_GMU2HOST_INTR_CLR),0x80000000UL);
    GmuGxSnap(S,Cc,T,1);
    if (GxReg!=NULL)
    {
        GmuGxReadReg(S,Params,Cc,T,GxReg,Halt);
        if (Halt!=NULL && Halt->Status==STATUS_NOT_FOUND && Halt->Reason==GX_REG_NOT_REACHED)
        {
            Halt->Reason=GxReg->Reason==GX_REG_READ ? 8 : GxReg->Reason;
            Halt->Gdscr=GxReg->Gdscr; Halt->GxHm=GxReg->GxHm;
            Halt->Status=STATUS_INVALID_DEVICE_STATE; // six reads did not complete; no writes allowed
        }
    }
    if (Init!=NULL)
    {
        if (Halt!=NULL && NT_SUCCESS(Halt->Status) && Halt->Count==2)
        {
            Init->Status=GmuGxSecvid(S,Params,Cc,T,Init);
            if (NT_SUCCESS(Init->Status) && AddrMode)
            { Init->Status=GmuGxAddrMode(S,Params,Cc,T,Init); }
        }
        else { Init->Reason=8; Init->Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (Hwcg!=NULL)
    {
        if (Init!=NULL && NT_SUCCESS(Init->Status) && Init->Count==16)
        { Hwcg->Status=GmuGxHwcg(S,Params,Cc,T,Hwcg); }
        else { Hwcg->Reason=8; Hwcg->Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (Cfg!=NULL)
    {
        if (Hwcg!=NULL && NT_SUCCESS(Hwcg->Status)) { Cfg->Status=GmuGxCfg(S,Params,Cc,T,Cfg); }
        else { Cfg->Reason=8; Cfg->Status=STATUS_INVALID_DEVICE_STATE; }
        if (Cfg->CxWritten&4) { T->PowerCounterOriginal=Cfg->CxBefore[2]; T->PowerCounterSaved=1; }
    }
    if (StageE!=NULL)
    {
        if (Cfg!=NULL && NT_SUCCESS(Cfg->Status)) { StageE->Status=GmuGxStageE(S,Params,Cc,T,StageE); }
        else { StageE->Reason=8; StageE->Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (StageF!=NULL)
    {
        if (StageE!=NULL && NT_SUCCESS(StageE->Status)) { StageF->Status=GmuGxStageF(S,Params,Cc,T,StageF); }
        else { StageF->Reason=8; StageF->Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (G1!=NULL)
    {
        if (StageF!=NULL && NT_SUCCESS(StageF->Status) && NT_SUCCESS(G1->MemoryStatus))
        { G1->RegisterStatus=GmuG1Registers(S,Params,Cc,T,G1); }
        else { G1->Reason=8; G1->RegisterStatus=STATUS_INVALID_DEVICE_STATE; }
    }
    if (G2!=NULL)
    {
        if (G1!=NULL && NT_SUCCESS(G1->RegisterStatus) && NT_SUCCESS(G1->MemoryStatus) && G1->Count==7)
        {
            const BOOLEAN bases=GmuG1BasesMatch(G1);
            if (bases) { G2->Status=GmuG2Start(S,Params,Cc,T,G2); }
            else { G2->Reason=12; G2->Status=STATUS_INVALID_DEVICE_STATE; }
        }
        else { G2->Reason=8; G2->Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (G3!=NULL)
    {
        if (G2!=NULL && NT_SUCCESS(G2->Status)) { G3->Cp.Status=GmuG3Submit(S,Params,Cc,T,G3); }
        else { G3->Cp.Reason=8; G3->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (G3b!=NULL)
    {
        if (G3!=NULL && NT_SUCCESS(G3->Cp.Status)) { G3b->Cp.Status=GmuG3bSubmit(S,Params,Cc,T,G3b); }
        else { G3b->Cp.Reason=8; G3b->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (G3c!=NULL)
    {
        if (G3b!=NULL && NT_SUCCESS(G3b->Cp.Status)) { G3c->Cp.Status=GmuG3cSubmit(S,Params,Cc,T,G3c); }
        else { G3c->Cp.Reason=8; G3c->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (G4!=NULL)
    {
        if (G3c!=NULL && NT_SUCCESS(G3c->Cp.Status)) { G4->Cp.Status=GmuG4Submit(S,Params,Cc,T,G4); }
        else { G4->Cp.Reason=8; G4->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (G5!=NULL)
    {
        if (G4!=NULL && NT_SUCCESS(G4->Cp.Status)) { G5->Cp.Status=GmuG5Submit(S,Params,Cc,T,G5); }
        else { G5->Cp.Reason=8; G5->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (G5b!=NULL)
    {
        if (GmuG5bCanFollow(G5)) { G5b->Draw.Cp.Status=GmuG5bSubmit(S,Params,Cc,T,G5b); }
        else { G5b->Draw.Cp.Reason=8; G5b->Draw.Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (Z1!=NULL)
    {
        if (GmuZ1CanFollow(G5b, S->AllowWarm)) { Z1->Gpu.Draw.Cp.Status=GmuZ1Submit(S,Params,Cc,T,Z1,Diag,Zap,ZapLen); }
        else { Z1->Gpu.Draw.Cp.Reason=8; Z1->Gpu.Draw.Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (S1!=NULL)
    {
        if (Z1!=NULL) { S1->ZChecks=Z1->Gpu.Draw.Checks; S1->ZReason=Z1->Gpu.Draw.Cp.Reason; }
        if (GmuS1CanFollow(Z1)) { S1->Checks=1; S1->Cp.Status=GmuS1Submit(S,Params,Cc,T,S1); }
        else { S1->Cp.Reason=8; S1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (R1!=NULL)
    {
        if (S1!=NULL) { R1->SChecks=S1->Checks; R1->SReason=S1->Cp.Reason; }
        if (GmuR1CanFollow(S1)) { R1->Checks=1; R1->Cp.Status=GmuR1Submit(S,Params,Cc,T,R1); }
        else { R1->Cp.Reason=8; R1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (D1!=NULL)
    {
        if (R1!=NULL) { D1->RChecks=R1->Checks; D1->RReason=R1->Cp.Reason; }
        if (GmuD1CanFollow(R1)) { D1->Checks=1; D1->Cp.Status=GmuD1Submit(S,Params,Cc,T,D1,Diag); }
        else { D1->Cp.Reason=8; D1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (V1!=NULL)
    {
        if (D1!=NULL) { V1->DChecks=D1->Checks; V1->DReason=D1->Cp.Reason; }
        if (GmuV1CanFollow(D1)) { V1->Checks=1; V1->Cp.Status=GmuV1Submit(S,Params,Cc,T,V1,Diag,D1); }
        else { V1->Cp.Reason=8; V1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (A1!=NULL)
    {
        if (V1!=NULL) { A1->VChecks=V1->Checks; A1->VReason=V1->Cp.Reason; }
        if (GmuA1CanFollow(V1)) { A1->Checks=1; A1->Cp.Status=GmuA1Submit(S,Params,Cc,T,A1,Diag,D1); }
        else { A1->Cp.Reason=8; A1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (T1!=NULL)
    {
        if (A1!=NULL) { T1->AChecks=A1->Checks; T1->AReason=A1->Cp.Reason; }
        if (GmuT1CanFollow(A1)) { T1->Checks=1; T1->Cp.Status=GmuT1Submit(S,Params,Cc,T,T1,Diag,D1); }
        else { T1->Cp.Reason=8; T1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (W1!=NULL)
    {
        if (T1!=NULL) { W1->TChecks=T1->Checks; W1->TReason=T1->Cp.Reason; }
        if (G1!=NULL) { W1->RbCntlG1=G1->After[4]; }
        if (GmuW1CanFollow(T1)) { W1->Cp.Status=GmuW1Submit(S,Params,Cc,T,W1,Diag,D1); }
        else { W1->Cp.Reason=8; W1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (M1!=NULL)
    {
        if (W1!=NULL) { M1->WChecks=W1->Checks; M1->WReason=W1->Cp.Reason; }
        if (GmuM1CanFollow(W1)) { M1->Cp.Status=GmuM1Submit(S,Params,Cc,T,M1,Diag,D1); }
        else { M1->Cp.Reason=8; M1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (Q1!=NULL)
    {
        if (M1!=NULL) { Q1->MChecks=M1->Checks; Q1->MReason=M1->Cp.Reason; }
        if (GmuQ1CanFollow(M1)) { Q1->Cp.Status=GmuQ1Submit(S,Params,Cc,T,Q1,Diag,D1); }
        else { Q1->Cp.Reason=8; Q1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (H1!=NULL && H1Work!=NULL)
    {
        if (Q1!=NULL) { H1->QChecks=Q1->Checks; H1->QReason=Q1->Cp.Reason; }
        if (GmuH1CanFollow(Q1)) { H1->Cp.Status=GmuH1Submit(S,Params,Cc,T,H1,H1Work,Diag,D1); }
        else { H1->Cp.Reason=8; H1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (B1!=NULL && H1Work!=NULL)
    {
        if (H1!=NULL) { B1->HChecks=H1->Checks; B1->HReason=H1->Cp.Reason; }
        if (GmuB1CanFollow(H1)) { B1->Cp.Status=GmuB1Submit(S,Params,Cc,T,B1,H1Work,Diag,D1,H1); }
        else { B1->Cp.Reason=8; B1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (P1!=NULL && H1Work!=NULL)
    {
        // P-1 runs before the OOB vote is released below, and keeps running until the stop request.
        if (GmuP1CanFollow(B1)) { P1->Cp.Status=GmuRunSession(S,Params,Cc,T,P1,H1Work,Diag,B1,P2); }
        else { P1->Cp.Reason=8; P1->SessionReason=8; P1->Cp.Status=STATUS_INVALID_DEVICE_STATE; }
    }
    if (S->IrqKeep) { return STATUS_IO_DEVICE_ERROR; } // retain the OOB vote and all ISR mappings
    GmuGxStep(Params,0x7C4,T);
    WRITE_REGISTER_ULONG(GmuReg(S,R_HOST2GMU_INTR_SET),0x80000000UL);
    return NT_SUCCESS(T->OobStatus) ? T->BreadcrumbStatus : T->OobStatus;
}
static NTSTATUS GmuGxSlumber(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc,
                             GMU_GX_TRACE* T, GMU_HFI_TRACE* Hfi)
{
    GmuGxStep(Params,0x7D0,T);
    T->IdleStatus=GmuGxWait(GmuReg(S,R_GMU_RPMH_POWER_STATE),0xFFFFFFFFUL,0,
                              100,100,&T->IdlePolls,&T->IdleLast);
    volatile ULONG* halt=static_cast<volatile ULONG*>(S->Maps[6])+0x45;
    volatile ULONG* ack=static_cast<volatile ULONG*>(S->Maps[6])+0x46;
    T->HaltStatus=STATUS_SUCCESS;
    NTSTATUS st=GmuGxStep(Params,0x7D1,T);
    if (NT_SUCCESS(st))
    {
        WRITE_REGISTER_ULONG(halt,1);
        GmuGxStep(Params,0x7D2,T);
        st=GmuGxWait(ack,1,1,10,1000,&T->HaltPolls[0],&T->HaltAck[0]);
    }
    if (!NT_SUCCESS(st)) { T->HaltStatus=st; }
    st=GmuGxStep(Params,0x7D3,T);
    if (NT_SUCCESS(st))
    {
        WRITE_REGISTER_ULONG(halt,2);
        st=GmuGxWait(ack,2,2,10,1000,&T->HaltPolls[1],&T->HaltAck[1]);
    }
    if (!NT_SUCCESS(st) && NT_SUCCESS(T->HaltStatus)) { T->HaltStatus=st; }
    // The GMU needs DDR access to consume PREPARE_SLUMBER from the HFI ring.
    if (!NT_SUCCESS(T->HaltStatus)) { return T->HaltStatus; }
    GmuGxStep(Params,0x7D4,T);
    WRITE_REGISTER_ULONG(halt,0);
    st=GmuGxStep(Params,0x7D5,T);
    if (NT_SUCCESS(st))
    {
        if (!T->PowerCounterSaved) { T->PowerCounterOriginal=READ_REGISTER_ULONG(GmuReg(S,0x1F840)); }
        T->PowerCounterSaved=1; WRITE_REGISTER_ULONG(GmuReg(S,0x1F840),0);
    }
    ULONG slumber[3]={};
    T->SlumberStatus=GmuHfiExchange(S,Params,slumber,RTL_NUMBER_OF(slumber),33,6,0x7E0,Hfi,&Hfi->Messages[5]);
    Hfi->Messages[5].Status=T->SlumberStatus;
    if (!NT_SUCCESS(T->SlumberStatus)) { return T->SlumberStatus; }
    GmuGxStep(Params,0x7F0,T);
    WRITE_REGISTER_ULONG(GmuReg(S,0x23B10),0);
    WRITE_REGISTER_ULONG(GmuReg(S,R_CX_FALNEXT_INTF),1);
    GmuGxStep(Params,0x7F1,T);
    T->BusyStatus=GmuGxWait(GmuReg(S,0x23B0C),1UL<<23,0,100,100,&T->BusyPolls,&T->BusyLast);
    GmuGxStep(Params,0x7F2,T);
    KeMemoryBarrier();
    for (ULONG q=0;q<2;++q)
    {
        volatile ULONG* h=GmuHfiHeader(S,q);
        T->QueueEmpty[q]=h[10]==h[11] ? 1 : 0;
    }
    GmuHfiQueues(S,Hfi,7); GmuGxSnap(S,Cc,T,2);
    if (!NT_SUCCESS(T->BusyStatus)) { return T->BusyStatus; }

    // Firmware is idle. Hold clients and arbiter through reset until GX is off.
    WRITE_REGISTER_ULONG(halt,1);
    T->HaltStatus=GmuGxWait(ack,1,1,10,1000,&T->HaltPolls[0],&T->HaltAck[0]);
    if (!NT_SUCCESS(T->HaltStatus)) { return T->HaltStatus; }
    WRITE_REGISTER_ULONG(halt,3);
    T->HaltStatus=GmuGxWait(ack,3,3,10,1000,&T->HaltPolls[1],&T->HaltAck[1]);
    return T->HaltStatus;
}
static BOOLEAN GmuGxRpmhStop(GMU_TEST* S, HANDLE Params, GMU_GX_TRACE* T)
{
    BOOLEAN issued=FALSE;
    NTSTATUS st=GmuGxStep(Params,0x7F4,T);
    if (NT_SUCCESS(st))
    {
        WRITE_REGISTER_ULONG(GmuReg(S,0x23B07),1);
        issued=TRUE;
        GmuGxStep(Params,0x7F5,T);
        st=GmuGxWait(static_cast<volatile ULONG*>(S->Maps[5])+0x004,1UL<<16,1UL<<16,
                      100,100,&T->RpmhStopPolls,&T->RpmhStopLast);
    }
    T->RpmhStopStatus=st;
    GmuGxStep(Params,0x7F6,T); WRITE_REGISTER_ULONG(GmuReg(S,0x23B07),0);
    return issued;
}
// W-7a (a6xx_rpmh_start): wake an RSCC left in PDC sleep by an earlier GmuGxRpmhStop in the same boot.
// Must run AFTER p->rscc (microcode 0x180..0x184 + STATUS0 bit24) and p->setup (GMU_RPMH_CTRL=0xF11).
static NTSTATUS GmuGxRpmhStart(GMU_TEST* S, HANDLE Params, HANDLE Diag)
{
    NTSTATUS st=GmuStep(Params,0x681);
    if (!NT_SUCCESS(st)) { return st; }
    WRITE_REGISTER_ULONG(GmuReg(S,0x23B07),1UL<<1); // RSCC_CONTROL_REQ bit1 = WAKE
    ULONG polls=0, last=0, stage=2;
    st=GmuGxWait(GmuReg(S,0x23B08),1UL<<1,1UL<<1,100,100,&polls,&last);
    if (NT_SUCCESS(st))
    {
        stage=3;
        st=GmuGxWait(static_cast<volatile ULONG*>(S->Maps[5])+0x101,0xFFFFFFFFUL,0,100,100,&polls,&last);
    }
    WRITE_REGISTER_ULONG(GmuReg(S,0x23B07),0);
    if (NT_SUCCESS(st))
    {
        ULONG ackPolls=0, ackLast=0;
        (void)GmuGxWait(GmuReg(S,0x23B08),1UL<<1,0,100,20,&ackPolls,&ackLast);
        EpiSetDword(Diag,L"GpuRsccWarmWake",1);
        EpiSetDword(Diag,L"GpuRsccWarmWakeLast",READ_REGISTER_ULONG(static_cast<volatile ULONG*>(S->Maps[5])+0x004));
    }
    else
    {
        EpiSetDword(Diag,L"GpuRsccWarmWake",stage);
        EpiSetDword(Diag,L"GpuRsccWarmWakeLast",last);
    }
    return st;
}
