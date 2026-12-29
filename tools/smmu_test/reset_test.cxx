// SPDX-License-Identifier: MIT
// Deterministic injection at the reset boundaries. No kernel or hardware access.
#include <cassert>
#include <cstdio>
#include <cstring>
#define RtlZeroMemory(p,n) std::memset(p,0,n)
using LONG=long; using UINT=unsigned; using KIRQL=int; using NTSTATUS=long;
#define EPI_WDDM_NODES 2u
using BOOLEAN = bool;
constexpr BOOLEAN TRUE = true, FALSE = false;
constexpr int Executive=0,KernelMode=0;
constexpr LONG STATUS_SUCCESS=0, STATUS_DEVICE_NOT_READY=-1, STATUS_DEVICE_BUSY=-2, STATUS_IO_TIMEOUT=-3, STATUS_INVALID_PARAMETER=-4, STATUS_NOT_FOUND=-5;
static inline bool NT_SUCCESS(NTSTATUS s) { return s >= 0; }
struct LARGE_INTEGER { long long QuadPart; };
struct EPI_WDDM {
    int QueueLock, Queue[EPI_WDDM_NODES], Free, WorkerIdle, WorkEvent;
    LONG ResetState, ResetNodeMask, LastDoneFence[EPI_WDDM_NODES], LastSubmitFenceNode[EPI_WDDM_NODES];
    UINT ResetEpoch[EPI_WDDM_NODES];
    int PagingStore;
    bool PreemptPending[EPI_WDDM_NODES];
    LONG W2Disabled, W3Disabled, W3cDisabled, W4aDisabled, W5Disabled;
    LONG Exit;
    bool PofxCollapsed;
};
#define EPI_T(w,x) ((w)->x)
static bool locked, requested, kept, stuck, late, idle;
static int canceled, w3ResetCalls, w3DrainCalls, warmRestartCalls, clearDisabledCalls, waitCalls;
static NTSTATUS warmRestartRc = STATUS_DEVICE_NOT_READY;
static bool warmRestartSticks = false;
static LONG seenMaskAtWait = 0, seenStateAtWarm = -1;
static EPI_WDDM* waitTarget = nullptr;
static void (*onWaitHook)(EPI_WDDM* w) = nullptr;
static void KeAcquireSpinLock(int*,int* i){assert(!locked);locked=true;*i=2;}
static void KeReleaseSpinLock(int*,int i){assert(locked && i==2);locked=false;}
static void InterlockedExchange(LONG* v,LONG x){*v=x;}
static void KeSetEvent(int* v,int,int){++*v;}
static void EpiGpuSessionRequestStop(int cause){assert(!locked && (cause==2 || cause==4));requested=true;}
static void EpiW3bCancel(){assert(!locked && requested);++canceled;}
static bool EpiW3InFlight(){return late;}
static void EpiGpuSessionStop(int cause){assert(!locked && (cause==2 || cause==4) && requested && idle);stuck=kept;}
static bool EpiGpuSessionQuiesced(){return !stuck;}
static void TestW3ResetAfterStop(){assert(!locked && requested && idle && !stuck && !late); ++w3ResetCalls;}
static void TestW3Drain(EPI_WDDM*){assert(!locked && requested && idle && !stuck); ++w3DrainCalls;}
static NTSTATUS TestGpuWarmRestart(EPI_WDDM* w){assert(!locked); seenStateAtWarm=w->ResetState; ++warmRestartCalls; if (warmRestartSticks) { stuck=true; } return warmRestartRc;}
static void TestClearGpuDisabled(EPI_WDDM* w){assert(!locked); ++clearDisabledCalls; w->W2Disabled=w->W3Disabled=w->W3cDisabled=w->W4aDisabled=w->W5Disabled=0;}
static LONG KeWaitForSingleObject(int*,int,int,int,LARGE_INTEGER* timeout)
{
    assert(!locked && timeout->QuadPart<0);
    ++waitCalls;
    if (waitTarget) { seenMaskAtWait = waitTarget->ResetNodeMask; }
    if (onWaitHook && waitTarget) { onWaitHook(waitTarget); }
    return idle ? 0 : 258; // positive STATUS_TIMEOUT
}
static void TestDrainNode(EPI_WDDM* w, BOOLEAN allNodes, UINT node)
{
    assert(locked);
    for (UINT n=0; n<EPI_WDDM_NODES; ++n)
    {
        if (allNodes || n==node) { w->Free += w->Queue[n]; w->Queue[n] = 0; }
    }
}
#define EPI_WORKER_CANNOT_RECOVER(W) ((W)->Exit != 0 || (W)->PofxCollapsed)
#define EPI_RESET_DRAIN_NODE(W, AllNodes, Node) TestDrainNode((W), (AllNodes), (Node))
#define EPI_W3_RESET_AFTER_STOP() TestW3ResetAfterStop()
#define EPI_W3_DRAIN(W) TestW3Drain((W))
#define EPI_GPU_WARM_RESTART(W) TestGpuWarmRestart((W))
#define EPI_CLEAR_GPU_DISABLED(W) TestClearGpuDisabled((W))
#include "../../src/epinephrine/wddm/reset.inc"
int main()
{
    for(unsigned i=0;i<16;i++) {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=2; w.Queue[1]=1; w.PreemptPending[0]=true; w.PreemptPending[1]=true;
        w.LastSubmitFenceNode[0]=73; w.LastSubmitFenceNode[1]=19;
        w.W2Disabled=w.W3Disabled=w.W3cDisabled=w.W4aDisabled=w.W5Disabled=1;
        UINT aborted=99; bool engine=(i&1)!=0; idle=(i&2)==0; kept=(i&4)!=0; late=(i&8)!=0;
        requested=stuck=false; canceled=w3ResetCalls=w3DrainCalls=warmRestartCalls=clearDisabledCalls=0;
        warmRestartRc=STATUS_DEVICE_NOT_READY;
        seenMaskAtWait=-1; seenStateAtWarm=-1; waitTarget=&w;
        assert(EpiResumeCpu(&w)==STATUS_DEVICE_NOT_READY);
        LONG rc=EpiResetAdapter(&w,engine?&aborted:nullptr);
        assert(!locked && requested && w.ResetEpoch[0]==1 && !w.Queue[0] && !w.PreemptPending[0]);
        // Notification suppression mask during in-flight drain must be scoped to Node 0 on engine reset, all nodes on adapter reset.
        assert(seenMaskAtWait == (engine ? 1 : 3));
        if (engine) {
            // Engine reset of Node 0 must preserve Node 1's queued work, PreemptPending and ResetEpoch.
            assert(w.Queue[1]==1 && w.Free==2 && w.PreemptPending[1] && w.ResetEpoch[1]==0);
        } else {
            // Full adapter reset clears both nodes.
            assert(!w.Queue[1] && w.Free==3 && !w.PreemptPending[1] && w.ResetEpoch[1]==1);
        }
        assert(w.PagingStore==int(!idle || kept || late));
        if(!idle || kept || late) {
            assert(rc<0 && w.ResetState==EpiResetFailed && !w.WorkEvent && aborted==99 && w3ResetCalls==0);
            assert(EpiResumeCpu(&w)==STATUS_DEVICE_NOT_READY);
            if(engine) {
                assert(EpiResetAdapter(&w,&aborted)==STATUS_DEVICE_BUSY);
                idle=true; late=kept=false;
                assert(EpiResetAdapter(&w,nullptr)==0 && w.ResetEpoch[0]==2 && w.ResetEpoch[1]==1 && !w.Queue[1] && w.Free==3);
                assert(w3ResetCalls==1);
                assert(seenMaskAtWait==3 && w.ResetNodeMask==3);
                assert(EpiResumeCpu(&w)==0 && w.ResetNodeMask==0);
            }
        } else {
            assert(!rc && canceled==1 && w3ResetCalls==1);
            if(engine) {
                assert(aborted==73 && w.LastDoneFence[0]==73 && w.LastDoneFence[1]==0 && w.ResetNodeMask==0);
                // Node 0 engine reset attempts warm restart; on failure keeps Disabled flags set and resumes on CPU.
                assert(warmRestartCalls==1 && seenStateAtWarm==EpiRestarting && clearDisabledCalls==0 && w.W5Disabled==1);
            } else {
                assert(!w.WorkEvent && w.ResetState==EpiAwaitRestart && w.ResetNodeMask==3 && EpiResumeCpu(&w)==0 && w.ResetNodeMask==0);
                assert(warmRestartCalls==0);
            }
            assert(w.WorkEvent==1 && !w.ResetState && EpiResumeCpu(&w)<0);
        }
    }
    // Mixed-node: Node 1 engine reset must preserve Node 0 queue, PreemptPending, PagingStore, never stop or warm-restart the GPU,
    // and only suppress Node 1 notifications (ResetNodeMask == 2, leaving Node 0 ISR/worker notifications unblocked).
    {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=4; w.Queue[1]=2;
        w.PreemptPending[0]=true; w.PreemptPending[1]=true;
        w.LastSubmitFenceNode[0]=73; w.LastSubmitFenceNode[1]=19;
        UINT aborted=0; idle=true; kept=late=false; requested=stuck=false;
        canceled=w3ResetCalls=w3DrainCalls=warmRestartCalls=clearDisabledCalls=0;
        seenMaskAtWait=-1; waitTarget=&w;
        assert(EpiResetAdapter(&w,&aborted,EPI_WDDM_NODES)==STATUS_INVALID_PARAMETER);
        assert(EpiResetAdapter(&w,&aborted,1)==0 && aborted==19 && w.LastDoneFence[1]==19);
        assert(seenMaskAtWait==2 && w.ResetNodeMask==0);
        assert(!requested && canceled==0 && w3ResetCalls==0 && warmRestartCalls==0 && w.PagingStore==1);
        assert(w.Queue[0]==4 && w.Queue[1]==0 && w.Free==2);
        assert(w.PreemptPending[0] && !w.PreemptPending[1]);
        assert(w.ResetEpoch[0]==0 && w.ResetEpoch[1]==1 && w.LastDoneFence[0]==0);
    }
    // W-7a: Full adapter TDR reset + RestartFromTimeout warm GPU recovery clears all 5 Disabled flags.
    {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=1; w.LastSubmitFenceNode[0]=42;
        w.W2Disabled=w.W3Disabled=w.W3cDisabled=w.W4aDisabled=w.W5Disabled=1;
        idle=true; kept=late=false; requested=stuck=false;
        canceled=w3ResetCalls=w3DrainCalls=warmRestartCalls=clearDisabledCalls=0;
        warmRestartRc=STATUS_SUCCESS; seenStateAtWarm=-1; waitTarget=&w;
        assert(EpiResetAdapter(&w,nullptr)==0 && w.ResetState==EpiAwaitRestart && w3ResetCalls==1);
        NTSTATUS warm=STATUS_NOT_FOUND;
        assert(EpiRestartAdapter(&w,TRUE,&warm)==STATUS_SUCCESS && warm==STATUS_SUCCESS);
        assert(warmRestartCalls==1 && seenStateAtWarm==EpiRestarting && clearDisabledCalls==1);
        assert(w.W2Disabled==0 && w.W3Disabled==0 && w.W3cDisabled==0 && w.W4aDisabled==0 && w.W5Disabled==0);
        assert(w.ResetState==EpiRunning && w.ResetNodeMask==0 && w.WorkEvent==1);
    }
    // W-7a: Node 0 engine reset warm GPU recovery clears all 5 Disabled flags.
    {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=1; w.LastSubmitFenceNode[0]=88;
        w.W2Disabled=w.W3Disabled=w.W3cDisabled=w.W4aDisabled=w.W5Disabled=1;
        UINT aborted=0; idle=true; kept=late=false; requested=stuck=false;
        canceled=w3ResetCalls=w3DrainCalls=warmRestartCalls=clearDisabledCalls=0;
        warmRestartRc=STATUS_SUCCESS; seenStateAtWarm=-1; waitTarget=&w;
        assert(EpiResetAdapter(&w,&aborted,0)==STATUS_SUCCESS && aborted==88);
        assert(w3ResetCalls==1 && warmRestartCalls==1 && clearDisabledCalls==1);
        assert(w.W2Disabled==0 && w.W3Disabled==0 && w.W3cDisabled==0 && w.W4aDisabled==0 && w.W5Disabled==0);
        assert(w.ResetState==EpiRunning && w.ResetNodeMask==0 && w.WorkEvent==1);
    }
    // W-7a: Graceful live GPU warm restart (EPI_ESCAPE_WARM_RESTART) preserves queued work, never sets ResetNodeMask,
    // drains W-3 on CPU, resets W-3 sequence window, and clears Disabled flags on success (and resumes cleanly on failure).
    {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=3; w.Queue[1]=2;
        w.W2Disabled=w.W3Disabled=w.W3cDisabled=w.W4aDisabled=w.W5Disabled=1;
        idle=true; kept=late=false; requested=stuck=false;
        canceled=w3ResetCalls=w3DrainCalls=warmRestartCalls=clearDisabledCalls=0;
        warmRestartRc=STATUS_SUCCESS; seenMaskAtWait=-1; seenStateAtWarm=-1; waitTarget=&w;
        NTSTATUS warm=STATUS_NOT_FOUND;
        assert(EpiWarmRestartLiveGpu(&w,&warm)==STATUS_SUCCESS && warm==STATUS_SUCCESS);
        assert(seenMaskAtWait==0 && w.ResetNodeMask==0 && w.ResetState==EpiRunning && w.WorkEvent==1);
        assert(w.Queue[0]==3 && w.Queue[1]==2 && w.PagingStore==1);
        assert(w3DrainCalls==1 && w3ResetCalls==1 && warmRestartCalls==1 && clearDisabledCalls==1);
        assert(w.W2Disabled==0 && w.W5Disabled==0);

        // Failure case: warm restart fails -> still returns STATUS_SUCCESS for adapter resume, warm < 0, Disabled kept.
        w.W5Disabled=1; w.WorkEvent=0; warmRestartRc=STATUS_DEVICE_NOT_READY;
        requested=stuck=false; w3DrainCalls=w3ResetCalls=warmRestartCalls=clearDisabledCalls=0;
        assert(EpiWarmRestartLiveGpu(&w,&warm)==STATUS_SUCCESS && warm==STATUS_DEVICE_NOT_READY);
        assert(w.ResetState==EpiRunning && w.WorkEvent==1 && clearDisabledCalls==0 && w.W5Disabled==1);

        // Quarantined / unquiesced GPU -> fail closed to EpiResetFailed, never drain W-3, never reopen worker.
        kept=true; w.WorkEvent=0; requested=stuck=false; w3DrainCalls=w3ResetCalls=warmRestartCalls=0;
        assert(EpiWarmRestartLiveGpu(&w,&warm)==STATUS_DEVICE_NOT_READY);
        assert(w.ResetState==EpiResetFailed && w.WorkEvent==0 && w3DrainCalls==0 && w3ResetCalls==0 && warmRestartCalls==0);
        // Full adapter reset can still recover from EpiResetFailed once quiesced.
        kept=false; requested=stuck=false; canceled=w3ResetCalls=0;
        assert(EpiResetAdapter(&w,nullptr)==STATUS_SUCCESS && w.ResetState==EpiAwaitRestart && EpiResumeCpu(&w)==STATUS_SUCCESS);
        assert(w.ResetState==EpiRunning && w.WorkEvent==1);

        // Worker idle timeout -> fail closed to EpiResetFailed, never stop/drain/reopen.
        idle=false; w.WorkEvent=0; requested=stuck=false; w3DrainCalls=w3ResetCalls=warmRestartCalls=0;
        assert(EpiWarmRestartLiveGpu(&w,&warm)==STATUS_IO_TIMEOUT);
        assert(w.ResetState==EpiResetFailed && w.WorkEvent==0 && w3DrainCalls==0 && warmRestartCalls==0);
        idle=true; requested=stuck=false; canceled=w3ResetCalls=0;
        assert(EpiResetAdapter(&w,nullptr)==STATUS_SUCCESS && EpiResumeCpu(&w)==STATUS_SUCCESS);

        // Residual W-3 in-flight after drain -> fail closed to EpiResetFailed, never reset W-3 or reopen.
        late=true; w.WorkEvent=0; requested=stuck=false; w3DrainCalls=w3ResetCalls=warmRestartCalls=0;
        assert(EpiWarmRestartLiveGpu(&w,&warm)==STATUS_DEVICE_NOT_READY);
        assert(w.ResetState==EpiResetFailed && w.WorkEvent==0 && w3DrainCalls==1 && w3ResetCalls==0 && warmRestartCalls==0);
        late=false;
    }
    // W-7a: Failed warm startup that quarantines CX or leaves a session unreaped (!EpiGpuSessionQuiesced())
    // must fail closed to EpiResetFailed without signaling WorkEvent in ALL three warm-restart paths.
    {
        // 1) Full adapter RestartFromTimeout
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=1; w.LastSubmitFenceNode[0]=51;
        idle=true; kept=late=false; requested=stuck=false;
        canceled=w3ResetCalls=w3DrainCalls=warmRestartCalls=clearDisabledCalls=0;
        warmRestartRc=STATUS_DEVICE_NOT_READY; warmRestartSticks=true; waitTarget=&w;
        assert(EpiResetAdapter(&w,nullptr)==STATUS_SUCCESS && w.ResetState==EpiAwaitRestart);
        NTSTATUS warm=STATUS_NOT_FOUND;
        assert(EpiRestartAdapter(&w,TRUE,&warm)==STATUS_DEVICE_NOT_READY && warm==STATUS_DEVICE_NOT_READY);
        assert(w.ResetState==EpiResetFailed && w.ResetNodeMask==3 && w.WorkEvent==0 && clearDisabledCalls==0);

        // 2) Node 0 engine reset
        w={}; w.PagingStore=1; w.Queue[0]=1; w.LastSubmitFenceNode[0]=52;
        UINT aborted=0; requested=stuck=false; canceled=w3ResetCalls=warmRestartCalls=clearDisabledCalls=0;
        assert(EpiResetAdapter(&w,&aborted,0)==STATUS_DEVICE_NOT_READY);
        assert(w.ResetState==EpiResetFailed && w.ResetNodeMask==1 && w.WorkEvent==0 && clearDisabledCalls==0);

        // 3) Graceful live warm restart (EPI_ESCAPE_WARM_RESTART)
        w={}; w.PagingStore=1; w.Queue[0]=2;
        requested=stuck=false; w3DrainCalls=w3ResetCalls=warmRestartCalls=clearDisabledCalls=0;
        warm=STATUS_NOT_FOUND;
        assert(EpiWarmRestartLiveGpu(&w,&warm)==STATUS_DEVICE_NOT_READY && warm==STATUS_DEVICE_NOT_READY);
        assert(w.ResetState==EpiResetFailed && w.WorkEvent==0 && clearDisabledCalls==0);
        warmRestartSticks=false;
    }
    // W-7b-1: Adapter D3 suspend (EpiSuspendLiveGpu) + D0 warm resume (EpiResumeLiveGpu)
    {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=2; w.Queue[1]=1;
        w.W2Disabled=w.W3Disabled=w.W3cDisabled=w.W4aDisabled=w.W5Disabled=1;
        idle=true; kept=late=false; requested=stuck=false;
        canceled=w3ResetCalls=w3DrainCalls=warmRestartCalls=clearDisabledCalls=0;
        warmRestartRc=STATUS_SUCCESS; seenMaskAtWait=-1; seenStateAtWarm=-1; waitTarget=&w;
        assert(EpiSuspendLiveGpu(&w)==STATUS_SUCCESS);
        assert(w.ResetState==EpiSuspended && w3DrainCalls==1 && w3ResetCalls==1 && w.WorkEvent==0);
        // Double suspend is an idempotent no-op.
        assert(EpiSuspendLiveGpu(&w)==STATUS_SUCCESS && w.ResetState==EpiSuspended);
        NTSTATUS warm=STATUS_NOT_FOUND;
        assert(EpiResumeLiveGpu(&w,&warm)==STATUS_SUCCESS && warm==STATUS_SUCCESS);
        assert(w.ResetState==EpiRunning && w.WorkEvent==1 && warmRestartCalls==1 && clearDisabledCalls==1);
        assert(w.W2Disabled==0 && w.W5Disabled==0);

        // Resume when warm restart fails (but GPU stays quiesced) falls back cleanly to CPU/WARP.
        w.W5Disabled=1; w.WorkEvent=0; requested=stuck=false;
        w3DrainCalls=w3ResetCalls=warmRestartCalls=clearDisabledCalls=0;
        warmRestartRc=STATUS_DEVICE_NOT_READY;
        assert(EpiSuspendLiveGpu(&w)==STATUS_SUCCESS && w.ResetState==EpiSuspended);
        assert(EpiResumeLiveGpu(&w,&warm)==STATUS_SUCCESS && warm==STATUS_DEVICE_NOT_READY);
        assert(w.ResetState==EpiRunning && w.WorkEvent==1 && clearDisabledCalls==0 && w.W5Disabled==1);

        // Resume fails closed if warm restart leaves GPU unquiesced.
        w.WorkEvent=0; requested=stuck=false; warmRestartSticks=true;
        assert(EpiSuspendLiveGpu(&w)==STATUS_SUCCESS && w.ResetState==EpiSuspended);
        assert(EpiResumeLiveGpu(&w,&warm)==STATUS_DEVICE_NOT_READY);
        assert(w.ResetState==EpiResetFailed && w.WorkEvent==0);
        warmRestartSticks=false;
    }
    // W-5a worker-context warm restart recovery (EpiWarmRestartFromWorker):
    // MUST NEVER wait on WorkerIdle (waitCalls == 0), respects ResetState/Exit/PoFx, and fails closed cleanly.
    {
        // 1) Happy path: EpiRunning -> EpiRestarting -> EpiRunning, clears all 5 Disabled flags, zero WorkerIdle waits.
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=2; w.Queue[1]=1;
        w.W2Disabled=w.W3Disabled=w.W3cDisabled=w.W4aDisabled=w.W5Disabled=1;
        idle=true; kept=late=false; requested=stuck=false;
        w3DrainCalls=w3ResetCalls=warmRestartCalls=clearDisabledCalls=waitCalls=0;
        warmRestartRc=STATUS_SUCCESS; seenStateAtWarm=-1; waitTarget=&w; onWaitHook=nullptr;
        NTSTATUS warm=STATUS_NOT_FOUND;
        assert(EpiWarmRestartFromWorker(&w,&warm)==STATUS_SUCCESS && warm==STATUS_SUCCESS);
        assert(waitCalls==0 && seenStateAtWarm==EpiRestarting && w.ResetState==EpiRunning && w.ResetNodeMask==0);
        assert(w.Queue[0]==2 && w.Queue[1]==1 && w.PagingStore==1);
        assert(w3DrainCalls==1 && w3ResetCalls==1 && warmRestartCalls==1 && clearDisabledCalls==1);
        assert(w.W2Disabled==0 && w.W3Disabled==0 && w.W3cDisabled==0 && w.W4aDisabled==0 && w.W5Disabled==0);

        // 2) Warm-restart failure while quiesced -> resumes cleanly on CPU/WARP with Disabled flags kept.
        w.W5Disabled=1; requested=stuck=false;
        w3DrainCalls=w3ResetCalls=warmRestartCalls=clearDisabledCalls=waitCalls=0;
        warmRestartRc=STATUS_DEVICE_NOT_READY;
        assert(EpiWarmRestartFromWorker(&w,&warm)==STATUS_SUCCESS && warm==STATUS_DEVICE_NOT_READY);
        assert(waitCalls==0 && w.ResetState==EpiRunning && clearDisabledCalls==0 && w.W5Disabled==1);

        // 3) Quarantined / unquiesced after EpiGpuSessionStop -> fail closed to EpiResetFailed.
        kept=true; requested=stuck=false;
        w3DrainCalls=w3ResetCalls=warmRestartCalls=clearDisabledCalls=waitCalls=0;
        assert(EpiWarmRestartFromWorker(&w,&warm)==STATUS_DEVICE_NOT_READY);
        assert(waitCalls==0 && w.ResetState==EpiResetFailed && w3DrainCalls==0 && w3ResetCalls==0 && warmRestartCalls==0);
        kept=false; stuck=false; w.ResetState=EpiRunning;

        // 4) Residual W-3 in flight after drain -> fail closed to EpiResetFailed.
        late=true; requested=stuck=false;
        w3DrainCalls=w3ResetCalls=warmRestartCalls=waitCalls=0;
        assert(EpiWarmRestartFromWorker(&w,&warm)==STATUS_DEVICE_NOT_READY);
        assert(waitCalls==0 && w.ResetState==EpiResetFailed && w3DrainCalls==1 && w3ResetCalls==0 && warmRestartCalls==0);
        late=false; w.ResetState=EpiRunning;

        // 5) Failed warm restart that leaves GPU unquiesced -> fail closed to EpiResetFailed.
        requested=stuck=false; warmRestartSticks=true; warmRestartRc=STATUS_DEVICE_NOT_READY;
        w3DrainCalls=w3ResetCalls=warmRestartCalls=clearDisabledCalls=waitCalls=0;
        assert(EpiWarmRestartFromWorker(&w,&warm)==STATUS_DEVICE_NOT_READY && warm==STATUS_DEVICE_NOT_READY);
        assert(waitCalls==0 && w.ResetState==EpiResetFailed && clearDisabledCalls==0);
        warmRestartSticks=false; stuck=false;

        // 6) Skipped cleanly when ResetState != EpiRunning, Exit != 0, or PofxCollapsed == true.
        const LONG nonRunning[] = { EpiStopping, EpiAwaitRestart, EpiResetFailed, EpiRestarting, EpiSuspended };
        for (LONG st : nonRunning) {
            w={}; w.ResetState=st; w.W5Disabled=1;
            requested=stuck=false; warmRestartCalls=w3DrainCalls=waitCalls=0;
            assert(EpiWarmRestartFromWorker(&w,&warm)==STATUS_DEVICE_BUSY);
            assert(w.ResetState==st && !requested && warmRestartCalls==0 && w3DrainCalls==0 && waitCalls==0 && w.W5Disabled==1);
        }
        w={}; w.Exit=1; w.W5Disabled=1; requested=false; warmRestartCalls=waitCalls=0;
        assert(EpiWarmRestartFromWorker(&w,&warm)==STATUS_DEVICE_BUSY && w.ResetState==EpiRunning && !requested && warmRestartCalls==0 && waitCalls==0);
        w={}; w.PofxCollapsed=true; w.W5Disabled=1; requested=false; warmRestartCalls=waitCalls=0;
        assert(EpiWarmRestartFromWorker(&w,&warm)==STATUS_DEVICE_BUSY && w.ResetState==EpiRunning && !requested && warmRestartCalls==0 && waitCalls==0);

        // 7) Concurrent EpiSuspendLiveGpu while worker is in EpiRestarting waits on WorkerIdle and then suspends cleanly.
        w={}; w.ResetState=EpiRestarting; idle=true; kept=late=false; requested=stuck=false;
        w3DrainCalls=w3ResetCalls=waitCalls=0; waitTarget=&w;
        onWaitHook=[](EPI_WDDM* target) {
            if (target->ResetState == EpiRestarting) { target->ResetState = EpiRunning; }
        };
        assert(EpiSuspendLiveGpu(&w)==STATUS_SUCCESS);
        assert(waitCalls==2 && w.ResetState==EpiSuspended && w3DrainCalls==1 && w3ResetCalls==1);
        onWaitHook=nullptr;
    }
    puts("W-3d/W-5a/W-7a/W-7b reset: all engine/adapter, timeout, retained owner, scoped ResetNodeMask, mixed-node, TDR warm recovery, live warm restart, worker auto-recovery and D3 suspend/resume cases passed");
}
