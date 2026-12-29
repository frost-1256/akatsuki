// SPDX-License-Identifier: MIT
#pragma once
// Primitive-only W-2b interface, shared by WDDM and the GPU owner thread.
// A job borrows resident WDDM tables/data until Complete or Close AFTER SMMU detach.
struct EPI_W2B_JOB {
    ULONGLONG RootPa, Generation, GpuVa;
    ULONG Pattern;
    NTSTATUS Status;
    ULONG Checks, Fsr, FarLow, FarHigh, Fsynr, Rptr, Wptr;
};
static_assert(sizeof(EPI_W2B_JOB)==64,"W-2b job/trace ABI");
// Checks: 1 preflight, 2 returned to boot TTBR0 and idle, 4 no fault bits or FAR/FSYNR changes,
// 8 WDDM CPU value matched (set by the WDDM worker). Require 15 for a write.
// GpuVa=0 denotes an ordered TLB-only transaction (no allocation write).
// Sticky for the lifetime of a quarantined owner. Never retire its outstanding DMA.
BOOLEAN EpiGpuQuarantined();
VOID EpiW2bOpen();
BOOLEAN EpiW2bTake(EPI_W2B_JOB* Job);
BOOLEAN EpiW2bWaiting(VOID); // a request that Take would return
VOID EpiW2bComplete(const EPI_W2B_JOB* Job);
VOID EpiW2bStopAccepting(); // never wakes or releases a borrowed root
VOID EpiW2bClose(); // after detach or after freezing the DMA queue

// Separate versioned diagnostic: keep the 64-byte job/WddmTrace ABI unchanged.
struct EPI_W2B_BANK_FAULT { ULONG Fsr,FarLow,FarHigh,Fsynr; };
struct EPI_W2B_FAULT_TRACE {
    ULONG Version,Bytes,BeforeValid,AfterValid; // valid bits: CB0=1, CB1=2, global=4
    EPI_W2B_BANK_FAULT Before[2],After[2];
    ULONG GlobalBefore[4],GlobalAfter[4];
    NTSTATUS BeforeStatus,AfterStatus;
};
static_assert(sizeof(EPI_W2B_FAULT_TRACE)==120,"W-2b raw fault snapshot ABI v1");
struct EPI_W2B_CP_STATE {
    ULONG Rptr,Wptr,Shadow,IbRemaining,RbbmStatus,Done,SqeCntl,BaseHigh[3];
};
struct EPI_W2B_CP_TRACE {
    ULONG Version,Bytes,BeforeValid,AfterValid; // bit0 RAM/cached pointers, bit1 live MMIO
    EPI_W2B_CP_STATE Before,After;
};
static_assert(sizeof(EPI_W2B_CP_TRACE)==96,"W-2b CP snapshot ABI v1");
