// SPDX-License-Identifier: MIT
#define EPI_GPU_IRQ_HOST_TEST
#include "../../src/epinephrine/epi_gpu_irq.cxx"
static NTSTATUS syncStatus=STATUS_SUCCESS;
static bool failDisarm=false,live=true;
static void OnWrite(volatile ULONG* p,ULONG v)
{
    *p=v;
    if(p==regs+0x38) {
        if(v) {assert(v==EPI_GPU_IRQ_BIT); assert(g_EpiGpuIrqState.Armed==1); events.push_back(3);}
        else events.push_back(4);
    }
    if(p==regs+0x37) {events.push_back(5); if(!sticky) regs[0x201]&=~v;}
}
static void OnStall() {
    if(deliver) {deliver=false; regs[0x201]=EPI_GPU_IRQ_BIT; EPI_GPU_ISR_RESULT r={}; assert(EpiGpuIsr(&r));}
}
NTSTATUS EpiWddmSyncIsr(EPI_SYNC_ISR_FN Fn,PVOID Ctx,BOOLEAN* Ret)
{
    if(Fn==EpiGpuIrqDisarmFn && failDisarm) return STATUS_DEVICE_NOT_READY;
    if(!NT_SUCCESS(syncStatus)) return syncStatus;
    if(Fn==EpiGpuIrqArmFn) events.push_back(2);
    if(Fn==EpiGpuIrqDisarmFn) {assert(regs[0x38]==0); assert(events.back()==5); events.push_back(6);}
    *Ret=Fn(Ctx); return STATUS_SUCCESS;
}
static BOOLEAN Live(PVOID) { events.push_back(1); return live; }
static EPI_GPU_IRQ_TRACE Reset()
{
    g_EpiGpuIrqState={};
    for(auto& r:regs) r=0;
    for(auto& f:fence) f=0;
    reads=writes=0; sticky=deliver=failDisarm=false; live=true; syncStatus=STATUS_SUCCESS;
    events.clear(); now=1000;
    EPI_GPU_IRQ_TRACE t={}; t.Version=1; t.Bytes=sizeof(t); return t;
}
static void Arm(EPI_GPU_IRQ_TRACE* t) { assert(NT_SUCCESS(EpiGpuIrqTryArm(regs,fence,&unmasked,Live,nullptr,t))); }
int main()
{
    EPI_GPU_ISR_RESULT r={}; auto t=Reset();
    assert(!EpiGpuIsr(&r) && reads==0 && writes==0);
    // NOT_READY across repeated loop iterations: no live check, MMIO or arm callback.
    syncStatus=STATUS_DEVICE_NOT_READY;
    for(int i=0;i<3;++i) assert(EpiGpuIrqTryArm(regs,fence,&unmasked,Live,nullptr,&t)==STATUS_DEVICE_NOT_READY);
    assert(t.ArmAttempts==3 && !g_EpiGpuIrqState.Armed && reads==0 && writes==0 && events.empty());
    syncStatus=STATUS_SUCCESS; Arm(&t);
    assert(events==std::vector<int>({1,5,2,3}));
    reads=writes=0; assert(!EpiGpuIsr(&r) && reads==1 && writes==0);
    fence[0]=77; regs[0x201]=0x81200002; r.Error=true; r.Reserved[0]=r.Reserved[1]=r.Reserved[2]=255;
    assert(EpiGpuIsr(&r)); assert(regs[0x37]==0x81200002 && regs[0x201]==0);
    assert(r.FenceSeq==77 && r.Int0==0x81200002 && !r.Error && !r.Reserved[0] && !r.Reserved[1] && !r.Reserved[2]);
    assert(NT_SUCCESS(EpiGpuIrqDisarm(&t)) && !g_EpiGpuIrqState.Gpu);
    assert(events[events.size()-3]==4 && events[events.size()-2]==5 && events.back()==6);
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
    assert(t.KeepCx && g_EpiGpuIrqState.Gpu==regs && regs[0x38]==0);
    failDisarm=false; assert(NT_SUCCESS(EpiGpuIrqDisarm(&t)) && !t.KeepCx);
    t=Reset(); live=false;
    assert(!NT_SUCCESS(EpiGpuIrqTryArm(regs,fence,&unmasked,Live,nullptr,&t)) && !reads && !writes);
    std::puts("W-3b-0 IRQ host tests passed (unarmed, NOT_READY, raw clear, order, timeout, delivery, storm, retention)");
}
