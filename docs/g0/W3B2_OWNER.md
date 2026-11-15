# W-3b-2 owner (v132)

`EPI_GMU_PROBE2_W3B2=0x10000`, full `EpiGpuProbe2=0x1FFFF`.
Bit16 requires W-3b-1 and its existing prerequisite chain. Without bit16 the
owner keeps the v131 single-job path, packet form, watchdog and diagnostic ABIs.
The supplied DXGK ring implementation is used through the existing
`EpiW3Open/Take/Complete/Close` interface; no DXGK source changes are required.

## Pipeline

`epi_w3_pipeline.inc`, included by `epi_gmu.cxx`, implements owner-only state:
eight copied jobs with individual submission times, a FIFO head/count, and
independent tracking of command words. This state is allocated in GMU_TEST's
nonpaged pool allocation, not on the kernel stack. The ISR does not access it.

After the W-3b-0 arm/trial succeeds, the owner repeatedly calls Take and posts
up to eight jobs per turn without waiting for earlier fences. It can append
while CP is consuming the preceding packet. Every job uses the existing IRQ
packet:

```
70460004 80000004 70300000 FFFFFFFF <Seq32>
```

Seq must be exactly LastSeq+1, starting at 1. CPU-drained jobs returned by Take
are posted normally, without skipping or changing their Seq. A job copy and its
five command words are reserved before WPTR publication, including on an AHB
acceptance failure. A batch is bounded even when the worker/ISR recycles slots
immediately, so watchdog service gets another turn.

Each owner wake samples DWORD0 once and retires every copied job with Seq at or
below it. The next oldest job keeps its own original submission deadline:
new submissions and partial progress never restart that timer. If DWORD0 has
not reached the oldest Seq at 100 ms, the owner fails with STATUS_IO_TIMEOUT.
Timer wakes remain 10 ms while jobs or command words are outstanding. There is
no per-job completion wait and no success Complete; actual DXGK completion stays
with ISR/DPC. Out-of-window or backwards fence values fail rather than being
accepted as cumulative completion. Seq32 wrap is rejected, as in v131.

## Ring space and other users

Free command space depends on both CP RPTR and the NC shadow, independently of
fence progress. The accounting head advances only by the smaller forward delta
of those two pointers. Deltas beyond the produced words are rejected. One of
the 4096 words is always left unused; five free words are required BEFORE Take.
A full ring therefore defers Take and never drops a taken job or overwrites
unconsumed commands. Packets wrap modulo 4096. A 100 ms lack of drain progress
(or a stuck CP after the fence) is recorded separately from the fence watchdog.

Heartbeat/W-2b/P-2 packet formats are unchanged. The implementation runs those
existing synchronous paths between batches, once the outstanding jobs, RPTR,
shadow and CP idle checks permit it; it does not splice them into an active
batch. Their cursor changes are rebased before the next batch. A P-2 wake seen
while a batch is busy is retained. A legacy path failure cannot be overwritten
by a later pipeline submission. The existing W-3b-0 trial still writes DWORD1;
W-3 sequences and ISR Result.FenceSeq still use DWORD0.

## Failure and stop

On failure, leave the owner loop, then MASK=0 -> CLEAR -> synchronized disarm.
Only after successful disarm call Complete ONCE, with a copied failed job and
its failing Status. Watchdog failures select the oldest remaining job; input
validation failures select the rejected taken job. Other queued jobs receive no
Complete: DXGK drains/reports them through the CPU engine and disables W-3.
If disarm cannot establish safety, the existing KeepCx quarantine retains all
maps/power/state and does not issue an unsynchronized failure Complete.

A normal stop/D3 sends no per-job Complete. After disarm and safe detach, the
existing Close call drains the DXGK queue, including jobs still on the GPU.
CPU-drained-but-not-yet-taken jobs remain valid inputs until the session stops.

## Diagnostics

Existing GpuWddmFence (432 bytes), GpuWddmIrq (120 bytes), and GpuWddmIrqFence
(32 bytes) ABIs remain unchanged. The latter's Pending stays boolean; its
IrqFences counts job packets posted, excluding the W-3b-0 trial.

New `EpiDiag/GpuWddmIrqQueue`: REG_BINARY, version 1, 52 bytes, ULONG fields:

| Offset | Field | Meaning |
|---:|---|---|
| 0,4 | Version, Bytes | 1, 52 |
| 8 | MaxInFlight | Maximum owner jobs posted but not yet observed complete (at most 8) |
| 12 | InFlight | Jobs still outstanding at the last observation |
| 16 | Watchdogs | Oldest-job fence deadline failures |
| 20 | LastSeq | Last IRQ job sequence posted |
| 24 | FenceSeen | Last DWORD0 value observed |
| 28,32 | RingHead, RingTail | Conservative consumed position and software write cursor |
| 36 | RingUsed | Command words still reserved |
| 40 | MaxRingUsed | Largest command reservation |
| 44 | RingWaits | Attempts deferred for fewer than five free words |
| 48 | DrainTimeouts | Command/shadow/idle drain deadline failures |

Diagnostics are written at existing arm/trial, periodic and disarm points.
Failures additionally update GpuWddmFence Last/FirstBad. InFlight/RingUsed on
failure or stop describe the outstanding GPU state before teardown, not the
DXGK queue after CPU drain. Owner Good/IrqFences may include jobs that DXGK
already CPU-drained; use WddmTrace for actual ISR reports and CPU drain counts.

## Verification (host only)

- `cmd /c tools\smmu_test\build.cmd H`: all four suites passed, including the
  supplied DXGK ring tests, v131 owner tests, and new W-3b-2 owner cases.
- New cases: eight deferred CP packets, normal/wrapping positions, partial and
  cumulative fence progress, oldest deadline after new posts, 4095 reserved
  words with delayed shadow, no Take/no overwrite when full, resume after drain,
  pinned shadow/busy CP timeout, malformed Seq/fence, three successive batches,
  CPU drain before Take with no Seq gaps, one failure Complete after disarm,
  stop with eight outstanding jobs (Close only), empty startup, P-2 between
  batches, and P-2 failure without further IRQ submissions.
- `tools\build_epinephrine.ps1`: ARM64 Release 20.0.2.132 passed with no build
  warnings/errors; stack_check=PASS, 485 functions, maximum frame 1904 bytes
  (EpiGpuProbeRun). Map checks: EpiGpuIsr and synchronize callbacks in .text$mn;
  g_EpiGpuIrqState in .bss. Evidence: build/build.log and
  build/Release/Epinephrine.map.
- `tools\check_stack_test.ps1`: all 7 parser regression cases passed.

No deployment, reboot, driver restart or other real-device operation was run.
