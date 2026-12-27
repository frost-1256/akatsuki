// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// ---- P-1: the GPU stays running after StartDevice returns; the worker thread that owns the whole probe keeps using it. ----
// Heartbeat n: one 64-B heap IB whose CACHE_FLUSH_TS writes 0xA7000000|n into the IB itself (slot, +32), plus a ring
// CACHE_FLUSH_TS fence 0xA6000000|n into SESS[0] (heap 0x400). Screen/band are never touched.
struct GMU_P1_TRACE {
    GMU_G2_TRACE Cp;
    ULONG State,StopCause,SessionReason,Checks,StopLatencyMs,SessionStopTimeout,TeardownStatus,KeepCx;
    ULONG StartReturnMs,UptimeMs,BeatMaxUs,BeatTotalUs;
    ULONG BeatsSubmitted,BeatsDone,BeatsAfterReturn,FailBeat,FailFence,SlotBad,SlotFirstBeat,FenceBackwards,WrapCount,LastFence;
    ULONG LiveBytes,PeakBytes,HighWater,AllocCount,FreeCount,FailCount,ReuseCount,RetirePending,SessOffset;
    ULONG CpInterrupt,CpProtect,CpProtectBefore,CpStatus1,IbBaseLow,IbRemaining,FsrBefore;
    ULONG GlobalBefore[4],GlobalAfter[4],MaskBefore,MaskAfter;
    ULONG BChecks,BReason,CcuBefore,CcuAfter,Prepared,MaxRptrSeen,FailRptr,FailWptr;
    NTSTATUS GlobalStatus[2];
};
static_assert(sizeof(GMU_P1_TRACE)==sizeof(GMU_G2_TRACE)+4*58,"P-1 diagnostic ABI");
static const ULONG GmuP1MaxBeats=6000;
static ULONGLONG g_GmuP1Handover=0;
static VOID GmuP1TraceInit(GMU_P1_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF); GmuG2TraceInit(&t->Cp);
    t->State=0; t->StopCause=0; t->SessionReason=0; t->Checks=0; t->SessionStopTimeout=0; t->KeepCx=0;
    t->StopLatencyMs=0; t->StartReturnMs=0xFFFFFFFF; t->UptimeMs=0; t->BeatMaxUs=0; t->BeatTotalUs=0;
    t->BeatsSubmitted=t->BeatsDone=t->BeatsAfterReturn=t->SlotBad=t->FenceBackwards=t->WrapCount=0;
    t->Prepared=0; t->MaxRptrSeen=0;
    t->GlobalStatus[0]=t->GlobalStatus[1]=STATUS_NOT_FOUND; t->TeardownStatus=0xFFFFFFFF;
}
static BOOLEAN GmuP1CanFollow(const GMU_B1_TRACE* B)
{
    return B!=NULL && NT_SUCCESS(B->Cp.Status) && B->Cp.Reason==0 && B->Checks==0x7F &&
        B->Cp.Rptr==1363 && B->Cp.WptrAfter==1363 && B->Cp.ShadowAfter==1363 &&
        B->RestoreMismatch==0 && NT_SUCCESS(B->RestoreStatus) && B->CcuAfter==0x10000000;
}
static BOOLEAN GmuP1Pointer(GMU_P1_TRACE* G,ULONG Value)
{
    if (Value>G->MaxRptrSeen) { G->MaxRptrSeen=Value; }
    if (Value>=4096) { G->Cp.Reason=18; return FALSE; }
    return TRUE;
}
static NTSTATUS GmuP1Observe(GMU_P1_TRACE* G,GMU_H1_WORK* W,volatile ULONG* Sess)
{
    KeMemoryBarrier(); const ULONG raw=Sess[0];
    if (raw==0xFFFFFFFF)
    {
        if (W->Completed!=0xFFFFFFFF) { ++G->FenceBackwards; G->Cp.Reason=20; return STATUS_IO_DEVICE_ERROR; }
        return STATUS_SUCCESS; // never Reclaim with the uninitialized sentinel
    }
    if ((raw&0xFF000000UL)!=0xA6000000UL || (raw&0xFFFFFFUL)>=W->Submitted) { G->Cp.Reason=13; return STATUS_IO_DEVICE_ERROR; }
    const ULONG completed=raw&0xFFFFFFUL;
    if (W->Completed!=0xFFFFFFFF && completed<W->Completed) { ++G->FenceBackwards; G->Cp.Reason=20; return STATUS_IO_DEVICE_ERROR; }
    W->Completed=completed; G->LastFence=raw;
    if (!EpiGpuHeapReclaim(&W->Heap,completed)) { G->Cp.Reason=19; return STATUS_IO_DEVICE_ERROR; }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuP1Live(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_P1_TRACE* G,
                          volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow)
{
    GMU_G2_TRACE* C=&G->Cp;
    if (!GmuG2Live(S,Cc,T,C)) { return STATUS_INVALID_DEVICE_STATE; }
    G->MaskAfter=READ_REGISTER_ULONG(Gpu+0x38);
    if (G->MaskAfter!=EpiGpuIrqExpectedMask()) { C->Reason=15; return STATUS_INVALID_DEVICE_STATE; }
    KeMemoryBarrier(); C->ShadowAfter=*Shadow; C->Rptr=READ_REGISTER_ULONG(Cp+6);
    if (!GmuP1Pointer(G,C->Rptr) || !GmuP1Pointer(G,C->ShadowAfter)) { return STATUS_IO_DEVICE_ERROR; }
    C->WptrAfter=READ_REGISTER_ULONG(Cp+7); C->IntStatus=READ_REGISTER_ULONG(Gpu+0x201);
    // In this order: the ISR latches an error bit before it clears the register.
    KeMemoryBarrier(); C->IntStatus|=EpiGpuIrqFaultMask();
    if (C->IntStatus&(1UL<<23)) { C->Reason=11; return STATUS_IO_DEVICE_ERROR; }
    if (C->IntStatus&((1UL<<1)|(1UL<<9)|(1UL<<24))) { C->Reason=14; return STATUS_IO_DEVICE_ERROR; }
    return STATUS_SUCCESS;
}
static NTSTATUS GmuP1Ahb(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_P1_TRACE* G,
                         volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,ULONG Target,ULONGLONG Begin)
{
    for (ULONG retry=0;;++retry)
    {
        NTSTATUS st=GmuP1Live(S,Cc,T,G,Cp,Gpu,Shadow); if (!NT_SUCCESS(st)) { return st; }
        if (retry) { WRITE_REGISTER_ULONG(Cp+7,Target); KeMemoryBarrier(); ++G->Cp.WptrWrites; }
        G->Cp.FenceStatus=READ_REGISTER_ULONG(GmuReg(S,0x23B13));
        if (!(G->Cp.FenceStatus&1)) { return STATUS_SUCCESS; }
        if (retry==200 || KeQueryInterruptTime()-Begin>=20000) { G->Cp.Reason=10; return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(10);
    }
}
static NTSTATUS GmuSubmitHeartbeat(GMU_TEST* S,volatile ULONG* Cc,const GMU_GX_TRACE* T,GMU_P1_TRACE* G,GMU_H1_WORK* W,
                          volatile ULONG* Cp,volatile ULONG* Gpu,volatile ULONG* Shadow,
                          volatile ULONG* Hw,volatile ULONG* Words)
{
    GMU_G2_TRACE* C=&G->Cp; volatile ULONG* sess=Hw+0x400/4;
    const ULONG N=W->Submitted; // fence/slot sequence number, shared with the P-2 chunks
    NTSTATUS st=GmuP1Live(S,Cc,T,G,Cp,Gpu,Shadow); if (!NT_SUCCESS(st)) { return st; }
    st=GmuP1Observe(G,W,sess); if (!NT_SUCCESS(st)) { return st; }
    const ULONG off=EpiGpuHeapAlloc(&W->Heap,64,64);
    if (off==0xFFFFFFFF) { C->Reason=19; return STATUS_INSUFFICIENT_RESOURCES; }
    volatile ULONG* ib=Hw+off/4; const ULONG iova=0x70100000+off;
    const ULONG body[16]={0x70460004,4,iova+32,0,0xA7000000UL|(N&0xFFFFFF),0x70268000,0,0,0xFFFFFFFF,0,0,0,0,0,0,0};
    for (ULONG i=0;i<16;++i) { ib[i]=body[i]; }
    const ULONG pos=1363+9*N+W->W2Extra;
    const ULONG packet[9]={0x70BF8003,iova,0,6,0x70460004,4,0x70100400,0,0xA6000000UL|(N&0xFFFFFF)};
    KeMemoryBarrier();
    for (ULONG i=0;i<16;++i) { if (ib[i]!=body[i]) { C->Reason=13; return STATUS_IO_DEVICE_ERROR; } }
    for (ULONG i=0;i<9;++i) { Words[(pos+i)%4096]=packet[i]; }
    KeMemoryBarrier();
    for (ULONG i=0;i<9;++i) { if (Words[(pos+i)%4096]!=packet[i]) { C->Reason=13; return STATUS_IO_DEVICE_ERROR; } }
    const ULONG target=(pos+9)%4096;
    const ULONGLONG begin=KeQueryInterruptTime();
    W->Submitted=N+1; ++G->BeatsSubmitted; C->Attempted=1;
    WRITE_REGISTER_ULONG(Cp+7,target); KeMemoryBarrier(); ++C->WptrWrites;
    // The accepted IB may already be running: it is only retired here and freed by Reclaim once its fence is seen.
    if (!EpiGpuHeapRetire(&W->Heap,off,64,N)) { C->Reason=19; return STATUS_IO_DEVICE_ERROR; }
    G->WrapCount=(pos+9)/4096;
    st=GmuP1Ahb(S,Cc,T,G,Cp,Gpu,Shadow,target,begin); if (!NT_SUCCESS(st)) { return st; }
    for (;;)
    {
        st=GmuP1Live(S,Cc,T,G,Cp,Gpu,Shadow); if (!NT_SUCCESS(st)) { return st; }
        st=GmuP1Observe(G,W,sess); if (!NT_SUCCESS(st)) { return st; }
        if (W->Completed==N && C->Rptr==target && C->WptrAfter==target && C->ShadowAfter==target) { break; }
        if (KeQueryInterruptTime()-begin>=1000000) { C->Reason=16; return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(20);
    }
    KeMemoryBarrier();
    if (ib[8]!=(0xA7000000UL|(N&0xFFFFFF)))
    { ++G->SlotBad; if (G->SlotFirstBeat==0xFFFFFFFF) { G->SlotFirstBeat=G->BeatsSubmitted-1; } C->Reason=13; return STATUS_IO_DEVICE_ERROR; }
    const ULONG us=static_cast<ULONG>((KeQueryInterruptTime()-begin+9)/10);
    if (us>G->BeatMaxUs) { G->BeatMaxUs=us; } G->BeatTotalUs+=us;
    ++G->BeatsDone;
    if (EpiGpuSessionReturnTime()!=0) { ++G->BeatsAfterReturn; }
    return STATUS_SUCCESS;
}
static VOID GmuP1Stats(GMU_P1_TRACE* G,const GMU_H1_WORK* W)
{
    G->LiveBytes=W->Heap.LiveBytes; G->PeakBytes=W->Heap.PeakBytes; G->HighWater=W->Heap.HighWater;
    G->AllocCount=W->Heap.AllocCount-W->B1Base[0]; G->FreeCount=W->Heap.FreeCount-W->B1Base[1];
    G->FailCount=W->Heap.FailCount-W->B1Base[2]; G->ReuseCount=W->Heap.ReuseCount-W->B1Base[3];
    G->RetirePending=W->Heap.RetirePending;
}
static VOID GmuP1Diag(HANDLE Diag,GMU_P1_TRACE* G)
{
    const ULONGLONG now=KeQueryInterruptTime();
    if (g_GmuP1Handover!=0) { G->UptimeMs=static_cast<ULONG>((now-g_GmuP1Handover)/10000); }
    const ULONGLONG returned=EpiGpuSessionReturnTime();
    if (returned!=0 && g_GmuP1Handover!=0 && returned>=g_GmuP1Handover)
    { G->StartReturnMs=static_cast<ULONG>((returned-g_GmuP1Handover)/10000); }
    EpiSetValue(Diag,L"GpuSession",REG_BINARY,G,sizeof(*G));
}
