# W-3b-1 owner (v131)

W-3b-0 plus `EPI_GMU_PROBE2_W3B1=0x8000`, full Probe2 `0xFFFF`.
The existing exact prerequisite sets remain valid; bit15 requires bit14/W-3b-0.
WDDM mode 1/2, GpuMmu profile 2 and Probe=0xBFFFFE80 remain required.

## Submission and completion

Only the W-3 job packet changes to:

```
70460004 80000004 70300000 FFFFFFFF <Seq32>
```

Heartbeat, W-2b, P-2 and the W-3b-0 trial retain their existing packets. The trial
still targets DWORD1; W-3 job sequences and ISR Result.FenceSeq use DWORD0.

The owner does not take IRQ jobs until W-3b-0 arm and trial succeed. It validates
the existing boot root/bases, idle cursor, prior Seq and fault snapshots, copies
the job into owner state, writes the five ring words and advances WPTR. Only the
existing AHB write-acceptance check remains in the submission path. There is no
fence completion wait loop or successful EpiW3Complete call. ISR/DPC completes
the mailbox request independently, including when CP completes before the owner
returns from its WPTR write. W-3a without bit15 retains polling.

The owner loop uses 10 ms timer waits while a job is outstanding. Each wake
performs one watchdog observation: DWORD0 must reach Seq within 100 ms. This
service does not notify DXGK or wake the worker. A next-job publication can wake
the owner immediately; no artificial 10 ms wait is inserted before taking it.
Normal timer scheduling can delay the observation of a deadline.

The owner also checks RPTR/WPTR/shadow and idle before reusing the serial ring.
If the event write precedes RPTR, it returns to the loop rather than spinning.
An independent 100 ms drain bound handles a fence that wrote but never drained.
The shared cursor reserves +5 when posted. Subsequent W-3/W-2/P-2/heartbeat work
cannot reuse those words until drain is observed. Heartbeats run when due before
taking another IRQ job so a stream of job wakes does not starve them. A P-2 wake
seen during pending work is remembered until the ring is available.

After successful drain and post-fault validation, the owner updates its private
job statistics; it never completes the worker from a fence observation. A fence
that writes without delivering an IRQ therefore does not silently turn into an
owner polling completion: the existing DXGK worker timeout/fallback remains in
charge. `GpuUs` stays zero for these owner copies; WddmTrace ISR timing measures
submission-to-IRQ latency rather than watchdog scheduling delay. `Polls` is zero.

Watchdog/error paths leave through the existing mask=0 -> CLEAR -> synchronized
disarm sequence before failure Complete, GX shutdown or unmap. A failed disarm
retains the existing KeepCx quarantine and defers request release to the safe
mailbox cancellation path. A normal stop/D3 with an outstanding job disarms and
uses the existing Close-after-detach cancellation. The production ISR and its
nonpaged state are unchanged from W-3b-0.

## Diagnostics

The existing `GpuWddmFence` (432 bytes) and `GpuWddmIrq` (120 bytes) ABIs remain
unchanged. New `EpiDiag/GpuWddmIrqFence` is REG_BINARY, 32 bytes, version 1:

| Offset | ULONG field | Meaning |
|---:|---|---|
| 0 | Version | 1 |
| 4 | Bytes | 32 |
| 8 | IrqFences | W-3 IRQ event packets posted, excluding the trial |
| 12 | Watchdogs | 100 ms deadline failures with DWORD0 still at prior Seq |
| 16 | LastSeq | Last W-3 IRQ Seq posted |
| 20 | FenceSeen | Latest DWORD0 observation |
| 24 | Pending | Owner copy still pending observation/drain (also retained on failure/stop) |
| 28 | DrainTimeouts | Seq written but packet did not drain within 100 ms |

Unknown/corrupt fence values fail immediately rather than increment Watchdogs.
The owner Good count reflects validated fence/drain observations; DXGK
W3bIrqFences records actual ISR completion. These are different measurements.
Diagnostics are saved with the existing arm/trial, periodic and disarm records;
owner fence failure also updates Last/FirstBad. No DIRQL registry calls are added.

## Verification

`cmd /c tools\smmu_test\build.cmd H` runs all SMMU/GMU/mailbox/ISR suites.
Owner cases exercise opt-in validation, normal/wrapping IRQ packets, submission
return before completion (including a hung CP), exact 100 ms watchdog boundary,
late RPTR, ISR/DPC-before-owner-return, sequential jobs, NOT_READY before arm,
missing IRQ with a written fence, failure completion after disarm, pending stop
cancellation, and unchanged W-3a/trial/heartbeat peers. The DXGK-side mailbox
cases are included unchanged in the same run.

`tools\build_epinephrine.ps1` builds ARM64 Release v20.0.2.131 and runs the
linked-image stack check and `check_gpu_irq.ps1` map residency check.
`tools\check_stack_test.ps1` runs the stack parser regressions.

No deployment, reboot or other real-device operation was performed.

Verified locally on 2026-11-15: all four host suites passed, including the new
owner-loop IRQ/watchdog cases and the supplied DXGK W-3b-1 cases. All 7 stack
parser regressions passed. ARM64 Release v20.0.2.131 built with no warnings or
errors; stack_check=PASS (473 functions, max frame 1904 bytes, EpiGpuProbeRun).
Map checks passed for EpiGpuIsr and ready/arm/disarm callbacks in .text$mn and
shared ISR state in .bss. Evidence: build/build.log, build/Release/Epinephrine.map.
