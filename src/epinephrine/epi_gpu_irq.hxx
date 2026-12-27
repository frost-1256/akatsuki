// SPDX-License-Identifier: MIT
#pragma once
#include "epi_w3b.hxx"
#define EPI_GPU_IRQ_BIT (1UL<<20) // CACHE_FLUSH_TS: a fence was written
// RBBM_INT_0_STATUS bits that end the session (GmuP1Live): 1 AHB error, 9 CP hardware error, 23 hang detected, 24 UCHE out of
// bounds. They are not unmasked, so they raise no interrupt themselves, but the ISR for bit 20 finds and clears them.
#define EPI_GPU_IRQ_FAULT_BITS ((1UL<<1)|(1UL<<9)|(1UL<<23)|(1UL<<24))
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
// Stops the ISR, then masks and clears the interrupt, both synchronized with the ISR. The GX registers are only touched if
// Live returns TRUE. Trace->KeepCx is set only if the synchronization failed: the ISR may then still use the mappings.
NTSTATUS EpiGpuIrqDisarm(EPI_GPU_IRQ_LIVE_FN Live,PVOID Ctx,EPI_GPU_IRQ_TRACE* Trace);
// GX is not accessible (any more): no later ISR call touches it. EpiGpuIrqDisarm is still required.
VOID EpiGpuIrqSuspend();
// Error bits that the ISR has seen and cleared since the last arm. *First: the whole status of the first such interrupt.
ULONG EpiGpuIrqFaultMask(ULONG* First=NULL);
VOID EpiGpuIrqSnapshot(EPI_GPU_IRQ_TRACE* Trace);
ULONG EpiGpuIrqExpectedMask();
// Poll for delivery after the CP fence drained. Failure always disarms.
NTSTATUS EpiGpuIrqWaitDelivery(EPI_GPU_IRQ_LIVE_FN Live,PVOID Ctx,EPI_GPU_IRQ_TRACE* Trace,ULONG Baseline);
// W-5 hardware GPU IRQ wakeup: arm before writing WPTR, wait after short spin, disarm on exit.
VOID EpiGpuIrqW5Arm();
VOID EpiGpuIrqW5Disarm();
VOID EpiGpuIrqW5Wait(ULONG TimeoutMs);
