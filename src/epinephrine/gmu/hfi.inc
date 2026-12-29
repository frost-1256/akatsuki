// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// Non-legacy HFI wire facts: G0_GPU_SURVEY.md section 9.11 and mainline a6xx_hfi.h.
// Volatile accesses + barriers publish non-cached shared RAM; command/W1C registers are not compared.
struct GMU_HFI_MESSAGE {
    ULONG Header;
    NTSTATUS Status;
    ULONG AckDwords, Ack[19], Skipped, FwErrors, LastFwError[4];
    ULONG LastSkippedDwords, LastSkipped[8];
};
static_assert(sizeof(GMU_HFI_MESSAGE)==148,"HFI message diagnostic ABI");
struct GMU_HFI_TRACE {
    BOOLEAN Attempted, BwPublished, ExtraEnabled;
    NTSTATUS Status;
    NTSTATUS ExtraStatus;
    ULONG CtrlStatus;
    GMU_HFI_MESSAGE Messages[6];
    ULONG Queues[9][7]; // stage, then {read_index, write_index} for command/response/debug
    ULONG Power[4][6];  // stage, RPMh power, GX GDSCR, GX HM, HFI status, interrupt info
    ULONG Rscc[4][5];   // same stages as Power: stage, status0, seq_busy, control_req, control_ack
    ULONG Extra[5][12]; // Power stages 0..3, plus stage 4 immediately before GX vote
};
static NTSTATUS GmuHfiExtra(GMU_TEST* S, HANDLE Params, GMU_HFI_TRACE* T, ULONG Stage)
{
    volatile ULONG* r=static_cast<volatile ULONG*>(S->Maps[5]);
    volatile ULONG* g=static_cast<volatile ULONG*>(S->Maps[6]);
    volatile ULONG* regs[]={static_cast<volatile ULONG*>(S->Maps[7]),
        r+0xD18/4,r+0xFB8/4,r+0x1258/4,r+0x14F8/4,
        GmuReg(S,0x23B0C),GmuReg(S,0x23B0D),g+3,g+4,g+5,g+6};
    for (ULONG i=0;i<RTL_NUMBER_OF(regs);++i)
    {
        const NTSTATUS st=GmuStep(Params,0x770+Stage*0x10+i);
        if (!NT_SUCCESS(st))
        {
            if (T->ExtraStatus==STATUS_NOT_FOUND || NT_SUCCESS(T->ExtraStatus)) { T->ExtraStatus=st; }
            return st;
        }
        T->Extra[Stage][i+1]=READ_REGISTER_ULONG(regs[i]);
    }
    if (T->ExtraStatus==STATUS_NOT_FOUND) { T->ExtraStatus=STATUS_SUCCESS; }
    return STATUS_SUCCESS;
}
static volatile ULONG* GmuHfiHeader(GMU_TEST* S, ULONG Queue)
{
    return static_cast<volatile ULONG*>(GmuFind(S,EPI_GMU_HFI_IOVA,EPI_GMU_HFI_SIZE)->Va)+6+Queue*12;
}
static volatile ULONG* GmuHfiData(GMU_TEST* S, ULONG Queue)
{
    return static_cast<volatile ULONG*>(GmuFind(S,EPI_GMU_HFI_IOVA,EPI_GMU_HFI_SIZE)->Va)+(Queue+1)*0x400;
}
static VOID GmuHfiQueues(GMU_TEST* S, GMU_HFI_TRACE* T, ULONG Stage)
{
    KeMemoryBarrier();
    for (ULONG q=0;q<3;++q)
    {
        volatile ULONG* h=GmuHfiHeader(S,q);
        T->Queues[Stage][1+q*2]=h[10]; T->Queues[Stage][2+q*2]=h[11];
    }
}
static VOID GmuHfiPower(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc, GMU_HFI_TRACE* T, ULONG Stage)
{
    T->Power[Stage][1]=READ_REGISTER_ULONG(GmuReg(S,R_GMU_RPMH_POWER_STATE));
    T->Power[Stage][2]=READ_REGISTER_ULONG(Cc+0x100C/4);
    T->Power[Stage][3]=READ_REGISTER_ULONG(GmuReg(S,0x1F8D0));
    T->Power[Stage][4]=READ_REGISTER_ULONG(GmuReg(S,R_HFI_CTRL_STATUS));
    T->Power[Stage][5]=READ_REGISTER_ULONG(GmuReg(S,R_GMU2HOST_INTR_INFO));
    T->Rscc[Stage][1]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(S->Maps[5])+0x004);
    T->Rscc[Stage][2]=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(S->Maps[5])+0x101);
    T->Rscc[Stage][3]=READ_REGISTER_ULONG(GmuReg(S,0x23B07));
    T->Rscc[Stage][4]=READ_REGISTER_ULONG(GmuReg(S,0x23B08));
    if (T->ExtraEnabled) { GmuHfiExtra(S,Params,T,Stage); }
}
static BOOLEAN GmuHfiIdle(GMU_TEST* S, volatile ULONG* Cc, BOOLEAN RpmhStopIssued = FALSE)
{
    // Reset/GX off and a cleared request remain mandatory in both awake and sleeping RSCC states.
    if (READ_REGISTER_ULONG(GmuReg(S,R_CM3_SYSRESET))!=1 ||
        READ_REGISTER_ULONG(GmuReg(S,0x23B07))!=0 ||
        (READ_REGISTER_ULONG(Cc+0x100C/4)&0x80000001UL)!=1 ||
        (READ_REGISTER_ULONG(GmuReg(S,0x1F8D0))&0xC0)!=0xC0) { return FALSE; }
    const ULONG busy=READ_REGISTER_ULONG(static_cast<volatile ULONG*>(S->Maps[5])+0x101);
    if (RpmhStopIssued && busy==1 &&
        (READ_REGISTER_ULONG(static_cast<volatile ULONG*>(S->Maps[5])+0x004)&(1UL<<16)))
    { return TRUE; } // sleep completion: unlike rpmh_start, rpmh_stop does not wait for SEQ_BUSY=0
    return busy==0 && READ_REGISTER_ULONG(GmuReg(S,0x23B08))==0;
}
static VOID GmuHfiDiag(HANDLE Diag, const GMU_HFI_TRACE* T)
{
    EpiSetDword(Diag,L"GpuGmuHfiStatus",static_cast<ULONG>(T->Status));
    EpiSetDword(Diag,L"GpuGmuHfiCtrlStatus",T->CtrlStatus);
    EpiSetDword(Diag,L"GpuGmuHfiBwPublished",T->BwPublished ? 1 : 0);
    EpiSetValue(Diag,L"GpuGmuHfiMessages",REG_BINARY,T->Messages,sizeof(T->Messages));
    EpiSetValue(Diag,L"GpuGmuHfiQueues",REG_BINARY,T->Queues,sizeof(T->Queues));
    EpiSetValue(Diag,L"GpuGmuHfiPower",REG_BINARY,T->Power,sizeof(T->Power));
    EpiSetValue(Diag,L"GpuGmuHfiRscc",REG_BINARY,T->Rscc,sizeof(T->Rscc));
    if (T->ExtraEnabled)
    {
        EpiSetDword(Diag,L"GpuGmuHfiExtraStatus",static_cast<ULONG>(T->ExtraStatus));
        EpiSetValue(Diag,L"GpuGmuHfiExtra",REG_BINARY,T->Extra,sizeof(T->Extra));
    }
}
static NTSTATUS GmuHfiPulse(GMU_TEST* S, HANDLE Params, ULONG Reg, ULONG Step)
{
    const NTSTATUS st=GmuStep(Params,Step);
    if (!NT_SUCCESS(st)) { return st; }
    WRITE_REGISTER_ULONG(GmuReg(S,Reg),1);
    return STATUS_SUCCESS;
}
static NTSTATUS GmuHfiExchange(GMU_TEST* S, HANDLE Params, ULONG* Words, ULONG Count,
                              ULONG Id, ULONG Seq, ULONG Step, GMU_HFI_TRACE* T, GMU_HFI_MESSAGE* M)
{
    const ULONG mask=0x3FF, padded=(Count+3)&~3UL;
    Words[0]=(Seq<<20)|(Count<<8)|Id; M->Header=Words[0];
    volatile ULONG* cmd=GmuHfiHeader(S,0);
    const ULONG read=cmd[10], write=cmd[11];
    if (cmd[3]!=0x400 || read>mask || write>mask || ((read|write)&3)!=0 ||
        cmd[1]!=EPI_GMU_HFI_IOVA+0x1000) { return STATUS_IO_DEVICE_ERROR; }
    KeMemoryBarrier();
    if (((read-write-1)&mask)<padded) { return STATUS_DEVICE_BUSY; }
    NTSTATUS st=GmuStep(Params,Step); if (!NT_SUCCESS(st)) { return st; }
    volatile ULONG* dst=GmuHfiData(S,0);
    for (ULONG i=0;i<padded;++i) { dst[(write+i)&mask]=i<Count ? Words[i] : 0xFAFAFAFA; }
    KeMemoryBarrier();
    if (Id==3) { T->BwPublished=TRUE; } // even a failed doorbell can leave a command visible to GMU
    cmd[11]=(write+padded)&mask;
    KeMemoryBarrier();
    st=GmuHfiPulse(S,Params,R_HOST2GMU_INTR_SET,Step+1); if (!NT_SUCCESS(st)) { return st; }
    st=GmuStep(Params,Step+2); if (!NT_SUCCESS(st)) { return st; }
    BOOLEAN notified=FALSE;
    for (ULONG tick=0;tick<10000;++tick) // total ACK wait budget: 10000 x 100 us, including empty/rejected messages
    {
        if (READ_REGISTER_ULONG(GmuReg(S,R_GMU2HOST_INTR_INFO))&1)
        {
            st=GmuHfiPulse(S,Params,R_GMU2HOST_INTR_CLR,Step+3);
            if (!NT_SUCCESS(st)) { return st; }
            notified=TRUE;
        }
        volatile ULONG* rsp=GmuHfiHeader(S,1);
        const ULONG r=rsp[10], w=rsp[11];
        if (rsp[3]!=0x400 || r>mask || w>mask || ((r|w)&3)!=0 ||
            rsp[1]!=EPI_GMU_HFI_IOVA+0x2000) { return STATUS_IO_DEVICE_ERROR; }
        KeMemoryBarrier();
        if (notified && r!=w)
        {
            volatile ULONG* src=GmuHfiData(S,1);
            const ULONG header=src[r], n=(header>>8)&0xFF, occupied=(w-r)&mask;
            const ULONG advance=(n+3)&~3UL;
            if (n==0 || n>RTL_NUMBER_OF(M->Ack) || advance>occupied)
            { M->AckDwords=n; M->Ack[0]=header; return STATUS_IO_DEVICE_ERROR; }
            ULONG packet[19]={};
            for (ULONG i=0;i<n;++i) { packet[i]=src[(r+i)&mask]; }
            KeMemoryBarrier(); rsp[10]=(r+advance)&mask; KeMemoryBarrier();
            if ((header&0xFF)==100)
            {
                if (n<4) { return STATUS_IO_DEVICE_ERROR; }
                ++M->FwErrors;
                for (ULONG i=0;i<4;++i) { M->LastFwError[i]=packet[i]; }
            }
            else if (n>=3 && ((packet[1]>>20)&0xFFF)==Seq)
            {
                M->AckDwords=n;
                for (ULONG i=0;i<n;++i) { M->Ack[i]=packet[i]; }
                return packet[1]==Words[0] && packet[2]==0 ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
            }
            // Preserve the last packet we skipped, including FW error notifications.
            ++M->Skipped; M->LastSkippedDwords=n;
            for (ULONG i=0;i<RTL_NUMBER_OF(M->LastSkipped);++i)
            { M->LastSkipped[i]=i<n ? packet[i] : 0; }
        }
        else if (r==w) { rsp[8]=1; KeMemoryBarrier(); } // recheck indices on next pass, avoiding a lost wakeup
        KeStallExecutionProcessor(100);
    }
    return STATUS_IO_TIMEOUT;
}
static NTSTATUS GmuHfiTables(GMU_TEST* S, HANDLE Params, volatile ULONG* Cc, GMU_HFI_TRACE* T,
                            BOOLEAN StartFirmware, BOOLEAN VoteGx)
{
    T->Attempted=TRUE;
    GmuHfiQueues(S,T,0); GmuHfiPower(S,Params,Cc,T,0);
    if (VoteGx && !NT_SUCCESS(T->ExtraStatus)) { return T->ExtraStatus; }
    NTSTATUS st=GmuHfiPulse(S,Params,R_GMU2HOST_INTR_CLR,0x700);
    if (!NT_SUCCESS(st)) { return st; }
    st=GmuHfiPulse(S,Params,R_HFI_CTRL_INIT,0x701); if (!NT_SUCCESS(st)) { return st; }
    st=GmuStep(Params,0x702); if (!NT_SUCCESS(st)) { return st; }
    for (ULONG i=0;i<=100;++i)
    {
        T->CtrlStatus=READ_REGISTER_ULONG(GmuReg(S,R_HFI_CTRL_STATUS));
        if (T->CtrlStatus&1) { break; }
        if (i==100) { return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(100);
    }
    GmuHfiQueues(S,T,1);
    // 59 dwords: header/counts, sixteen {GX vote, ACD, kHz}, four {CX vote, kHz}.
    // Sourced from EpiDefaultSocProfile()->Opps[] (SM7325 verified OPPs:
    //   GX 1: 315 MHz LOW_SVS (64)  vote 0x00400201
    //   GX 2: 450 MHz SVS     (128) vote 0x00800302
    //   GX 3: 550 MHz SVS_L1  (192) vote 0x00C00403).
    const EPI_SOC_PROFILE* soc=EpiDefaultSocProfile();
    const ULONG oppCount=(soc->OppCount<=EPI_SOC_MAX_OPPS && soc->OppCount<=15UL) ? soc->OppCount : 0UL;
    ULONG perf[59]={}; perf[1]=oppCount+1UL; perf[2]=2;
    for (ULONG i=0;i<16;++i) { perf[4+i*3]=0xFFFFFFFF; }
    for (ULONG i=0;i<oppCount;++i)
    {
        perf[6+i*3]=soc->Opps[i].GxVote;
        perf[8+i*3]=soc->Opps[i].FreqHz/1000UL;
    }
    perf[53]=0x00400202; perf[54]=200000;
    st=GmuHfiExchange(S,Params,perf,RTL_NUMBER_OF(perf),4,1,0x710,T,&T->Messages[0]);
    T->Messages[0].Status=st; GmuHfiQueues(S,T,2);
    if (!NT_SUCCESS(st)) { return st; }
    // 160 dwords: counts/masks, CNOC addresses[6]/data[2][6], DDR addresses[8]/data[16][8].
    ULONG bw[160]={}; bw[1]=1; bw[2]=1; bw[3]=3; bw[4]=1; bw[5]=7;
    bw[6]=0x5006C; bw[12]=0x40000000; bw[18]=0x60000001;
    bw[24]=0x50004; bw[25]=0x50000; bw[26]=0x50088;
    bw[32]=0x40000000; bw[33]=0x40000000; bw[34]=0x40000000;
    st=GmuHfiExchange(S,Params,bw,RTL_NUMBER_OF(bw),3,2,0x720,T,&T->Messages[1]);
    T->Messages[1].Status=st; GmuHfiQueues(S,T,3);
    if (!NT_SUCCESS(st) || !StartFirmware) { return st; }
    ULONG coreStart[2]={}; // header, handle=0; header 0x0030020E, padded to four DWORDs
    st=GmuHfiExchange(S,Params,coreStart,RTL_NUMBER_OF(coreStart),14,3,0x740,T,&T->Messages[2]);
    T->Messages[2].Status=st; GmuHfiQueues(S,T,4);
    if (!NT_SUCCESS(st)) { return st; }
    ULONG start[1]={}; // header only: 0x0040010A, padded to four DWORDs
    st=GmuHfiExchange(S,Params,start,RTL_NUMBER_OF(start),10,4,0x750,T,&T->Messages[3]);
    T->Messages[3].Status=st; GmuHfiQueues(S,T,5);
    if (!NT_SUCCESS(st) || !VoteGx) { return st; }
    st=GmuHfiExtra(S,Params,T,4); if (!NT_SUCCESS(st)) { return st; }
    const ULONG initBwVote=(oppCount>=1UL) ? soc->Opps[0].BwVote : 0UL;
    ULONG vote[4]={0,1,1,initBwVote}; // ack_type=1, GX level 1 (lowest active OPP) for bring-up
    st=GmuHfiExchange(S,Params,vote,RTL_NUMBER_OF(vote),30,5,0x760,T,&T->Messages[4]);
    T->Messages[4].Status=st; GmuHfiQueues(S,T,6);
    if (NT_SUCCESS(st)) { S->PerfLevel=1; S->HfiSeq=7; }
    return st;
}

static inline ULONG GmuMaxGxPerfLevelFn(VOID)
{
    const ULONG n=EpiDefaultSocProfile()->OppCount;
    return (n>=1UL && n<=EPI_SOC_MAX_OPPS) ? n : 1UL;
}
#define GmuMaxGxPerfLevel (GmuMaxGxPerfLevelFn())

// Lightweight runtime GX OPP switch (GX_BW_PERF_VOTE id=30) with no registry writes.
// Caller must invoke only when the CP ring is idle. Non-fatal on failure: caller keeps current clock.
static NTSTATUS GmuHfiSetGxLevel(GMU_TEST* S, ULONG Level)
{
    const EPI_SOC_PROFILE* soc=EpiDefaultSocProfile();
    if (S==NULL || Level<1 || Level>GmuMaxGxPerfLevel) { return STATUS_INVALID_PARAMETER; }
    if (S->PerfFailed) { return STATUS_DEVICE_NOT_READY; }
    if (S->PerfLevel==Level) { return STATUS_SUCCESS; }
    GMU_REGION* hfi=GmuFind(S,EPI_GMU_HFI_IOVA,EPI_GMU_HFI_SIZE);
    if (hfi==NULL || hfi->Va==NULL || !hfi->Mapped) { return STATUS_INVALID_DEVICE_STATE; }

    ULONG seq=S->HfiSeq;
    if (seq==0 || seq==6 || seq>0xFFF) { seq=7; }
    ULONG nextSeq=(seq+1)&0xFFF;
    if (nextSeq==0 || nextSeq==6) { nextSeq=7; }
    S->HfiSeq=nextSeq;

    const ULONG mask=0x3FF;
    const ULONG bwVote=(Level<=soc->OppCount) ? soc->Opps[Level-1UL].BwVote : 0UL;
    const ULONG words[4]={(seq<<20)|(4UL<<8)|30UL, 1UL, Level, bwVote};
    volatile ULONG* cmd=GmuHfiHeader(S,0);
    const ULONG read=cmd[10], write=cmd[11];
    if (cmd[3]!=0x400 || read>mask || write>mask || ((read|write)&3)!=0 ||
        cmd[1]!=EPI_GMU_HFI_IOVA+0x1000) { ++S->PerfFails; S->PerfFailed=TRUE; return STATUS_IO_DEVICE_ERROR; }
    KeMemoryBarrier();
    if (((read-write-1)&mask)<4) { ++S->PerfFails; return STATUS_DEVICE_BUSY; }
    volatile ULONG* dst=GmuHfiData(S,0);
    for (ULONG i=0;i<4;++i) { dst[(write+i)&mask]=words[i]; }
    KeMemoryBarrier();
    cmd[11]=(write+4)&mask;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG(GmuReg(S,R_HOST2GMU_INTR_SET),1);

    BOOLEAN notified=FALSE;
    for (ULONG tick=0;tick<2000;++tick) // up to 20 ms (2000 x 10 us)
    {
        if (READ_REGISTER_ULONG(GmuReg(S,R_GMU2HOST_INTR_INFO))&1)
        {
            WRITE_REGISTER_ULONG(GmuReg(S,R_GMU2HOST_INTR_CLR),1);
            notified=TRUE;
        }
        volatile ULONG* rsp=GmuHfiHeader(S,1);
        const ULONG r=rsp[10], w=rsp[11];
        if (rsp[3]!=0x400 || r>mask || w>mask || ((r|w)&3)!=0 ||
            rsp[1]!=EPI_GMU_HFI_IOVA+0x2000) { ++S->PerfFails; S->PerfFailed=TRUE; return STATUS_IO_DEVICE_ERROR; }
        KeMemoryBarrier();
        if (notified && r!=w)
        {
            volatile ULONG* src=GmuHfiData(S,1);
            const ULONG header=src[r], n=(header>>8)&0xFF, occupied=(w-r)&mask;
            const ULONG advance=(n+3)&~3UL;
            if (n==0 || n>19 || advance>occupied) { ++S->PerfFails; S->PerfFailed=TRUE; return STATUS_IO_DEVICE_ERROR; }
            ULONG packet[19]={};
            for (ULONG i=0;i<n;++i) { packet[i]=src[(r+i)&mask]; }
            KeMemoryBarrier(); rsp[10]=(r+advance)&mask; KeMemoryBarrier();
            if ((header&0xFF)!=100 && n>=3 && ((packet[1]>>20)&0xFFF)==seq)
            {
                if (packet[1]==words[0] && packet[2]==0)
                {
                    S->PerfLevel=Level;
                    ++S->PerfSwitches;
                    return STATUS_SUCCESS;
                }
                ++S->PerfFails; S->PerfFailed=TRUE;
                return STATUS_IO_DEVICE_ERROR;
            }
        }
        else if (r==w) { rsp[8]=1; KeMemoryBarrier(); }
        KeStallExecutionProcessor(10);
    }
    ++S->PerfFails; S->PerfFailed=TRUE;
    return STATUS_IO_TIMEOUT;
}
