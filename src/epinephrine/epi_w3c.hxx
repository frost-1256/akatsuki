// SPDX-License-Identifier: MIT
#pragma once
// W-3c interface (G0_GPU_SURVEY section 9.21.98), shared by WDDM and the GPU owner thread.
// The WDDM paging worker hands one VIRTUAL_FILL / VIRTUAL_TRANSFER at a time to the CP (2D blit) and waits for it
// without a timeout: the job borrows the paging root and its pages, so the worker must not release them while the
// GPU may still reference them (the W-2b rule). The owner bounds execution (100 ms) and closes pending jobs after
// SMMU detach.
#define EPI_W3C_OP_FILL  1
#define EPI_W3C_OP_COPY  2
#define EPI_W3C_ENDPOINTS 4 // Open policy only; never a job opcode
struct EPI_W3C_JOB {
    ULONG Op;                      // worker: EPI_W3C_OP_*
    ULONG Flags;                   // worker: 0
    ULONGLONG RootPa, Generation;  // worker: paging root (segment 0 physical address, 512-byte aligned, < 2^36)
    ULONGLONG DstVa, SrcVa;        // worker: GPU VAs, 4-byte aligned; SrcVa 0 for FILL
    ULONGLONG Size;                // worker: bytes, a multiple of 4, >= 4 KB; source and destination never overlap
    ULONG Pattern;                 // worker: FILL only (32-bit pattern)
    NTSTATUS Status;               // worker: STATUS_PENDING; owner: result
    ULONG GpuUs;                   // owner: first WPTR write to completion
    ULONG Reserved;                // 0
};
static_assert(sizeof(EPI_W3C_JOB)==64,"W-3c job/trace ABI");
// Open: GPU owner, with the accepted ops as a mask of EPI_W3C_OP_* (1 = FILL, 2 = COPY). Take/Complete: GPU owner,
// one job at a time; Complete is ignored unless a job was taken. Close: only after no GPU reference to a borrowed root
// can remain (after SMMU detach); a waiting job, taken or not, completes with STATUS_CANCELLED. The worker calls
// EpiGpuSessionWake (epi_w3.hxx) at PASSIVE_LEVEL after publishing a job, outside any lock.
VOID EpiW3cOpen(ULONG Ops);
BOOLEAN EpiW3cTake(EPI_W3C_JOB* Job);
BOOLEAN EpiW3cWaiting(VOID); // a request that Take would return
VOID EpiW3cComplete(const EPI_W3C_JOB* Job);
VOID EpiW3cStopAccepting(); // pending request stays pinned until detach
VOID EpiW3cClose();
