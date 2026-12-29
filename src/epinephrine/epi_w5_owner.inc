// SPDX-License-Identifier: MIT
// W-5a owner: execute a user-mode PM4 IB1 inside the submitting context's GpuMmu TTBR0
// under hardware CP_SET_PROTECTED_MODE(1), then flush CCU/UCHE and restore + verify the boot root.
// Included by runtime/fences.inc after epi_w4a_owner.inc. PASSIVE_LEVEL, serialized by GMU owner.

#define GMU_W5_TIMEOUT_100NS 18000000ULL // 1800 ms per user IB1 (under 2s WDDM TDR)

static VOID GmuW5Diag(GMU_TEST* S, HANDLE Diag)
{
    if (!S->W5.Enabled) { return; }
    S->W5.Trace.Version = 2;
    S->W5.Trace.Bytes = sizeof(S->W5.Trace);
    EpiSetValue(Diag, L"GpuWddmRender", REG_BINARY, &S->W5.Trace, sizeof(S->W5.Trace));
}

// Build Packet 1: flush boot CCU/UCHE -> switch TTBR0 to process root -> CP_SET_PROTECTED_MODE(1) ->
// CP_INDIRECT_BUFFER(IbVa, IbDwords) -> CP_SET_PROTECTED_MODE(0) -> WFI -> CCU flush -> UCHE flush + stamp 1.
// When UseIrq is TRUE, sets bit 31 on CACHE_FLUSH_TS (0x80000004) so the GPU fires an interrupt on completion.
static VOID GmuW5BuildIb(GMU_W3C_WORK* W, const EPI_W5_JOB* J, BOOLEAN UseIrq)
{
    W->Count = 0;
    // Flush previous boot-context CCU/UCHE before changing TTBR0.
    GmuW3cFlush(W);
    GmuW3cStamp(W, 4, 12, 0);
    GmuW3cIdle(W);
    // Switch CB0 TTBR0 to the process's GpuMmu L1 root (ASID 2) + UCHE invalidate + WFI.
    GmuW3cRoot(W, J->RootPa | (2ULL << 48));
    // Enable hardware register/packet protection for untrusted user IB1.
    GmuW3cPkt(W, 0x5F, 1); // CP_SET_PROTECTED_MODE
    GmuW3cPut(W, 1UL);
    // Execute user PM4 IB1 from process GPU VA.
    GmuW3cPkt(W, 0x3F, 3); // CP_INDIRECT_BUFFER
    GmuW3cPut(W, static_cast<ULONG>(J->IbVa));
    GmuW3cPut(W, static_cast<ULONG>(J->IbVa >> 32));
    GmuW3cPut(W, J->IbDwords);
    // Return RB0 to unprotected kernel privilege.
    GmuW3cPkt(W, 0x5F, 1); // CP_SET_PROTECTED_MODE
    GmuW3cPut(W, 0UL);
    GmuW3cIdle(W);
    // Flush any color/2D/3D writes made by IB1 while still under the process TTBR0, then stamp TTBR1 fence DWORD2=1.
    GmuW3cStamp(W, 0x1D, 12, 0); // PC_CCU_FLUSH_COLOR_TS -> TTBR1 dummy DWORD3
    GmuW3cIdle(W);
    GmuW3cStamp(W, UseIrq ? 0x80000004UL : 4UL, 8, 1); // CACHE_FLUSH_TS -> TTBR1 fence DWORD2 = 1
    GmuW3cIdle(W);
}

// Build Packet 2: restore boot TTBR0 + UCHE invalidate + stamp DWORD2=2 + WFI.
static VOID GmuW5BuildRestore(GMU_W3C_WORK* W, ULONGLONG BootRoot)
{
    W->Count = 0;
    GmuW3cRoot(W, BootRoot);
    GmuW3cStamp(W, 4, 8, 2);
    GmuW3cIdle(W);
}

static NTSTATUS GmuW5Packet(GMU_P2_CTX* X, volatile ULONG* Done, ULONG Expected, BOOLEAN UseIrq)
{
    GMU_W3C_WORK* scratch = &X->S->W3c;
    GMU_W5_WORK* w = &X->S->W5;
    GMU_W5_TRACE* t = &w->Trace;
    if (scratch->Count == 0 || scratch->Count > RTL_NUMBER_OF(scratch->Words)) { return STATUS_INVALID_PARAMETER; }
    if (w->Issued && GmuW3Now() - w->Begin >= GMU_W5_TIMEOUT_100NS) { X->G->Cp.Reason = 16; return STATUS_IO_TIMEOUT; }
    NTSTATUS st = GmuP1Live(X->S, X->Cc, X->T, X->G, X->Cp, X->Gpu, X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    const ULONG pos = GmuW3PipeTail(X);
    const ULONG target = (pos + scratch->Count) % 4096;
    GMU_G2_TRACE* c = &X->G->Cp;
    if (c->Rptr != pos || c->WptrAfter != pos || c->ShadowAfter != pos ||
        READ_REGISTER_ULONG(X->Cp + 0x12A) != 0 || (READ_REGISTER_ULONG(X->Gpu + 0x210) & ~1UL))
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    *Done = 0;
    KeMemoryBarrier();
    for (ULONG i = 0; i < scratch->Count; ++i) { X->Words[(pos + i) % 4096] = scratch->Words[i]; }
    KeMemoryBarrier();
    for (ULONG i = 0; i < scratch->Count; ++i)
    {
        if (X->Words[(pos + i) % 4096] != scratch->Words[i]) { return STATUS_IO_DEVICE_ERROR; }
    }
    const ULONGLONG ahb = KeQueryInterruptTime();
    const ULONGLONG pktBegin = GmuW3Now();
    if (!w->Issued) { w->Begin = pktBegin; w->Issued = TRUE; }
    X->W->W2Extra += scratch->Count;
    X->S->Pipe.Initialized = FALSE;
    // Arm the W-5 IRQ event BEFORE publishing WPTR so an instant completion can never miss the wakeup.
    if (UseIrq) { EpiGpuIrqW5Arm(); }
    WRITE_REGISTER_ULONG(X->Cp + 7, target);
    ++c->WptrWrites;
    st = GmuP1Ahb(X->S, X->Cc, X->T, X->G, X->Cp, X->Gpu, X->Shadow, target, ahb);
    while (NT_SUCCESS(st))
    {
        st = GmuP1Live(X->S, X->Cc, X->T, X->G, X->Cp, X->Gpu, X->Shadow);
        if (!NT_SUCCESS(st)) { break; }
        ULONG fsr = 0, syn = 0;
        ULONGLONG faultAddr = 0;
        st = EpiSmmuQueryBankFault(X->S->Smmu, 0, &fsr, &faultAddr, &syn);
        if (!NT_SUCCESS(st)) { break; }
        t->LastFsr = fsr;
        t->LastFaultLo = static_cast<ULONG>(faultAddr);
        t->LastFaultHi = static_cast<ULONG>(faultAddr >> 32);
        t->LastFsynr0 = syn;
        w->Job.FaultFsr = fsr;
        w->Job.FaultFsynr0 = syn;
        w->Job.FaultAddr = faultAddr;
        if (fsr & EPI_SMMU_FSR_FAULT_MASK) { st = STATUS_IO_DEVICE_ERROR; break; }
        const ULONG cpProtect = READ_REGISTER_ULONG(X->Cp + 0x24);
        const ULONG cpHwFault = READ_REGISTER_ULONG(X->Cp + 0x21);
        const ULONG cpInt = READ_REGISTER_ULONG(X->Cp + 0x23);
        const ULONG ibRem = READ_REGISTER_ULONG(X->Cp + 0x12A);
        t->LastCpProtect = cpProtect;
        t->LastCpHwFault = cpHwFault;
        t->LastCpInt = cpInt;
        t->LastIbRem = ibRem;
        w->Job.CpProtect = cpProtect;
        if (cpProtect != 0) { st = STATUS_ACCESS_VIOLATION; break; }
        if (cpHwFault != 0) { st = STATUS_IO_DEVICE_ERROR; break; }
        KeMemoryBarrier();
        const ULONG seen = *Done;
        const ULONGLONG now = GmuW3Now();
        const ULONGLONG elapsed = now - w->Begin;
        const ULONGLONG pktElapsed = now - pktBegin;
        if (elapsed >= GMU_W5_TIMEOUT_100NS) { c->Reason = 16; st = STATUS_IO_TIMEOUT; break; }
        if (seen == Expected && c->Rptr == target && c->WptrAfter == target && c->ShadowAfter == target &&
            ibRem == 0 && !(READ_REGISTER_ULONG(X->Gpu + 0x210) & ~1UL))
        {
            break;
        }
        // Once the stamp landed, only CP RPTR/RBBM idle drain remains (~5 us): never sleep there.
        // For fast sub-300 us jobs spin tightly; for longer frames wait on the hardware GPU IRQ
        // (instant wakeup with 0% CPU burn, avoiding Windows' 15.6 ms timer tick quantization).
        if (seen == Expected)
        {
            KeStallExecutionProcessor(5);
        }
        else if (pktElapsed < 3000ULL)
        {
            KeStallExecutionProcessor(10);
        }
        else if (UseIrq)
        {
            const ULONGLONG remMs = (GMU_W5_TIMEOUT_100NS - elapsed + 9999ULL) / 10000ULL;
            EpiGpuIrqW5Wait(remMs < 10ULL ? static_cast<ULONG>(remMs) : 10UL);
        }
        else
        {
            KeStallExecutionProcessor(20);
        }
    }
    if (UseIrq) { EpiGpuIrqW5Disarm(); }
    w->Job.GpuUs = GmuA1Us(GmuW3Now() - w->Begin);
    return st;
}

static NTSTATUS GmuW5Run(GMU_P2_CTX* X, EPI_W5_JOB* J)
{
    GMU_W5_WORK* w = &X->S->W5;
    GMU_W5_TRACE* t = &w->Trace;
    ++t->Jobs;
    t->Stage = 0;
    w->Issued = FALSE;
    J->GpuUs = 0;
    J->CpProtect = 0;
    J->FaultFsr = 0;
    J->FaultFsynr0 = 0;
    J->FaultAddr = 0;
    w->Job = *J;
    t->LastFenceId = J->SubmissionFenceId;
    t->LastIbVaLow = static_cast<ULONG>(J->IbVa);
    t->LastIbVaHigh = static_cast<ULONG>(J->IbVa >> 32);
    t->LastIbDwords = J->IbDwords;
    t->LastCpProtect = 0;
    t->LastCpHwFault = 0;
    t->LastCpInt = 0;
    t->LastIbRem = 0;
    t->LastFsr = 0;
    t->LastFaultLo = 0;
    t->LastFaultHi = 0;
    t->LastFsynr0 = 0;
    t->LastProcessId = J->ProcessId;

    const ULONGLONG limit = 1ULL << 36;
    const ULONGLONG ibBytes = static_cast<ULONGLONG>(J->IbDwords) * 4ULL;
    if (!w->Enabled || J->Flags != 0 ||
        J->RootPa == 0 || (J->RootPa & 511ULL) != 0 || J->RootPa >= limit ||
        J->IbVa == 0 || (J->IbVa & 3ULL) != 0 || J->IbVa >= limit ||
        J->IbDwords == 0 || J->IbDwords > EPI_W5_MAX_IB_DWORDS ||
        ibBytes > limit - J->IbVa)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (X->S->Pipe.T.InFlight || X->S->Pipe.T.RingUsed) { return STATUS_DEVICE_BUSY; }

    ULONGLONG boot = 0;
    NTSTATUS st = EpiSmmuQueryWddm(X->S->Smmu, &boot);
    if (!NT_SUCCESS(st)) { return st; }
    st = GmuP1Live(X->S, X->Cc, X->T, X->G, X->Cp, X->Gpu, X->Shadow);
    if (!NT_SUCCESS(st)) { return st; }
    if (X->S->W3b0 && (!X->S->Irq.TrialDone || EpiGpuIrqExpectedMask() != EPI_GPU_IRQ_BIT))
    {
        return STATUS_DEVICE_NOT_READY;
    }
    st = GmuW2CheckBases(X);
    if (!NT_SUCCESS(st)) { return st; }
    st = EpiSmmuVerifyWddmBoot(X->S->Smmu);
    if (!NT_SUCCESS(st)) { return st; }

    ULONG fsr = 0, syn = 0;
    ULONGLONG faultAddr = 0;
    st = EpiSmmuQueryBankFault(X->S->Smmu, 0, &fsr, &faultAddr, &syn);
    if (!NT_SUCCESS(st)) { return st; }
    if (fsr & EPI_SMMU_FSR_FAULT_MASK)
    {
        t->LastFsr = fsr;
        t->LastFaultLo = static_cast<ULONG>(faultAddr);
        t->LastFaultHi = static_cast<ULONG>(faultAddr >> 32);
        t->LastFsynr0 = syn;
        w->Job.FaultFsr = fsr;
        w->Job.FaultFsynr0 = syn;
        w->Job.FaultAddr = faultAddr;
        J->FaultFsr = fsr;
        J->FaultFsynr0 = syn;
        J->FaultAddr = faultAddr;
        return STATUS_IO_DEVICE_ERROR;
    }

    GMU_REGION* fence = GmuFind(X->S, GmuW3FenceIova, PAGE_SIZE);
    if (fence == NULL || fence->Va == NULL || !fence->Mapped || fence->External || fence->Size != PAGE_SIZE)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    volatile ULONG* done = static_cast<volatile ULONG*>(fence->Va) + 2;

    const BOOLEAN useIrq = (X->S->W3b0 && X->S->Irq.TrialDone && EpiGpuIrqExpectedMask() == EPI_GPU_IRQ_BIT) ? TRUE : FALSE;
    GmuW5BuildIb(&X->S->W3c, J, useIrq);
    t->Stage = 1;
    st = GmuW5Packet(X, done, 1, useIrq);
    J->GpuUs = w->Job.GpuUs;
    J->CpProtect = w->Job.CpProtect;
    J->FaultFsr = w->Job.FaultFsr;
    J->FaultFsynr0 = w->Job.FaultFsynr0;
    J->FaultAddr = w->Job.FaultAddr;
    if (!NT_SUCCESS(st)) { return st; }

    GmuW5BuildRestore(&X->S->W3c, boot);
    t->Stage = 2;
    st = GmuW5Packet(X, done, 2, FALSE);
    J->GpuUs = w->Job.GpuUs;
    J->CpProtect = w->Job.CpProtect;
    J->FaultFsr = w->Job.FaultFsr;
    J->FaultFsynr0 = w->Job.FaultFsynr0;
    J->FaultAddr = w->Job.FaultAddr;
    if (!NT_SUCCESS(st)) { return st; }

    st = EpiSmmuVerifyWddmBoot(X->S->Smmu);
    if (!NT_SUCCESS(st)) { return st; }
    t->Stage = 3;
    if (w->Issued)
    {
        const ULONGLONG elapsed = GmuW3Now() - w->Begin;
        J->GpuUs = GmuA1Us(elapsed);
        if (elapsed >= GMU_W5_TIMEOUT_100NS) { X->G->Cp.Reason = 16; return STATUS_IO_TIMEOUT; }
    }
    w->Job = *J;
    return STATUS_SUCCESS;
}

static VOID GmuW5Record(GMU_TEST* S, NTSTATUS Status)
{
    GMU_W5_WORK* w = &S->W5;
    w->Job.Status = Status;
    w->Trace.LastStatus = Status;
    if (w->Job.GpuUs > w->Trace.MaxUs) { w->Trace.MaxUs = w->Job.GpuUs; }
    w->Trace.SumUs += w->Job.GpuUs;
    if (NT_SUCCESS(Status))
    {
        ++w->Trace.Good;
        w->Trace.TotalDwords += w->Job.IbDwords;
    }
    else
    {
        ++w->Trace.Failed;
    }
}

// Called exclusively beyond the successful SMMU detach boundary.
static VOID GmuW5Detached(GMU_TEST* S, HANDLE Diag)
{
    if (!S->W5.Enabled) { return; }
    if (S->W5.Pending) { EpiW5Complete(&S->W5.Job); S->W5.Pending = FALSE; }
    EpiW5Close();
    S->W5.Trace.State = 2;
    GmuW5Diag(S, Diag);
}
