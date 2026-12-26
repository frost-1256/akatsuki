// SPDX-License-Identifier: MIT
#pragma once
// Shared W-5a user-mode PM4 IB1 execution interface between the WDDM worker (epi_w5_worker.inc)
// and the GMU/CP owner (epi_w5_owner.inc).
//
// The WDDM worker validates that [IbVa, IbVa + IbDwords*4) is mapped in the submitting context's
// GpuMmu page table and cleans CPU cache lines for the IB pages before handing EPI_W5_JOB to the
// GPU owner. The GPU owner switches TTBR0 to RootPa | (ASID 2), enters CP_SET_PROTECTED_MODE(1),
// executes CP_INDIRECT_BUFFER(IbVa, IbDwords), exits protected mode, flushes CCU + UCHE, and
// restores + verifies the SMMU boot root before completing the request.

#define EPI_W5_MAX_IB_BYTES  65536UL
#define EPI_W5_MAX_IB_DWORDS (EPI_W5_MAX_IB_BYTES / 4UL)

struct EPI_W5_JOB {
    ULONGLONG RootPa;            // process GpuMmu L1 root PA (512-byte aligned, < 2^36)
    ULONGLONG IbVa;              // 4-byte aligned user GPU VA (< 2^36)
    ULONG     IbDwords;          // 1 .. EPI_W5_MAX_IB_DWORDS
    ULONG     SubmissionFenceId; // WDDM submission fence (diagnostic)
    ULONG     Flags;             // reserved (0)
    NTSTATUS  Status;            // worker: STATUS_PENDING; owner: result
    ULONG     GpuUs;             // owner execution time in microseconds
    ULONG     CpProtect;         // CP_PROTECT_STATUS snapshot on completion/failure
    ULONGLONG Reserved[3];       // 0
};
static_assert(sizeof(EPI_W5_JOB) == 64, "W-5a render IB job ABI");

// Time from publishing a job to its completion event, in microseconds. Bucket n counts times below edge n that are not
// below edge n - 1; the last bucket counts the rest.
#define EPI_W5_LATENCY_BUCKETS 32UL
static const ULONG EpiW5LatencyEdgeUs[EPI_W5_LATENCY_BUCKETS - 1] = {
    250, 500, 750, 1000, 1250, 1500, 1750, 2000, 2500, 3000, 3500, 4000, 5000, 6000, 7000, 8000,
    10000, 12000, 14000, 16000, 20000, 25000, 30000, 40000, 50000, 70000, 90000, 120000, 160000, 250000, 500000 };

// What a context's render work came to. Dropped is the only sign of a lost command buffer: its fence completes
// (see EpiWddmExecute). User mode reads it with EPI_ESCAPE_CONTEXT_STATUS.
struct EPI_RENDER_STATE {
    volatile LONG Dropped;     // command buffers that did not run, or not to the end
    volatile LONG LastStatus;  // NTSTATUS of the last one
};

struct EPI_W5_WORKER_TRACE {
    ULONG Version;     // 2
    ULONG Bytes;       // 176
    ULONG Jobs;        // render IB jobs submitted to GPU owner
    ULONG Good;        // render IB jobs succeeded
    ULONG Failed;      // render IB jobs failed on GPU
    ULONG Skipped;     // non-empty render submits skipped (closed/disabled/bad args)
    ULONG MapFail;     // IB VA validation/cache-clean failures
    ULONG Disabled;    // 1 after first GPU render failure (fail-closed for session)
    // Version 2
    ULONG NotOpen;     // non-empty render submits before the mailbox first opened (not in Skipped)
    ULONG LastDrop;    // NTSTATUS of the last render submit that did not run
    ULONG LatencyMaxUs;
    ULONG LatencyOver50Ms;
    ULONG Latency[EPI_W5_LATENCY_BUCKETS];
};
static_assert(sizeof(EPI_W5_WORKER_TRACE) == 176, "W-5a worker trace ABI");

struct GMU_W5_TRACE {
    ULONG     Version;       // 1
    ULONG     Bytes;         // 96
    ULONG     State;         // 0=off, 1=open, 2=closed
    ULONG     Stage;         // 0=init, 1=ib_submitted, 2=boot_restoring, 3=verified
    ULONG     Jobs;
    ULONG     Good;
    ULONG     Failed;
    ULONG     TotalDwords;
    ULONG     MaxUs;
    ULONG     Reserved0;
    ULONGLONG SumUs;
    NTSTATUS  LastStatus;
    ULONG     LastFenceId;
    ULONG     LastIbVaLow;
    ULONG     LastIbVaHigh;
    ULONG     LastIbDwords;
    ULONG     LastCpProtect;
    ULONG     LastCpHwFault;
    ULONG     LastCpInt;
    ULONG     LastIbRem;
    ULONG     LastFsr;
    ULONG     LastFaultLo;
    ULONG     LastFaultHi;
};
static_assert(sizeof(GMU_W5_TRACE) == 96, "W-5a owner diagnostic ABI");

struct GMU_W5_WORK {
    BOOLEAN      Enabled;
    BOOLEAN      Pending;
    BOOLEAN      Issued;
    ULONGLONG    Begin;
    EPI_W5_JOB   Job;
    GMU_W5_TRACE Trace;
};

// Mailbox owned by epi_w5_worker.inc; called by GMU owner at PASSIVE_LEVEL.
VOID    EpiW5Open(VOID);
BOOLEAN EpiW5Take(EPI_W5_JOB* Job);
BOOLEAN EpiW5Waiting(VOID); // a request that Take would return
VOID    EpiW5Complete(const EPI_W5_JOB* Job);
VOID    EpiW5StopAccepting(VOID);
VOID    EpiW5Close(VOID);
