# A-1 timing revision (v133)

The current source passes a NEW Begin to GmuA1FrameWait immediately before each
frame's WPTR publication. Coarse GmuG2Guard/progress registry writes happen BEFORE
that timestamp. It already has a per-frame 100 ms limit, not a 100 ms limit for
all 241 frames. The intentional 16 ms pacing alone takes 3.84 s before the last
frame observation. Therefore the reported v132a failure does not establish that
registry flush time spent the frame wait budget; its device cause remains
unconfirmed without per-frame timing evidence.

## Change

- Keep the 100 ms limit per publication, including AHB fenced-write acceptance
  and retries. No whole-run timeout is added; progress flushes and pacing stay
  outside the next frame's deadline.
- Use KeQueryInterruptTimePrecise for publication, deadline and timing samples.
- Check existing GPU error conditions, then the EXACT existing completion
  predicate, then timeout if still incomplete. A completed fence observed after
  owner-thread descheduling wins over the expired timer. A GPU error still wins
  over both completion and timeout. An incomplete fence still fails with
  STATUS_IO_TIMEOUT / Cp.Reason=16 at 100 ms.
- All acceptance checks remain unchanged: 241 completed frames, data[25]
  0xA10000F0, RPTR=WPTR=shadow=2278, final CP/GX idle, original pixel/sentinel/
  fault checks, and exact framebuffer restore. Registry progress writes still
  flush, preserving durable breadcrumbs.

A late observation does not reveal the actual instant the GPU wrote its fence.
The new timing measures owner-observed wall time, including descheduling; it
must not be interpreted as GPU execution latency.

## Diagnostic ABI

GpuGmuA1 stays 464 bytes. Existing FenceMaxUs/FenceTotalUs now use the precise
clock. ElapsedMs is also captured on frame-loop failure before publication
(e.g. a slow failed progress write), and starts at zero if no frame ran.

New EpiDiag/GpuGmuA1Timing is REG_BINARY, version 1, 36 bytes, all ULONG:

| Offset | Field | Meaning |
|---:|---|---|
| 0,4 | Version, Bytes | 1, 36 |
| 8 | FrameLimitUs | 100000 |
| 12 | Frame | Current/last frame, zero-based; FFFFFFFF before the loop |
| 16 | ElapsedUs | First WPTR publication through last wait return or frame-loop failure |
| 20 | FrameWaitUs | Current frame Begin through wait return; 0 if not published |
| 24 | FrameMaxWaitUs | Maximum publication-to-wait-return interval, including failures |
| 28 | FailFrame | Frame-loop failure index, or FFFFFFFF |
| 32 | Timeouts | Count of frame-loop Cp.Reason=16 failures |

ElapsedUs includes intervening 16 ms pacing and registry writes/flushes. The
initial progress write before frame 0, final pacing after the last frame,
post-loop diagnostics, hold and restore are excluded from the normal run value.
A pause failure includes time spent in the failed pause. FrameWaitUs excludes
registry progress. Times round up to microseconds and saturate at FFFFFFFF.

The value is reset at A-1 entry and saved on return after cleanup; boot also
clears it with the original A-1 trace. A failure before entering the frame loop
therefore leaves the initial frame markers/times rather than stale prior data.
A post-loop validation/restore failure leaves FailFrame=FFFFFFFF; the main A-1
status and Cp.Reason identify that failure stage.

## Host verification

Production-source host tests passed for:

- 200 ms per coarse progress write (over 3 s cumulative), successful 241-frame
  run, max frame wait still 200 us; no global 100 ms/1 s cutoff.
- Owner resuming after 150 ms at frame 160 with its fence already complete:
  all original final checks pass; maximum observed wait records 150000 us.
- Completion exactly at 100 ms succeeds; an incomplete 100.1 ms frame times out
  at 100 ms and stops further publication.
- Real frame-160 stall with slow progress writes: ElapsedUs=3092000,
  FrameWaitUs=FrameMaxWaitUs=100000, FailFrame=160, Timeouts=1, framebuffer restored.
- Slow failed progress write before frame 16: current wait 0, maximum wait 200 us,
  elapsed 459200 us, no false fence-timeout count.
- Late completed fence with an interrupt error: fails with Reason=14, preserving
  error precedence. Diagnostic persistence, ABI size, rounding and saturation
  are checked; existing A-1 error/restore and other GPU-stage cases still pass.

All four suites in tools/smmu_test/build.cmd H passed. ARM64 Release
20.0.2.133 built with zero compiler warnings/errors. Linked-image stack check:
PASS, 485 functions, maximum frame 1904 bytes (EpiGpuProbeRun). ISR residency
check passed: EpiGpuIsr and ready/arm/disarm callbacks in .text$mn, shared state
in .bss. All 7 stack parser regressions passed. Evidence: build/build.log and
build/Release/Epinephrine.map.

No real-device operation, reboot, deployment or driver restart was performed.
