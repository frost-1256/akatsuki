// SPDX-License-Identifier: MIT
#pragma once
#include "epi_w3b.hxx"
#define EPI_GPU_IRQ_BIT (1UL<<20)
#define EPI_GPU_IRQ_STORM_LIMIT 32
struct EPI_GPU_IRQ_TRACE {
    ULONG Version,Bytes,ArmAttempts;
    NTSTATUS ArmStatus,DisarmStatus,TrialStatus;
    ULONG StatusBefore,UnmaskedBefore,StatusAfter,UnmaskedAfter,MaskReadback;
    ULONG Marker,MarkerSeen,RingPos,RingTarget,TrialIssued,TrialDone;
    ULONG Isrs,StormTrips,Streak,LastInt0,AfterClear,Armed;
    ULONGLONG SubmittedAt,FirstIsrAt;
    ULONG FirstIsrUs,KeepCx;
};
static_assert(sizeof(EPI_GPU_IRQ_TRACE)==120,"W-3b-0 owner trace ABI v1");
typedef BOOLEAN (*EPI_GPU_IRQ_LIVE_FN)(PVOID);
NTSTATUS EpiGpuIrqTryArm(volatile ULONG* Gpu,volatile ULONG* Fence,volatile ULONG* Unmasked,
                         EPI_GPU_IRQ_LIVE_FN Live,PVOID Ctx,EPI_GPU_IRQ_TRACE* Trace);
NTSTATUS EpiGpuIrqDisarm(EPI_GPU_IRQ_TRACE* Trace);
VOID EpiGpuIrqSnapshot(EPI_GPU_IRQ_TRACE* Trace);
ULONG EpiGpuIrqExpectedMask();
// Poll for delivery after the CP fence drained. Failure always masks/clears/disarms.
NTSTATUS EpiGpuIrqWaitDelivery(EPI_GPU_IRQ_TRACE* Trace,ULONG Baseline);
// W-5 hardware GPU IRQ wakeup: arm before writing WPTR, wait after short spin, disarm on exit.
VOID EpiGpuIrqW5Arm();
VOID EpiGpuIrqW5Disarm();
VOID EpiGpuIrqW5Wait(ULONG TimeoutMs);
