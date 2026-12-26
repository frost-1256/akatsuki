# W-3a owner implementation (v129)

The DXGK/mailbox interface is `src/epinephrine/epi_w3.hxx` as defined in survey §9.21.96. The owner does not call DXGK or execute a render IB. The worker finishes the CPU work before publishing a job.

## Enable and lifecycle

- `EPI_GMU_PROBE2_W3A=0x2000`, full `EpiGpuProbe2=0x3FFF`, `EpiGpuProbe=0xBFFFFE80`, WDDM mode 1/2 and GpuMmu profile 2. `0x1FFF` keeps the existing W-2b path without W-3a.
- A private 4 KB NC region at IOVA `0x70300000` is allocated and mapped before SMMU Enable. It uses the existing boot root in TTBR0 and its TTBR1 alias `0xFFFFFFFF70300000`. Its data page starts at zero and is retained on failed SMMU teardown.
- After P-2 self-test and both existing mailboxes are ready, the owner calls `EpiW3Open` before signalling handover. Normal closure calls `EpiW3Close` only after SMMU Disable succeeds; pending jobs then receive the mailbox's cancellation result.
- `EpiGpuSessionWake` signals a static synchronization event. Its lifetime does not depend on the allocated session, so a publisher racing session reap cannot signal freed memory. The event is initialized before owner thread creation, automatically resets when consumed, and is a third wait object after Stop and Present. `EpiGpuSessionWaitRequest` returns 3 for this wake. Publication must precede wake, outside the mailbox lock, as in the DXGK implementation.
- The owner completes a failed taken W-3a job immediately, then stops the session. The worker can use its CPU fallback because no WDDM root/data was borrowed. The private page remains allocated until safe teardown. If teardown itself fails, diagnostic State is 4 and the fence allocation stays quarantined.

## Packet and ordering

The complete submission is five DWORDs:

```text
70460004  00000004  70300000  FFFFFFFF  Seq32
```

This is `CP_EVENT_WRITE`, `CACHE_FLUSH_TS`, without the IRQ bit. It writes the low 32-bit sequence to the NC fence page. No TTBR0 or CP base register is written.

The ring position is `(1363 + 9 * Submitted + W2Extra) % 4096`; the existing `W2Extra` now counts W-2b and W-3a words. A completed W-3a adds five. The owner serializes W-3a, W-2b, P-2 and heartbeat publications and supports the five-word packet straddling the ring end. The static fence page uses no allocations from the dynamic GPU heap.

Preflight requires a live idle CP at the expected cursor, boot TTBR0/TTBR1, the high CP bases, no masked CB0/CB1 fault indicators, and a fence equal to the last completed sequence. `Flags` and `Reserved` must be zero; `Kind` is 0/1/2. RootPa/Generation/SubmissionFenceId are diagnostic metadata only. Seq must increase and fit in 32 bits; before wrap the job fails and the worker falls back instead of reusing a stale value.

The owner polls every 20 microseconds, bounded at 100 ms from the first WPTR write. AHB publication retries retain the existing 2 ms bound. `GpuUs` records first observation of Seq using `KeQueryInterruptTimePrecise` (100 ns units rounded up to microseconds), so sub-millisecond work is not quantized to the scheduler tick. The owner also drains RPTR/WPTR/shadow to the target and checks idle before allowing reuse of the ring. Incorrect fence values, faults or changed FAR/FSYNR fail the job. Timeout reports the last page value and CP state. No per-job registry write/flush is on the normal completion path.

Heartbeat scheduling remains periodic during a stream of mailbox wakeups (about every 100 ms), rather than emitting a heartbeat after every fence or starving it indefinitely.

## Owner diagnostics

`GpuWddmFence` is a 432-byte REG_BINARY, version 1 (`GMU_W3_TRACE` in `epi_gmu.cxx`). It is saved at startup, periodically at roughly one second, on failure, and on closure. Failures and lifecycle endpoints flush the diagnostic key; ordinary periodic updates do not. Neither job completion nor `GpuUs` waits for registry persistence.

| Offset | Field |
| --- | --- |
| 0 / 4 | Version=1 / Bytes=432 |
| 8 / 12 | State / Checks |
| 16 / 20 | Fence IOVA low / high |
| 24 / 28 | Fence PA low / high |
| 32 / 36 / 40 / 44 | Jobs / Good / Failed / WakeJobs |
| 48 (8 bytes) | SumGpuUs |
| 56 / 60 | MaxGpuUs / last completed Seq32 |
| 64 / 128 | Last job / first failed job, each the agreed 64-byte EPI_W3_JOB |
| 192 (96 bytes) | CP snapshots, same layout as GpuWddmMmuCp; Done means the W-3 fence page value |
| 288 (120 bytes) | CB0/CB1/global fault snapshots, same layout as GpuWddmMmuFault |
| 408 / 412 | FenceBefore / FenceAfter |
| 416 / 420 / 424 | RingPos / RingTarget / Polls |
| 428 | Padding |

State: 0 requested, 1 open, 2 stopping, 3 detached/closed, 4 retained after failed teardown.

Checks: 1 preflight passed, 2 published, 4 Seq observed, 8 ring drained/idle, 16 fault checks passed. A successful job has `0x1F`. FirstBad starts with STATUS_NOT_FOUND. WakeJobs counts taken jobs on a wake return (3), not event signals; coalescing and job/timeout races can make it differ from Jobs without being an error.

Breadcrumb `0x2500` precedes opening W-3; `0x250F` follows completion of a failed job. Existing handover steps remain unchanged.

## Validation

Owner host tests cover the actual five-word packet and sequence, repeated jobs, ring wrap, no CP base writes or root switch, no dynamic heap use, duplicate/invalid/overflow sequences and flags, wrong fence, timeout, changed fault state, and owner-loop mailbox wake/heartbeat interleaving. Taken failures complete once before teardown. DXGK's separate `w3_test` covers worker fallback and mailbox cancellation.

ARM64 build/stack checks and host tests do not establish hardware latency. Real-device criteria remain those in survey §9.21.96: W3Jobs=W3Good, W3Fallback=0, average worker latency below 1 ms, no TDR, continued heartbeat, no SMMU faults, and KeepCx=0. This implementation does not add IRQ 332, concurrent submissions, GPU paging contents, TDR/reset, or render IBs.
