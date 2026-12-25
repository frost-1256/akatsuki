// SPDX-License-Identifier: MIT
// Deterministic injection at the reset boundaries. No kernel or hardware access.
#include <cassert>
#include <cstdio>
#include <cstring>
#define RtlZeroMemory(p,n) std::memset(p,0,n)
using LONG=long; using UINT=unsigned; using KIRQL=int; using NTSTATUS=long;
constexpr int Executive=0,KernelMode=0,FALSE=0;
constexpr LONG STATUS_SUCCESS=0, STATUS_DEVICE_NOT_READY=-1, STATUS_DEVICE_BUSY=-2, STATUS_IO_TIMEOUT=-3;
struct LARGE_INTEGER { long long QuadPart; };
struct EPI_WDDM {
    int QueueLock, Queue, Free, WorkerIdle, WorkEvent;
    LONG ResetState, LastDoneFence, LastSubmitFence;
    UINT ResetEpoch;
    int PagingStore;
    bool PreemptPending;
};
#define EPI_T(w,x) ((w)->x)
static bool locked, requested, kept, stuck, late, idle;
static int canceled;
static void KeAcquireSpinLock(int*,int* i){assert(!locked);locked=true;*i=2;}
static void KeReleaseSpinLock(int*,int i){assert(locked && i==2);locked=false;}
static bool IsListEmpty(int* n){assert(locked);return !*n;}
static int RemoveHeadList(int* n){assert(*n);return --*n;}
static void InsertTailList(int* n,int){++*n;}
static LONG InterlockedCompareExchange(LONG* v,LONG x,LONG old){LONG a=*v;if(a==old)*v=x;return a;}
static void InterlockedExchange(LONG* v,LONG x){*v=x;}
static void KeSetEvent(int* v,int,int){++*v;}
static void EpiGpuSessionRequestStop(int cause){assert(!locked && cause==4);requested=true;}
static void EpiW3bCancel(){assert(!locked && requested);++canceled;}
static bool EpiW3InFlight(){return late;}
static void EpiGpuSessionStop(int cause){assert(!locked && cause==4 && requested && idle);stuck=kept;}
static bool EpiGpuSessionQuiesced(){return !stuck;}
static LONG KeWaitForSingleObject(int*,int,int,int,LARGE_INTEGER* timeout)
{
    assert(!locked && requested && timeout->QuadPart<0);
    return idle ? 0 : 258; // positive STATUS_TIMEOUT
}
#include "../../src/epinephrine/wddm/reset.inc"
int main()
{
    for(unsigned i=0;i<16;i++) {
        EPI_WDDM w={}; w.PagingStore=1; w.Queue=3; w.PreemptPending=true; w.LastSubmitFence=73;
        UINT aborted=99; bool engine=(i&1)!=0; idle=(i&2)==0; kept=(i&4)!=0; late=(i&8)!=0;
        requested=stuck=false; canceled=0;
        assert(EpiResumeCpu(&w)==STATUS_DEVICE_NOT_READY);
        LONG rc=EpiResetAdapter(&w,engine?&aborted:nullptr);
        assert(!locked && requested && w.ResetEpoch==1 && !w.Queue && w.Free==3 && !w.PreemptPending);
        assert(w.PagingStore==int(!idle || kept || late));
        if(!idle || kept || late) {
            assert(rc<0 && w.ResetState==EpiResetFailed && !w.WorkEvent && aborted==99);
            assert(EpiResumeCpu(&w)==STATUS_DEVICE_NOT_READY);
            if(engine) {
                assert(EpiResetAdapter(&w,&aborted)==STATUS_DEVICE_BUSY);
                idle=true; late=kept=false;
                assert(EpiResetAdapter(&w,nullptr)==0 && w.ResetEpoch==2);
                assert(EpiResumeCpu(&w)==0);
            }
        } else {
            assert(!rc && canceled==1);
            if(engine) { assert(aborted==73 && w.LastDoneFence==73); }
            else { assert(!w.WorkEvent && w.ResetState==EpiAwaitRestart && EpiResumeCpu(&w)==0); }
            assert(w.WorkEvent==1 && !w.ResetState && EpiResumeCpu(&w)<0);
        }
    }
    puts("W-3d reset: 16 engine/adapter, timeout, retained owner and stale fence cases passed");
}
