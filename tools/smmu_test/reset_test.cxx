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
constexpr LONG STATUS_SUCCESS=0, STATUS_DEVICE_NOT_READY=-1, STATUS_DEVICE_BUSY=-2, STATUS_IO_TIMEOUT=-3, STATUS_INVALID_PARAMETER=-4;
struct LARGE_INTEGER { long long QuadPart; };
struct EPI_WDDM {
    int QueueLock, Queue[EPI_WDDM_NODES], Free, WorkerIdle, WorkEvent;
    LONG ResetState, ResetNodeMask, LastDoneFence[EPI_WDDM_NODES], LastSubmitFenceNode[EPI_WDDM_NODES];
    UINT ResetEpoch[EPI_WDDM_NODES];
    int PagingStore;
    bool PreemptPending[EPI_WDDM_NODES];
};
#define EPI_T(w,x) ((w)->x)
static bool locked, requested, kept, stuck, late, idle;
static int canceled;
static LONG seenMaskAtWait = 0;
static EPI_WDDM* waitTarget = nullptr;
static void KeAcquireSpinLock(int*,int* i){assert(!locked);locked=true;*i=2;}
static void KeReleaseSpinLock(int*,int i){assert(locked && i==2);locked=false;}
static void InterlockedExchange(LONG* v,LONG x){*v=x;}
static void KeSetEvent(int* v,int,int){++*v;}
static void EpiGpuSessionRequestStop(int cause){assert(!locked && cause==4);requested=true;}
static void EpiW3bCancel(){assert(!locked && requested);++canceled;}
static bool EpiW3InFlight(){return late;}
static void EpiGpuSessionStop(int cause){assert(!locked && cause==4 && requested && idle);stuck=kept;}
static bool EpiGpuSessionQuiesced(){return !stuck;}
static LONG KeWaitForSingleObject(int*,int,int,int,LARGE_INTEGER* timeout)
{
    assert(!locked && timeout->QuadPart<0);
    if (waitTarget) { seenMaskAtWait = waitTarget->ResetNodeMask; }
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
#define EPI_RESET_DRAIN_NODE(W, AllNodes, Node) TestDrainNode((W), (AllNodes), (Node))
#include "../../src/epinephrine/wddm/reset.inc"
int main()
{
    for(unsigned i=0;i<16;i++) {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=2; w.Queue[1]=1; w.PreemptPending[0]=true; w.PreemptPending[1]=true;
        w.LastSubmitFenceNode[0]=73; w.LastSubmitFenceNode[1]=19;
        UINT aborted=99; bool engine=(i&1)!=0; idle=(i&2)==0; kept=(i&4)!=0; late=(i&8)!=0;
        requested=stuck=false; canceled=0; seenMaskAtWait=-1; waitTarget=&w;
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
            assert(rc<0 && w.ResetState==EpiResetFailed && !w.WorkEvent && aborted==99);
            assert(EpiResumeCpu(&w)==STATUS_DEVICE_NOT_READY);
            if(engine) {
                assert(EpiResetAdapter(&w,&aborted)==STATUS_DEVICE_BUSY);
                idle=true; late=kept=false;
                assert(EpiResetAdapter(&w,nullptr)==0 && w.ResetEpoch[0]==2 && w.ResetEpoch[1]==1 && !w.Queue[1] && w.Free==3);
                assert(seenMaskAtWait==3 && w.ResetNodeMask==3);
                assert(EpiResumeCpu(&w)==0 && w.ResetNodeMask==0);
            }
        } else {
            assert(!rc && canceled==1);
            if(engine) { assert(aborted==73 && w.LastDoneFence[0]==73 && w.LastDoneFence[1]==0 && w.ResetNodeMask==0); }
            else { assert(!w.WorkEvent && w.ResetState==EpiAwaitRestart && w.ResetNodeMask==3 && EpiResumeCpu(&w)==0 && w.ResetNodeMask==0); }
            assert(w.WorkEvent==1 && !w.ResetState && EpiResumeCpu(&w)<0);
        }
    }
    // Mixed-node: Node 1 engine reset must preserve Node 0 queue, PreemptPending, PagingStore, never stop the GPU,
    // and only suppress Node 1 notifications (ResetNodeMask == 2, leaving Node 0 ISR/worker notifications unblocked).
    {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue[0]=4; w.Queue[1]=2;
        w.PreemptPending[0]=true; w.PreemptPending[1]=true;
        w.LastSubmitFenceNode[0]=73; w.LastSubmitFenceNode[1]=19;
        UINT aborted=0; idle=true; kept=late=false; requested=stuck=false; canceled=0; seenMaskAtWait=-1; waitTarget=&w;
        assert(EpiResetAdapter(&w,&aborted,EPI_WDDM_NODES)==STATUS_INVALID_PARAMETER);
        assert(EpiResetAdapter(&w,&aborted,1)==0 && aborted==19 && w.LastDoneFence[1]==19);
        assert(seenMaskAtWait==2 && w.ResetNodeMask==0);
        assert(!requested && canceled==0 && w.PagingStore==1);
        assert(w.Queue[0]==4 && w.Queue[1]==0 && w.Free==2);
        assert(w.PreemptPending[0] && !w.PreemptPending[1]);
        assert(w.ResetEpoch[0]==0 && w.ResetEpoch[1]==1 && w.LastDoneFence[0]==0);
    }
    puts("W-3d reset: 16 engine/adapter, timeout, retained owner, scoped ResetNodeMask, mixed-node and stale fence cases passed");
}
