// SPDX-License-Identifier: MIT
#pragma once
// Shared W-4a GPU 2D-blit scanout interface between the WDDM scanout worker (epi_w4a_worker.inc)
// and the GMU/CP owner (epi_w4a_owner.inc). Boot root (ASID1) only:
//   src = EPI_W4A_VIDMEM_IOVA + SrcOffset  (VidMem mapped read-only in SMMU)
//   dst = GMU_P2_FB_IOVA (0x72000000)      (UEFI framebuffer PA 0xE1000000, already mapped RW)

#define EPI_W4A_VIDMEM_IOVA 0x80000000UL

struct EPI_W4A_JOB {
    ULONG    SrcOffset; // byte offset inside VidMem (4-byte aligned)
    ULONG    Bytes;     // linear bytes to copy (1080 * 2400 * 4 = 10,368,000)
    ULONG    Width;     // pixels (1080)
    ULONG    Height;    // rows (2400)
    ULONG    SrcPitch;  // bytes per row (4320)
    ULONG    DstPitch;  // bytes per row (4320)
    NTSTATUS Status;
    ULONG    GpuUs;
};
static_assert(sizeof(EPI_W4A_JOB) == 32, "W-4a scanout job ABI");

struct EPI_W4A_WORKER_TRACE {
    ULONG Version;     // 1
    ULONG Bytes;       // 32
    ULONG Jobs;        // GPU scanout jobs submitted
    ULONG Good;        // GPU scanout jobs completed and sample-verified
    ULONG CpuFallback; // scanouts handled by CPU after W-4a ever opened
    ULONG Redo;        // GPU scanout failures or mismatches redone by CPU
    ULONG VerifyFail;  // sample pixel mismatches
    ULONG Disabled;    // 1 after first GPU failure/mismatch
};
static_assert(sizeof(EPI_W4A_WORKER_TRACE) == 32, "W-4a worker trace ABI");

struct GMU_W4A_TRACE {
    ULONG     Version;      // 1
    ULONG     Bytes;        // 64
    ULONG     State;        // 0=off, 1=open, 2=closed
    ULONG     VidMemIova;   // EPI_W4A_VIDMEM_IOVA when planned
    ULONG     VidMemSize;
    ULONG     VidMemPaLow;
    ULONG     VidMemPaHigh;
    ULONG     Jobs;
    ULONG     Good;
    ULONG     Failed;
    ULONG     Blits;
    ULONG     MaxUs;
    ULONGLONG SumUs;
    NTSTATUS  LastStatus;
    ULONG     LastOffset;
};
static_assert(sizeof(GMU_W4A_TRACE) == 64, "W-4a scanout diagnostic ABI");

struct GMU_W4A_WORK {
    BOOLEAN       Enabled;
    BOOLEAN       Pending;
    BOOLEAN       Issued;
    ULONG         VidMemSize;
    ULONGLONG     VidMemPa;
    ULONGLONG     Begin;
    EPI_W4A_JOB   Job;
    GMU_W4A_TRACE Trace;
};

// Mailbox owned by epi_w4a_worker.inc; called by GMU owner at PASSIVE_LEVEL.
VOID    EpiW4aOpen(ULONG VidMemSize);
BOOLEAN EpiW4aTake(EPI_W4A_JOB* Job);
BOOLEAN EpiW4aWaiting(VOID); // a request that Take would return
VOID    EpiW4aComplete(const EPI_W4A_JOB* Job);
VOID    EpiW4aStopAccepting(VOID);
VOID    EpiW4aClose(VOID);
