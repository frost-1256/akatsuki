// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// KeQueryInterruptTime counts 100 ns ticks. Session waits take milliseconds.
static const ULONGLONG GmuTicksPerMs = 10000ULL;
static const ULONGLONG GmuSessionLimitTicks = 11 * 60 * 1000 * GmuTicksPerMs;
static const ULONGLONG GmuHeartbeatTicks = 100 * GmuTicksPerMs;
static const ULONGLONG GmuDiagIntervalTicks = 1000 * GmuTicksPerMs;
static const ULONGLONG GmuDiagQuietTicks = 250 * GmuTicksPerMs;
static const ULONGLONG GmuDiagMaxTicks = 30000 * GmuTicksPerMs;
static const ULONG GmuFencePollMs = 10UL;
static const ULONG GmuIdleWaitMs = 100UL;
static const ULONG GmuSerialRetryMs = 1UL;

static const ULONGLONG GmuPerfIdleTicks = 1500 * GmuTicksPerMs;

static ULONG GmuClampPerfTarget(ULONG Val)
{
    if (Val<=1) { return 1; }
    return Val>GmuMaxGxPerfLevel ? GmuMaxGxPerfLevel : Val;
}

// Called exclusively beyond the successful SMMU detach boundary: ends the wait of the WDDM worker, whose request holds the
// page table root (and page) of the job. At most one completion; Close ends a request that was never taken.
static VOID GmuW2bDetached(GMU_TEST* S)
{
    if (S->W2Pending) { S->W2Pending=FALSE; EpiW2bComplete(&S->W2Job); }
    EpiW2bClose();
}

static VOID GmuPerfDiag(GMU_TEST* S, HANDLE Diag)
{
    EpiSetDword(Diag,L"GpuPerfLevel",S->PerfLevel);
    EpiSetDword(Diag,L"GpuPerfTarget",S->PerfTarget);
    EpiSetDword(Diag,L"GpuPerfSwitches",S->PerfSwitches);
    EpiSetDword(Diag,L"GpuPerfFails",S->PerfFails);
    EpiSetDword(Diag,L"GpuPerfFirstStatus",static_cast<ULONG>(S->PerfFirstStatus)); // 0: no switch has failed
    EpiSetDword(Diag,L"GpuPerfFailLevel",S->PerfFailLevel);
    EpiSetDword(Diag,L"GpuW2Jobs",S->W2Jobs);
    EpiSetDword(Diag,L"GpuW2MaxUs",S->W2MaxUs);
    EpiSetDword(Diag,L"GpuW2AvgUs",S->W2Jobs!=0 ? static_cast<ULONG>(S->W2SumUs/S->W2Jobs) : 0);
}

// Whether the outcome of one job goes to the registry before its worker is released.
static BOOLEAN GmuLogJob(const GMU_TEST* S,NTSTATUS Status) { return S->JobLog || !NT_SUCCESS(Status); }

// The periodic registry writes can block behind a hive flush of another process, so they wait for a pause between
// jobs, but not for longer than GmuDiagMaxTicks.
static BOOLEAN GmuDiagDue(const GMU_TEST* S,ULONGLONG Now,ULONGLONG LastDiag,ULONGLONG LastWork)
{
    const ULONGLONG age=Now-LastDiag;
    return age>=GmuDiagIntervalTicks && (S->JobLog || Now-LastWork>=GmuDiagQuietTicks || age>=GmuDiagMaxTicks);
}

// One W-2b job (TLB flush after a page table change, or the write test of a new root). VidMm asks for one with every
// unmapped GPU VA range. A logged job flushes the SYSTEM hive to disk five times (the breadcrumb and four snapshots)
// while all submissions of all processes wait, so only the first one and failures are logged unless JobLog is set.
static NTSTATUS GmuW2Job(GMU_P2_CTX* X,HANDLE Params,HANDLE Diag)
{
    GMU_TEST* s=X->S;
    const ULONGLONG begin=GmuW3Now();
    const BOOLEAN log=s->JobLog || !s->W2Logged;
    NTSTATUS st=log ? GmuG2Guard(s,Params,X->Cc,X->T,&X->G->Cp,0x2400) :
        (GmuG2Live(s,X->Cc,X->T,&X->G->Cp) ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE);
    const BOOLEAN run=NT_SUCCESS(st);
    if (run) { st=GmuW2Run(X,&s->W2Job,log ? Diag : NULL,&s->W2Fault,&s->W2Cp); }
    s->W2Job.Status=st;
    if (log || !NT_SUCCESS(st)) { EpiSetValue(Diag,L"GpuWddmMmu",REG_BINARY,&s->W2Job,sizeof(s->W2Job)); }
    if (!log && !NT_SUCCESS(st))
    {
        if (run)
        {
            EpiSetValue(Diag,L"GpuWddmMmuFault",REG_BINARY,&s->W2Fault,sizeof(s->W2Fault));
            EpiSetValue(Diag,L"GpuWddmMmuCp",REG_BINARY,&s->W2Cp,sizeof(s->W2Cp));
        }
        (void)GmuStep(Params,0x2400);
    }
    if (log && NT_SUCCESS(st)) { s->W2Logged=TRUE; }
    const ULONG us=static_cast<ULONG>((GmuW3Now()-begin)/10);
    ++s->W2Jobs; s->W2SumUs+=us;
    if (us>s->W2MaxUs) { s->W2MaxUs=us; }
    return st;
}

// A failed switch is not fatal by itself: GX keeps running at some level. Every job checks that GX is live before it
// writes the doorbell. The first failure is kept for the diagnostics.
static VOID GmuPerfSet(GMU_TEST* S,ULONG Level)
{
    const NTSTATUS st=GmuHfiSetGxLevel(S,Level);
    if (!NT_SUCCESS(st) && NT_SUCCESS(S->PerfFirstStatus)) { S->PerfFirstStatus=st; S->PerfFailLevel=Level; }
}

static BOOLEAN GmuPerfIdle(const GMU_TEST* S,ULONGLONG Now,ULONGLONG LastWork)
{
    return !S->PerfFailed && S->PerfLevel>1 && (S->PerfTarget<=1 || Now-LastWork>=GmuPerfIdleTicks);
}

static VOID GmuPerfBoost(GMU_TEST* S, ULONGLONG* LastWorkTicks)
{
    *LastWorkTicks=KeQueryInterruptTime();
    if (!S->PerfFailed && S->PerfTarget>1 && S->PerfLevel!=S->PerfTarget)
    {
        GmuPerfSet(S,S->PerfTarget);
    }
}

// A request that needs an idle ring and has not been taken. Its wake is already used up (the owner event is an
// auto-reset event), so the owner must not go back to a long wait while this is TRUE. A request published after this
// check signals the event again.
static BOOLEAN GmuSerialWaiting(const GMU_TEST* S,BOOLEAN W2b,BOOLEAN PresentPending)
{
    return PresentPending || (S->W5.Enabled && EpiW5Waiting()) || (S->W3c.Ops && EpiW3cWaiting()) ||
        (S->W4a.Enabled && EpiW4aWaiting()) || (W2b && EpiW2bWaiting());
}

static NTSTATUS GmuPublishSessionHandover(HANDLE Params)
{
    NTSTATUS st=GmuStep(Params,0x2246); // still EpiGpuProbeStep before first handover
    if (!NT_SUCCESS(st)) { return st; }
    EpiGpuSessionHandover();
    st=GmuStep(Params,0x2247); // signal returned
    g_GmuStepName=L"GpuSessionStep";
    const NTSTATUS session=GmuStep(Params,0x2248); // first session breadcrumb
    return NT_SUCCESS(st) ? session : st;
}
static NTSTATUS GmuRunSession(GMU_TEST* S,HANDLE Params,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_P1_TRACE* G,
                         GMU_H1_WORK* W,HANDLE Diag,const GMU_B1_TRACE* B,GMU_P2_TRACE* Q=NULL)
{
    GMU_G2_TRACE* C=&G->Cp;
    G->State=0; G->BChecks=B!=NULL ? B->Checks : 0xFFFFFFFF; G->BReason=B!=NULL ? B->Cp.Reason : 0xFFFFFFFF;
    W->B1Base[0]=W->Heap.AllocCount; W->B1Base[1]=W->Heap.FreeCount;
    W->B1Base[2]=W->Heap.FailCount; W->B1Base[3]=W->Heap.ReuseCount;
    W->Completed=0xFFFFFFFF; W->Submitted=0;
    W->W2Extra=0;
    NTSTATUS st=GmuG2Guard(S,Params,Cc,T,C,0x2200); if (!NT_SUCCESS(st)) { G->SessionReason=C->Reason; return st; }
    if (!EpiGpuSessionActive()) { C->Reason=5; G->SessionReason=5; return STATUS_INVALID_DEVICE_STATE; }
    if (!GmuP1CanFollow(B)) { C->Reason=8; G->SessionReason=8; return STATUS_INVALID_DEVICE_STATE; }
    GMU_REGION* ring=GmuFind(S,GmuG1Iova[1],GmuG1Size[1]);
    GMU_REGION* heap=GmuFind(S,0x70100000,0x40000);
    GMU_REGION* shadow=GmuFind(S,GmuG1Iova[2],GmuG1Size[2]);
    if (heap==NULL || heap->External || heap->Va==NULL || !heap->Mapped || heap->Size!=0x40000 ||
        heap->Flags!=(EPI_SMMU_READ|EPI_SMMU_WRITE) || S->Smmu==NULL || ring==NULL || shadow==NULL || ring->Va==NULL || shadow->Va==NULL ||
        !ring->Mapped || !shadow->Mapped || ring->Flags!=GmuG1Flags[1] || shadow->Flags!=GmuG1Flags[2] ||
        ring->Iova!=0x70010000 || ring->Size<0x8000 || shadow->Iova!=0x70020000)
    { C->Reason=12; G->SessionReason=12; return STATUS_INVALID_DEVICE_STATE; }
    volatile ULONG* rptr=static_cast<volatile ULONG*>(shadow->Va);
    volatile ULONG* words=static_cast<volatile ULONG*>(ring->Va);
    volatile ULONG* hw=static_cast<volatile ULONG*>(heap->Va);
    PVOID maps[3]={}; const ULONG offsets[]={0,0x2000,0x23000};
    for (ULONG i=0;i<3;++i)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart=EPI_GMU_GPU_BASE+offsets[i];
        maps[i]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READWRITE|PAGE_NOCACHE);
        if (maps[i]==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; C->Reason=GX_REG_MAP_FAILED; break; }
    }
    volatile ULONG* cp=static_cast<volatile ULONG*>(maps[1]);
    volatile ULONG* gpu=static_cast<volatile ULONG*>(maps[0]);
    volatile ULONG* ccu=static_cast<volatile ULONG*>(maps[2])+0x207;
    BOOLEAN prepared=FALSE;
    if (NT_SUCCESS(st))
    {
        st=GmuG2Guard(S,Params,Cc,T,C,0x2201);
        if (NT_SUCCESS(st))
        {
            G->MaskBefore=READ_REGISTER_ULONG(gpu+0x38);
            KeMemoryBarrier(); C->ShadowBefore=*rptr; C->WptrBefore=READ_REGISTER_ULONG(cp+7); C->Rptr=READ_REGISTER_ULONG(cp+6);
            C->ShadowAfter=C->ShadowBefore; C->WptrAfter=C->WptrBefore;
            G->CcuBefore=READ_REGISTER_ULONG(ccu);
            BOOLEAN ok=G->MaskBefore==0 && C->ShadowBefore==1363 && C->WptrBefore==1363 && C->Rptr==1363 &&
                READ_REGISTER_ULONG(cp+2)==0x20B && G->CcuBefore==0x10000000 &&
                W->Heap.LiveBytes==1024 && W->Heap.RetirePending==0 && W->Heap.FailCount==0;
            for (ULONG object=1;object<6 && ok;++object) for (ULONG i=0;i<((GmuH1Size[object]+63)&~63UL)/4;++i)
                if (hw[GmuH1Offsets[object]/4+i]!=GmuH1StaticWord(object,i)) { ok=FALSE; break; }
            if (!ok) { C->Reason=12; st=STATUS_INVALID_DEVICE_STATE; }
        }
    }
    if (NT_SUCCESS(st))
    {
        st=GmuG2Guard(S,Params,Cc,T,C,0x2202);
        if (NT_SUCCESS(st))
        {
            G->SessOffset=EpiGpuHeapAlloc(&W->Heap,64,64);
            if (G->SessOffset==0xFFFFFFFF) { C->Reason=19; st=STATUS_INSUFFICIENT_RESOURCES; }
            else if (G->SessOffset!=0x400) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
            else
            {
                for (ULONG i=0;i<16;++i) { hw[0x400/4+i]=i==0 ? 0xFFFFFFFF : 0; }
                KeMemoryBarrier();
                for (ULONG i=0;i<16;++i) if (hw[0x400/4+i]!=(i==0 ? 0xFFFFFFFFUL : 0UL)) { C->Reason=13; st=STATUS_IO_DEVICE_ERROR; }
            }
        }
    }
    if (NT_SUCCESS(st))
    {
        st=GmuG2Guard(S,Params,Cc,T,C,0x2203);
        if (NT_SUCCESS(st))
        {
            G->CpProtectBefore=READ_REGISTER_ULONG(cp+0x24);
            ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
            G->FsrBefore=NT_SUCCESS(EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn)) ? fsr : 0xFFFFFFFF;
            G->GlobalStatus[0]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalBefore);
            prepared=TRUE; G->Prepared=1; G->Checks|=1;
        }
    }
    ULONGLONG bootTtbr=0;
    const BOOLEAN w2b=NT_SUCCESS(EpiSmmuQueryWddm(S->Smmu,&bootTtbr));
    if (prepared)
    {
        st=GmuG2Guard(S,Params,Cc,T,C,0x2204);
        if (NT_SUCCESS(st))
        {
            // W-2b keeps writing EpiGpuProbeStep through self-test and mailbox
            // setup. Change keys only AFTER the actual handover is signalled.
            g_GmuP1Handover=KeQueryInterruptTime(); G->State=1;
            EpiSetDword(Diag,L"GpuSessionState",1);
            GmuP1Diag(Diag,G);
            if (!w2b) { st=GmuPublishSessionHandover(Params); }
            if (NT_SUCCESS(st)) { st=GmuG2Guard(S,Params,Cc,T,C,0x2210); }
        }
        // P-2: FB region check, then the self-test; the mailbox opens only if the self-test matched exactly.
        GMU_P2_CTX px={S,Cc,T,G,Q,W,cp,gpu,rptr,hw,words};
        BOOLEAN p2Open=FALSE;
        if (NT_SUCCESS(st) && Q!=NULL)
        {
            GMU_REGION* fb=GmuFind(S,GMU_P2_FB_IOVA,GMU_P2_FB_SIZE);
            const BOOLEAN fbOk=fb!=NULL && fb->External && fb->Mapped && fb->Size==GMU_P2_FB_SIZE && fb->Pa.QuadPart==0xE1000000 &&
                fb->Flags==(EPI_SMMU_READ|EPI_SMMU_WRITE) && fb->Iova==GMU_P2_FB_IOVA;
            Q->FbIova=fb!=NULL ? static_cast<ULONG>(fb->Iova) : 0; Q->FbSize=fb!=NULL ? static_cast<ULONG>(fb->Size) : 0;
            Q->FbPaLow=fb!=NULL ? static_cast<ULONG>(fb->Pa.QuadPart) : 0; Q->FbMapped=fb!=NULL && fb->Mapped ? 1 : 0;
            if (!fbOk) { Q->FailReason=12; EpiP2Disable(); }
            else
            {
                st=GmuStep(Params,0x2240); // self-test entry
                if (NT_SUCCESS(st)) { st=GmuP2SelfTest(&px,Params); }
                GmuCleanupStep(Params,0x2241,&st,&C->Reason); // self-test returned, including cleanup
                if (NT_SUCCESS(st))
                {
                    if (Q->Checks&2)
                    {
                        st=GmuStep(Params,0x2242);
                        if (NT_SUCCESS(st))
                        {
                            EpiP2MailboxOpen(); p2Open=TRUE; Q->State=1;
                            st=GmuStep(Params,0x2243);
                        }
                    }
                    else { Q->FailReason=21; EpiP2Disable(); }
                }
                else { Q->FailReason=C->Reason; Q->FailStatus=static_cast<ULONG>(st); EpiGpuSessionSetCause(4); }
            }
        }
        ULONGLONG lastDiag=KeQueryInterruptTime();
        if (w2b)
        {
            if (NT_SUCCESS(st) && p2Open)
            {
                st=GmuStep(Params,0x2244);
                if (NT_SUCCESS(st)) { EpiW2bOpen(); st=GmuStep(Params,0x2245); }
                // WDDM may now create its worker: self-test has restored the
                // screen and its root/data requests have a live receiver.
                if (NT_SUCCESS(st) && S->W3!=NULL)
                {
                    GMU_REGION* fence=GmuFind(S,GmuW3FenceIova,PAGE_SIZE);
                    if (fence==NULL || fence->Va==NULL || !fence->Mapped || fence->External ||
                        *static_cast<volatile ULONG*>(fence->Va)!=0)
                    { st=STATUS_INVALID_DEVICE_STATE; }
                    else
                    {
                        st=GmuStep(Params,0x2500);
                        if (NT_SUCCESS(st))
                        {
                            EpiW3Open(); S->W3->State=1;
                            if (S->W3c.Ops) { EpiW3cOpen(S->W3c.Ops); GmuW3cDiag(S,Diag); }
                            if (S->W4a.Enabled) { EpiW4aOpen(S->W4a.VidMemSize); S->W4a.Trace.State=1; GmuW4aDiag(S,Diag); }
                            if (S->W5.Enabled) { EpiW5Open(); S->W5.Trace.State=1; GmuW5Diag(S,Diag); }
                            S->W3->FencePaLow=static_cast<ULONG>(fence->Pa.QuadPart);
                            S->W3->FencePaHigh=static_cast<ULONG>(static_cast<ULONGLONG>(fence->Pa.QuadPart)>>32);
                            GmuW3Diag(Diag,S->W3,TRUE);
                        }
                    }
                }
                if (NT_SUCCESS(st)) { st=GmuPublishSessionHandover(Params); }
            }
            else
            {
                if (NT_SUCCESS(st)) { C->Reason=21; st=STATUS_IO_DEVICE_ERROR; }
                EpiGpuSessionSetCause(4); // no handover on a disabled/missing P-2 mailbox
            }
        }
        BOOLEAN presentPending=FALSE;
        ULONGLONG nextBeat=KeQueryInterruptTime();
#ifndef EPI_GMU_HOST_TEST
        const BOOLEAN persistent=g_EpiWddmPersistent;
#else
        const BOOLEAN persistent=FALSE;
#endif
        const ULONG maxBeats=persistent ? 0xFF0000UL : GmuP1MaxBeats;
        const ULONGLONG hbTicks=persistent ? (1000ULL*GmuTicksPerMs) : GmuHeartbeatTicks;
        // Persistent WDDM sessions dynamically boost GX to EpiGpuPerfLevel (default 3 = 550 MHz) when active
        // and step back to 1 (315 MHz) after GmuPerfIdleTicks of idle time.
        // Device Parameters\EpiGpuJobLog = 1 logs every job as before v195.
        S->JobLog=!persistent || EpiQueryDword(Params,L"EpiGpuJobLog",0)!=0;
#ifndef EPI_GMU_HOST_TEST
        // Submissions of all processes pass through this thread; at the default priority 8 it competes with everything
        // that starts at sign-in.
        const ULONG priority=persistent ? EpiGpuThreadPriority(EpiQueryDword(Params,L"EpiGpuThreadBoost",1)) : 0;
        const KPRIORITY oldPriority=priority!=0 ? KeSetPriorityThread(KeGetCurrentThread(),static_cast<KPRIORITY>(priority)) : 0;
#endif
        if (persistent)
        {
            S->PerfTarget=GmuClampPerfTarget(EpiQueryDword(Params,L"EpiGpuPerfLevel",GmuMaxGxPerfLevel));
            GmuPerfDiag(S,Diag);
        }
        else if (S->PerfTarget==0)
        {
            S->PerfTarget=1;
        }
        ULONGLONG lastWorkTicks=KeQueryInterruptTime();
        while (NT_SUCCESS(st))
        {
            if (G->BeatsSubmitted>=maxBeats || (!persistent && KeQueryInterruptTime()-g_GmuP1Handover>=GmuSessionLimitTicks)) { EpiGpuSessionSetCause(3); break; }
            // A pending IRQ fence has a 100 ms deadline. Timer wakes only
            // service the watchdog; the ISR/DPC wakes the actual worker.
            const ULONG waitMs=GmuSerialWaiting(S,w2b,presentPending) ? GmuSerialRetryMs :
                ((S->W3Irq.Pending || (S->W3b2 && S->Pipe.T.RingUsed)) ? GmuFencePollMs : GmuIdleWaitMs);
            BOOLEAN pipeBusy=FALSE;
            const ULONG woke=p2Open ? EpiGpuSessionWaitRequest(waitMs) : (EpiGpuSessionWait(waitMs) ? 1UL : 0UL);
            if (woke==2) { presentPending=TRUE; }
            if (woke==1) { GmuStep(Params,0x2220); break; }
            if (S->W3b0)
            {
                EPI_GPU_IRQ_TRACE* irq=&S->Irq;
                EpiGpuIrqSnapshot(irq);
                if (irq->StormTrips) { st=STATUS_IO_DEVICE_ERROR; }
                else if (!irq->TrialIssued)
                {
                    GMU_REGION* fence=GmuFind(S,GmuW3FenceIova,PAGE_SIZE);
                    if (fence==NULL || fence->Va==NULL || !fence->Mapped) { st=STATUS_INVALID_DEVICE_STATE; }
                    else
                    {
                        st=EpiGpuIrqTryArm(gpu,static_cast<volatile ULONG*>(fence->Va),GmuReg(S,0x23B15),GmuW3bLive,&px,irq,px.Cc+0x100C/4,GmuReg(S,0x1F8D0));
                        if (NT_SUCCESS(st)) { st=GmuW3bTrial(&px,static_cast<volatile ULONG*>(fence->Va)); irq->TrialStatus=st; }
                        else if (st==STATUS_DEVICE_NOT_READY && !irq->Armed) { st=STATUS_SUCCESS; }
                    }
                    GmuW3bDiag(S,Diag);
                }
                if (!NT_SUCCESS(st)) { GmuW3bDiag(S,Diag); EpiGpuSessionSetCause(4); break; }
            }
            if (S->W3b1)
            {
                if (!S->Irq.TrialDone) { continue; } // never issue IRQ jobs before arming
                st=S->W3b2 ? GmuW3PipeService(&px) : GmuCheckFenceTimeout(&px);
                if (!NT_SUCCESS(st)) { EpiGpuSessionSetCause(4); break; }
                if (!S->W3b2 && S->W3Irq.Pending) { continue; }
                pipeBusy=S->W3b2 && GmuW3PipeBusy(&px);
                if (pipeBusy && GmuSerialWaiting(S,w2b,presentPending))
                {
                    st=GmuW3PipeDrain(&px,&pipeBusy);
                    if (!NT_SUCCESS(st)) { EpiGpuSessionSetCause(4); break; }
                }
                // A stream of ISR/DPC wakes must not starve the heartbeat.
                if (!pipeBusy && KeQueryInterruptTime()>=nextBeat)
                {
                    const ULONG n=G->BeatsSubmitted;
                    st=GmuSubmitHeartbeat(S,Cc,T,G,W,cp,gpu,rptr,hw,words);
                    nextBeat=KeQueryInterruptTime()+hbTicks;
                    if (!NT_SUCCESS(st))
                    {
                        G->FailBeat=n; G->FailFence=hw[0x400/4]; G->FailRptr=C->Rptr; G->FailWptr=C->WptrAfter;
                        EpiGpuSessionSetCause(4); break;
                    }
                }
            }
            if (S->W3!=NULL && !S->W3b2)
            {
                EPI_W3_JOB job={};
                if (EpiW3Take(&job))
                {
                    GMU_W3_TRACE* z=S->W3; ++z->Jobs;
                    if (woke==3) { ++z->WakeJobs; }
                    st=GmuW3Run(&px,&job,z); job.Status=st; z->Last=job;
                    if (S->W3b1)
                    {
                        if (!NT_SUCCESS(st))
                        {
                            S->W3Job=job; S->W3Irq.Pending=1;
                            EpiGpuSessionSetCause(4); break; // disarm before failure Complete
                        }
                        continue; // posted, not completed; watchdog runs on the next wake
                    }
                    z->SumGpuUs+=job.GpuUs;
                    if (job.GpuUs>z->MaxGpuUs) { z->MaxGpuUs=job.GpuUs; }
                    if (NT_SUCCESS(st)) { ++z->Good; }
                    else { if (z->Failed++==0) { z->FirstBad=job; } z->State=2; }
                    // W-3a lends no WDDM memory to the CP. On failure the CPU
                    // work is complete, so release the worker before teardown.
                    EpiW3Complete(&job);
                    if (!NT_SUCCESS(st))
                    {
                        EpiGpuSessionSetCause(4); GmuW3Diag(Diag,z,TRUE); GmuStep(Params,0x250F); break;
                    }
                }
            }
            if (!pipeBusy && S->W3c.Ops && EpiW3cTake(&S->W3c.Job))
            {
                GmuPerfBoost(S,&lastWorkTicks);
                S->W3c.Pending=TRUE; S->W3c.Issued=FALSE;
                st=GmuW3cRun(&px,&S->W3c.Job); S->W3c.Job.Status=st;
                GmuW3cRecord(S,st); if (GmuLogJob(S,st)) { GmuW3cDiag(S,Diag); }
                // Diagnostic handoff after a drained, verified boot-root restoration.
                // Keep this last request pinned until the normal detach path completes it.
                if (S->W3c.HandoffAfter && NT_SUCCESS(st) && S->W3c.Trace.Stage==3 && S->W3c.Trace.Good==S->W3c.HandoffAfter)
                {
                    EpiGpuSessionSetCause(5);
                    break;
                }
                if (NT_SUCCESS(st) || !S->W3c.Issued)
                { EpiW3cComplete(&S->W3c.Job); S->W3c.Pending=FALSE; }
                // A submitted failure may still reference borrowed pages. The
                // single failure Complete is deferred until SMMU detach.
                if (!NT_SUCCESS(st)) { EpiGpuSessionSetCause(4); break; }
            }
            if (!pipeBusy && S->W4a.Enabled && EpiW4aTake(&S->W4a.Job))
            {
                GmuPerfBoost(S,&lastWorkTicks);
                S->W4a.Pending=TRUE; S->W4a.Issued=FALSE;
                st=GmuW4aRun(&px,&S->W4a.Job); S->W4a.Job.Status=st;
                GmuW4aRecord(S,st); if (GmuLogJob(S,st)) { GmuW4aDiag(S,Diag); }
                if (NT_SUCCESS(st) || !S->W4a.Issued)
                { EpiW4aComplete(&S->W4a.Job); S->W4a.Pending=FALSE; }
                if (!NT_SUCCESS(st)) { EpiGpuSessionSetCause(4); break; }
            }
            if (!pipeBusy && S->W5.Enabled && EpiW5Take(&S->W5.Job))
            {
                GmuPerfBoost(S,&lastWorkTicks);
                S->W5.Pending=TRUE; S->W5.Issued=FALSE;
                st=GmuW5Run(&px,&S->W5.Job); S->W5.Job.Status=st;
                GmuW5Record(S,st); if (GmuLogJob(S,st)) { GmuW5Diag(S,Diag); }
                if (NT_SUCCESS(st) || !S->W5.Issued)
                { EpiW5Complete(&S->W5.Job); S->W5.Pending=FALSE; }
                if (!NT_SUCCESS(st)) { EpiGpuSessionSetCause(4); break; }
            }
            if (!pipeBusy && w2b && EpiW2bTake(&S->W2Job))
            {
                // Page table work comes in bursts between the frames of a resize: do not lower the clock in between.
                // It does not raise the clock either.
                lastWorkTicks=KeQueryInterruptTime();
                S->W2Pending=TRUE;
                st=GmuW2Job(&px,Params,Diag);
                if (NT_SUCCESS(st)) { EpiW2bComplete(&S->W2Job); S->W2Pending=FALSE; }
                else { EpiGpuSessionSetCause(4); break; } // job stays pinned until detach
            }
            if (!pipeBusy && presentPending)
            {
                presentPending=FALSE;
                EPI_P2_VIEW view={};
                while (NT_SUCCESS(st) && Q!=NULL && EpiP2Take(&view))
                {
                    GmuPerfBoost(S,&lastWorkTicks);
                    ULONG chunks=0,inFlight=0; ++Q->Requests;
                    GmuStep(Params,0x2310);
                    const NTSTATUS ps=GmuPresentDirtyRects(&px,view.Handle,view.Src,view.SrcPitch,view.NumRects,view.Rects,&chunks,&inFlight);
                    EpiP2Complete(view.Handle,ps,chunks,inFlight,NT_SUCCESS(ps) ? 0 : C->Reason);
                    if (!NT_SUCCESS(ps))
                    {
                        GmuStep(Params,0x2320);
                        ++Q->FailRequests; Q->FailReason=C->Reason; Q->FailStatus=static_cast<ULONG>(ps);
                        st=ps; EpiGpuSessionSetCause(4);
                    }
                }
            }
            if (!S->W3b1 && NT_SUCCESS(st) && ((S->W3==NULL && woke==0) ||
                (S->W3!=NULL && (woke==0 || KeQueryInterruptTime()>=nextBeat))))
            {
                const ULONG n=G->BeatsSubmitted;
                st=GmuSubmitHeartbeat(S,Cc,T,G,W,cp,gpu,rptr,hw,words);
                nextBeat=KeQueryInterruptTime()+hbTicks; // keep heartbeats during a stream of wakeups
                if (!NT_SUCCESS(st))
                {
                    G->FailBeat=n; G->FailFence=hw[0x400/4]; G->FailRptr=C->Rptr; G->FailWptr=C->WptrAfter;
                    EpiGpuSessionSetCause(4);
                }
            }
            if (S->W3b2 && NT_SUCCESS(st))
            {
                // Legacy users above finish at idle. Start a fresh accounting
                // window there; otherwise retain every unconsumed ring word.
                if (!pipeBusy) { S->Pipe.Initialized=FALSE; }
                st=GmuW3PipeSubmit(&px);
                if (!NT_SUCCESS(st)) { EpiGpuSessionSetCause(4); break; }
            }
            const BOOLEAN ringBusy=(S->W3b2 && GmuW3PipeBusy(&px)) || (!S->W3b2 && S->W3Irq.Pending);
            if (NT_SUCCESS(st) && !ringBusy && GmuPerfIdle(S,KeQueryInterruptTime(),lastWorkTicks)) { GmuPerfSet(S,1); }
            if (NT_SUCCESS(st) && GmuDiagDue(S,KeQueryInterruptTime(),lastDiag,lastWorkTicks))
            {
                lastDiag=KeQueryInterruptTime(); GmuP1Diag(Diag,G);
                if (persistent)
                {
                    S->PerfTarget=GmuClampPerfTarget(EpiQueryDword(Params,L"EpiGpuPerfLevel",GmuMaxGxPerfLevel));
                    if (!ringBusy && !S->PerfFailed && S->PerfLevel>S->PerfTarget)
                    { GmuPerfSet(S,S->PerfTarget); }
                }
                GmuPerfDiag(S,Diag);
                if (Q!=NULL) { GmuP2Refresh(Q); EpiSetValue(Diag,L"GpuPresent",REG_BINARY,Q,sizeof(*Q)); }
                GmuW3Diag(Diag,S->W3); GmuW3bDiag(S,Diag); GmuW3cDiag(S,Diag); GmuW4aDiag(S,Diag); GmuW5Diag(S,Diag);
            }
        }
#ifndef EPI_GMU_HOST_TEST
        if (priority!=0) { KeSetPriorityThread(KeGetCurrentThread(),oldPriority); }
#endif
        // A worker released by Complete can immediately request the next
        // page-table operation. Stop admission before any teardown wakeup.
        if (w2b) { EpiW2bStopAccepting(); }
        if (S->W3c.Ops) { EpiW3cStopAccepting(); }
        if (S->W4a.Enabled) { EpiW4aStopAccepting(); }
        if (S->W5.Enabled) { EpiW5StopAccepting(); }
        // Stop wakes bypass normal fence service. Drain issued work while IRQs and
        // the GX vote are still live. No new packets can be posted by this owner.
        if (NT_SUCCESS(st) && EpiGpuSessionCause()==2 && S->W3b1 && S->Irq.TrialDone)
        {
            const ULONGLONG begin=GmuW3Now();
            while (S->W3b2 ? GmuW3PipeBusy(&px) : S->W3Irq.Pending!=0)
            {
                st=S->W3b2 ? GmuW3PipeService(&px) : GmuCheckFenceTimeout(&px);
                if (!NT_SUCCESS(st)) { break; }
                if (!(S->W3b2 ? GmuW3PipeBusy(&px) : S->W3Irq.Pending!=0)) { break; }
                if (GmuW3Now()-begin>=1000000) { st=STATUS_IO_TIMEOUT; break; }
                KeStallExecutionProcessor(GmuW3DrainStepUs);
            }
        }
        const BOOLEAN teardownBusy=(S->W3b2 && GmuW3PipeBusy(&px)) || (!S->W3b2 && S->W3Irq.Pending);
        if (NT_SUCCESS(st) && !teardownBusy && !S->PerfFailed && S->PerfLevel>1) { GmuPerfSet(S,1); }
        GmuPerfDiag(S,Diag);
        if (S->W3b0)
        {
            const NTSTATUS disarm=EpiGpuIrqDisarm(&S->Irq);
            if (!NT_SUCCESS(disarm))
            {
                // Only an ISR that may still use the mappings keeps everything. Otherwise the teardown goes on: it is what
                // releases the jobs whose pages the GPU has borrowed.
                if (S->Irq.KeepCx) { S->IrqKeep=TRUE; }
                if (NT_SUCCESS(st)) { st=disarm; }
            }
            GmuW3bDiag(S,Diag);
        }
        if (S->W3b2 && S->Pipe.FailureValid && !NT_SUCCESS(st))
        {
            S->W3Job.Status=st; S->W3->Last=S->W3Job;
            if (S->W3->Failed++==0) { S->W3->FirstBad=S->W3Job; }
            if (!S->IrqKeep) { EpiW3Complete(&S->W3Job); } // one failure drains the whole DXGK queue
            GmuW3Diag(Diag,S->W3,TRUE);
        }
        if (!S->W3b2 && S->W3b1 && S->W3Irq.Pending && !NT_SUCCESS(st))
        {
            S->W3Job.Status=st; S->W3->Last=S->W3Job;
            if (S->W3->Failed++==0) { S->W3->FirstBad=S->W3Job; }
            // No IRQ can race the CPU fallback after synchronized disarm.
            // A failed disarm retains the session; defer cancellation to Close
            // at the existing safe detach boundary instead.
            if (!S->IrqKeep) { EpiW3Complete(&S->W3Job); }
            GmuW3Diag(Diag,S->W3,TRUE);
        }
        if (p2Open) { EpiP2MailboxClose(); } // a request still waiting is cancelled; nothing is left behind
        if (S->W3!=NULL) { S->W3->State=2; GmuW3Diag(Diag,S->W3); }
        GmuStep(Params,0x2230);
        // Final observation and registers, taken while the vote is still held.
        const ULONG reason=C->Reason;
        if (GmuG2Live(S,Cc,T,C))
        {
            G->CcuAfter=READ_REGISTER_ULONG(ccu);
            G->CpInterrupt=READ_REGISTER_ULONG(cp+0x23); G->CpProtect=READ_REGISTER_ULONG(cp+0x24); G->CpStatus1=READ_REGISTER_ULONG(cp+0x25);
            C->RbbmStatus=READ_REGISTER_ULONG(gpu+0x210); C->IntStatus=READ_REGISTER_ULONG(gpu+0x201);
            G->IbBaseLow=READ_REGISTER_ULONG(cp+0x128); G->IbRemaining=READ_REGISTER_ULONG(cp+0x12A);
            C->Rptr=READ_REGISTER_ULONG(cp+6); C->WptrAfter=READ_REGISTER_ULONG(cp+7);
            KeMemoryBarrier(); C->ShadowAfter=*rptr; G->MaskAfter=READ_REGISTER_ULONG(gpu+0x38);
        }
        C->IntStatus|=EpiGpuIrqFaultMask();
        C->Reason=reason;
        KeMemoryBarrier(); (void)GmuP1Observe(G,W,hw+0x400/4);
        C->Reason=reason;
        G->GlobalStatus[1]=EpiSmmuQueryGlobalFault(S->Smmu,G->GlobalAfter);
        ULONG fsr=0,syn=0; ULONGLONG faultAddr=0;
        const NTSTATUS faultStatus=EpiSmmuQueryFault(S->Smmu,&fsr,&faultAddr,&syn);
        if (NT_SUCCESS(faultStatus)) { C->Fsr=fsr; C->FarLow=static_cast<ULONG>(faultAddr); C->FarHigh=static_cast<ULONG>(faultAddr>>32); C->Fsynr=syn; }
        GmuP1Stats(G,W);
        if (!NT_SUCCESS(st)) { EpiGpuSessionSetCause(4); }
        G->StopCause=EpiGpuSessionCause();
        BOOLEAN faultFree=NT_SUCCESS(faultStatus) && C->Fsr==G->FsrBefore && G->CpProtect==G->CpProtectBefore &&
            !(C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24))) && NT_SUCCESS(G->GlobalStatus[0]) && NT_SUCCESS(G->GlobalStatus[1]);
        for (ULONG i=0;i<4;++i) { if (G->GlobalBefore[i]!=G->GlobalAfter[i]) { faultFree=FALSE; } }
        if (NT_SUCCESS(st))
        {
            if (G->BeatsDone==G->BeatsSubmitted && G->BeatsDone>=1 && G->SlotBad==0 && G->FenceBackwards==0 && G->FailBeat==0xFFFFFFFF &&
                W->Submitted>=1 && W->Completed==W->Submitted-1 && G->LastFence==(0xA6000000UL|((W->Submitted-1)&0xFFFFFF)) &&
                C->Rptr==C->WptrAfter && C->WptrAfter==C->ShadowAfter && G->IbRemaining==0 && G->CcuAfter==0x10000000)
            { G->Checks|=4; }
            if (G->FailCount==0 && G->LiveBytes==1088 && G->RetirePending==0) { G->Checks|=8; }
            if (faultFree) { G->Checks|=32; }
            if (Q!=NULL && (G->Checks&8) && Q->MaxChunksInFlight<=2) { Q->Checks|=8; }
        }
    }
    for (ULONG i=0;i<3;++i)
    {
        if (S->IrqKeep) { S->IrqMaps[i]=maps[i]; }
        else if (maps[i]!=NULL) { MmUnmapIoSpace(maps[i],PAGE_SIZE); }
    }
    if (NT_SUCCESS(st)) { C->Reason=0; G->SessionReason=0; }
    else { G->SessionReason=C->Reason; }
    return st;
}
// Called after the full teardown (before the traces are freed). bit1 needs beats after StartDevice returned,
// bit4 needs a clean stop and a successful teardown.
static VOID GmuFinalizeSession(HANDLE Params,HANDLE Diag,GMU_P1_TRACE* G,ULONG Result,BOOLEAN Keep,GMU_P2_TRACE* Q=NULL)
{
    if (G->Prepared)
    {
        G->StopCause=EpiGpuSessionCause();
        const ULONGLONG stopped=EpiGpuSessionStopTime(),now=KeQueryInterruptTime();
        G->StopLatencyMs=(stopped!=0 && now>=stopped) ? static_cast<ULONG>((now-stopped)/10000) : 0;
        G->TeardownStatus=Result; G->KeepCx=Keep ? 1 : 0;
        if (G->BeatsAfterReturn>=1) { G->Checks|=2; }
        if (((G->StopCause>=1 && G->StopCause<=3) || G->StopCause==5) && G->StopLatencyMs<5000 && Result==EPI_GMU_OK && !Keep) { G->Checks|=16; }
    }
    G->State=2;
    if (Q!=NULL)
    {
        // GpuPresent: bit0/1 from the self-test, bit2 present results, bit3 allocator, bit4/5 as P-1.
        GmuP2Refresh(Q);
        if (Q->Prepared && Q->GpuPresents>=1 && Q->GpuFail==0 && Q->VerifyBad==0 && Q->GpuPresentDisabled==0) { Q->Checks|=4; }
        if (G->Checks&16) { Q->Checks|=16; }
        if (G->Checks&32) { Q->Checks|=32; }
        Q->State=2;
        EpiSetValue(Diag,L"GpuPresent",REG_BINARY,Q,sizeof(*Q));
    }
    GmuStep(Params,0x22FF);
    GmuP1Diag(Diag,G);
    EpiSetDword(Diag,L"GpuSessionState",2);
    g_GmuStepName=L"EpiGpuProbeStep"; g_GmuP1Handover=0;
}
