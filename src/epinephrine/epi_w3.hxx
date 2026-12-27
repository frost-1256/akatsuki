// SPDX-License-Identifier: MIT
#pragma once
// Primitive-only W-3a interface (G0_GPU_SURVEY section 9.21.96), shared by WDDM and the GPU owner thread.
// The WDDM worker has already done the submission's work on the CPU; the job asks the CP to write Seq to the
// owner's fence page. A W-3a job lends no WDDM root or data to the GPU (paging stays on the boot root, render
// and present carry no IB), so the worker may stop waiting after a timeout. W-5 (render IBs) must return to the
// W-2b rule of waiting until detach.
#define EPI_W3_KIND_PAGING   0
#define EPI_W3_KIND_RENDER   1
#define EPI_W3_KIND_PRESENT  2
#define EPI_W3_FLAG_ROOT     1   // switch TTBR0 to RootPa around the job (never set in W-3a)
struct EPI_W3_JOB {
    ULONGLONG Seq;                 // worker: 1, 2, ... (the CP writes its low 32 bits)
    ULONGLONG RootPa, Generation;  // worker: context root, recorded only in W-3a
    ULONG SubmissionFenceId;       // worker
    ULONG Kind;                    // worker: EPI_W3_KIND_*
    ULONG Flags;                   // worker: EPI_W3_FLAG_*
    NTSTATUS Status;               // worker: STATUS_PENDING; owner: result
    ULONG FenceSeen;               // owner: last fence page value read
    ULONG Rptr, Wptr;              // owner: at completion, or the last values read on failure
    ULONG GpuUs;                   // owner: from the WPTR write to seeing the fence
    ULONGLONG Reserved;            // 0
};
static_assert(sizeof(EPI_W3_JOB)==64,"W-3a job/trace ABI");
// Priority of the two threads that every submission passes through (WDDM worker, GPU owner), from EpiGpuThreadBoost
// in Device Parameters: 0 = unchanged, 9..15 = that priority, anything else = 13. Never 16 or more: a realtime thread that polls
// the GPU keeps system worker threads (12, 13) off its processor for as long as it does.
#define EPI_GPU_THREAD_PRIORITY 13UL
static __forceinline ULONG EpiGpuThreadPriority(ULONG Setting)
{
    if (Setting==0) { return 0; }
    return (Setting>=9 && Setting<=15) ? Setting : EPI_GPU_THREAD_PRIORITY;
}
// Same shape as W-2b (epi_w2b.hxx). Open/Close: GPU owner. Take/Complete: GPU owner. One job at a time.
VOID EpiW3Open();
BOOLEAN EpiW3Take(EPI_W3_JOB* Job);
VOID EpiW3Complete(const EPI_W3_JOB* Job);
VOID EpiW3Close(); // after GPU detach; a waiting job completes with STATUS_CANCELLED
// Implemented on the GPU owner side: wakes the owner loop. The WDDM worker calls it at PASSIVE_LEVEL after
// publishing a job, outside any lock.
VOID EpiGpuSessionWake();
