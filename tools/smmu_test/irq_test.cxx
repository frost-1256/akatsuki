// SPDX-License-Identifier: MIT
#define EPI_GPU_IRQ_HOST_TEST
#include "../../src/epinephrine/epi_gpu_irq.cxx"
static NTSTATUS syncStatus=STATUS_SUCCESS;
static bool collapseOnSync=false;
static bool failDisarm=false,live=true,inDisarm=false;
static std::vector<ULONG> maskAtClear; // sticky fault mask at every write of RBBM_INT_CLEAR_CMD
static void OnWrite(volatile ULONG* p,ULONG v)
{
    *p=v;
    if(p==regs+0x38) {
        if(v) {assert(v==EPI_GPU_IRQ_BIT); assert(g_EpiGpuIrqState.Armed==1); events.push_back(3);}
        else {if(inDisarm) assert(g_EpiGpuIrqState.Armed==0); events.push_back(4);}
    }
    if(p==regs+0x37) {maskAtClear.push_back(EpiGpuIrqFaultMask()); events.push_back(5); if(!sticky) regs[0x201]&=~v;}
}
static void OnStall() {
    if(deliver) {deliver=false; regs[0x201]=EPI_GPU_IRQ_BIT; EPI_GPU_ISR_RESULT r={}; assert(EpiGpuIsr(&r));}
}
NTSTATUS EpiWddmSyncIsr(EPI_SYNC_ISR_FN Fn,PVOID Ctx,BOOLEAN* Ret)
{
    if(Fn==EpiGpuIrqDisarmFn && failDisarm) return STATUS_DEVICE_NOT_READY;
    if(!NT_SUCCESS(syncStatus)) return syncStatus;
    if(Fn==EpiGpuIrqArmFn) events.push_back(2);
    if(Fn==EpiGpuIrqDisarmFn) {events.push_back(6); inDisarm=true; if(collapseOnSync) gdscr=0;}
    *Ret=Fn(Ctx); inDisarm=false; return STATUS_SUCCESS;
}
static BOOLEAN Live(PVOID) { events.push_back(1); return live; }
static EPI_GPU_IRQ_TRACE Reset()
{
    gdscr=0x80000000; gxHm=0;
    g_EpiGpuIrqState={};
    for(auto& r:regs) r=0;
    for(auto& f:fence) f=0;
    reads=writes=0; sticky=deliver=failDisarm=false; live=true; syncStatus=STATUS_SUCCESS;
    events.clear(); maskAtClear.clear(); now=1000;
    EPI_GPU_IRQ_TRACE t={}; t.Version=1; t.Bytes=sizeof(t); return t;
}
static void Arm(EPI_GPU_IRQ_TRACE* t) { assert(NT_SUCCESS(EpiGpuIrqTryArm(regs,fence,&unmasked,Live,nullptr,t,&gdscr,&gxHm))); }
int main()
{
    EPI_GPU_ISR_RESULT r={}; auto t=Reset();
    assert(!EpiGpuIsr(&r) && reads==0 && writes==0);
    // NOT_READY across repeated loop iterations: no live check, MMIO or arm callback.
    syncStatus=STATUS_DEVICE_NOT_READY;
    for(int i=0;i<3;++i) assert(EpiGpuIrqTryArm(regs,fence,&unmasked,Live,nullptr,&t,&gdscr,&gxHm)==STATUS_DEVICE_NOT_READY);
    assert(t.ArmAttempts==3 && !g_EpiGpuIrqState.Armed && reads==0 && writes==0 && events.empty());
    syncStatus=STATUS_SUCCESS; Arm(&t);
    assert(events==std::vector<int>({1,5,2,3}));
    reads=writes=0; assert(!EpiGpuIsr(&r) && reads==1 && writes==0);
    fence[0]=77; regs[0x201]=0x81200002; r.Error=true; r.Reserved[0]=r.Reserved[1]=r.Reserved[2]=255;
    assert(EpiGpuIsr(&r)); assert(regs[0x37]==0x81200002 && regs[0x201]==0);
    assert(r.FenceSeq==77 && r.Int0==0x81200002 && r.Error && !r.Reserved[0] && !r.Reserved[1] && !r.Reserved[2]);
    // The registers are only touched inside the synchronized callback, after Armed went to 0, and after a Live check.
    assert(NT_SUCCESS(EpiGpuIrqDisarm(&t)) && !g_EpiGpuIrqState.Gpu);
    assert(events.size()>=4 && std::vector<int>(events.end()-3,events.end())==std::vector<int>({6,4,5}));

    // Fault bits survive the clear of the ISR: fence only, error only, mixed, then a clean fence. First keeps the first.
    {
        t=Reset(); Arm(&t); ULONG first=1; assert(EpiGpuIrqFaultMask(&first)==0 && first==0);
        const auto isr=[&](ULONG status) {regs[0x201]=status; assert(EpiGpuIsr(&r)); assert(regs[0x201]==0); return r.Error;};
        assert(!isr(EPI_GPU_IRQ_BIT) && EpiGpuIrqFaultMask(&first)==0 && first==0);
        maskAtClear.clear();
        assert(isr(1UL<<23) && EpiGpuIrqFaultMask(&first)==(1UL<<23) && first==(1UL<<23));
        assert(maskAtClear.size()==1 && maskAtClear[0]==(1UL<<23)); // latched before the acknowledge
        assert(isr(EPI_GPU_IRQ_BIT|(1UL<<9)|(1UL<<1)));
        assert(!isr(EPI_GPU_IRQ_BIT) && !isr(1UL<<21));
        assert(isr(1UL<<24) && EpiGpuIrqFaultMask(&first)==EPI_GPU_IRQ_FAULT_BITS && first==(1UL<<23));
        // Still there after the disarm (final sample of the session); the next arm starts a new record.
        regs[0x201]=0; assert(NT_SUCCESS(EpiGpuIrqDisarm(&t)) && EpiGpuIrqFaultMask()==EPI_GPU_IRQ_FAULT_BITS);
        Arm(&t); assert(EpiGpuIrqFaultMask(&first)==0 && first==0);
        // An error that only the disarm sees is recorded too.
        regs[0x201]=1UL<<9; assert(NT_SUCCESS(EpiGpuIrqDisarm(&t)) && EpiGpuIrqFaultMask()==(1UL<<9));
    }
    // Lose power between the owner call and synchronized callback. Never touch GX.
    t=Reset(); Arm(&t); reads=writes=0; gxHm=0xC0;
    assert(!EpiGpuIsr(&r) && !reads && !writes);
    gxHm=0; gdscr=0;
    assert(!EpiGpuIsr(&r) && !reads && !writes);
    gdscr=0x80000000; collapseOnSync=true;
    assert(EpiGpuIrqDisarm(&t)==STATUS_INVALID_DEVICE_STATE && !reads && !writes);
    collapseOnSync=false;
    // GX lost: no GX access by the ISR from the moment the owner notices, none by the disarm, and no kept mappings.
    t=Reset(); Arm(&t); EpiGpuIrqW5Arm(); EpiGpuIrqSuspend(); gdscr=0; live=false; reads=writes=0;
    assert(!EpiGpuIsr(&r) && EpiGpuIrqExpectedMask()==0 && g_EpiGpuIrqState.Gpu==regs);
    assert(EpiGpuIrqDisarm(&t)==STATUS_INVALID_DEVICE_STATE && !t.KeepCx && !g_EpiGpuIrqState.Gpu);
    assert(!reads && !writes && !EpiGpuIsr(&r));
    // The same if the synchronization fails as well; then the pointers stay, but unused.
    t=Reset(); Arm(&t); live=false; failDisarm=true; reads=writes=0;
    assert(EpiGpuIrqDisarm(&t)==STATUS_DEVICE_NOT_READY && t.KeepCx && g_EpiGpuIrqState.Gpu==regs);
    assert(!reads && !writes && !EpiGpuIsr(&r) && !reads);
    failDisarm=false; live=true; assert(NT_SUCCESS(EpiGpuIrqDisarm(&t)) && !t.KeepCx && regs[0x38]==0);
    // Delivery timeout executes the actual owner wait + cleanup, within 10 ms.
    t=Reset(); Arm(&t); auto begin=now;
    assert(EpiGpuIrqWaitDelivery(&t,0)==STATUS_IO_TIMEOUT);
    assert(now-begin==100000 && !g_EpiGpuIrqState.Armed && !g_EpiGpuIrqState.Gpu && regs[0x38]==0);
    reads=writes=0; assert(!EpiGpuIsr(&r) && !reads && !writes);
    t=Reset(); Arm(&t); t.SubmittedAt=now; deliver=true;
    assert(NT_SUCCESS(EpiGpuIrqWaitDelivery(&t,0)) && t.TrialDone==1 && t.FirstIsrUs==20);
    assert(NT_SUCCESS(EpiGpuIrqDisarm(&t)));
    // Consecutive failed clears trip at N+1; no MMIO thereafter; owner drains pointers.
    t=Reset(); Arm(&t); sticky=true; regs[0x201]=EPI_GPU_IRQ_BIT;
    for(int i=0;i<EPI_GPU_IRQ_STORM_LIMIT;++i) {assert(EpiGpuIsr(&r)); assert(g_EpiGpuIrqState.Armed);}
    assert(EpiGpuIsr(&r) && !g_EpiGpuIrqState.Armed && regs[0x38]==0);
    reads=writes=0; assert(!EpiGpuIsr(&r) && !reads && !writes);
    assert(EpiGpuIrqWaitDelivery(&t,0)==STATUS_IO_DEVICE_ERROR);
    assert(t.StormTrips==1 && !g_EpiGpuIrqState.Gpu);
    // A successful clear resets the consecutive-storm counter.
    t=Reset(); Arm(&t); sticky=true; regs[0x201]=EPI_GPU_IRQ_BIT; assert(EpiGpuIsr(&r));
    sticky=false; assert(EpiGpuIsr(&r)); assert(g_EpiGpuIrqState.Streak==0);
    // Failed disarm retains ISR pointers and requires owner KeepCx/map retention.
    failDisarm=true; assert(!NT_SUCCESS(EpiGpuIrqDisarm(&t)));
    assert(t.KeepCx && g_EpiGpuIrqState.Gpu==regs && regs[0x38]==EPI_GPU_IRQ_BIT);
    failDisarm=false; assert(NT_SUCCESS(EpiGpuIrqDisarm(&t)) && !t.KeepCx);
    t=Reset(); live=false;
    assert(!NT_SUCCESS(EpiGpuIrqTryArm(regs,fence,&unmasked,Live,nullptr,&t,&gdscr,&gxHm)) && !reads && !writes);
    std::puts("W-3b-0 IRQ host tests passed (unarmed, NOT_READY, raw clear, order, timeout, delivery, storm, retention, sticky faults, GX loss)");
}
