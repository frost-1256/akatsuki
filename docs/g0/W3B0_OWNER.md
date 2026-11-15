# W-3b-0 owner (v130)

`EpiGpuProbe2=0x7FFF` adds bit14 (`EPI_GMU_PROBE2_W3B0=0x4000`) to W-3a.
The WDDM preconditions remain mode 1/2, GpuMmu profile 2, Probe=0xBFFFFE80.
Normal W-3 completion still polls; only one diagnostic fence requests an IRQ.

## Lifetime and ordering

`epi_gpu_irq.cxx` contains `EpiGpuIsr` and all synchronize callbacks in the default
nonpaged code section. `g_EpiGpuIrqState` lives in default nonpaged .bss. Its only
borrowed pointers are the GPU MMIO page and the NC fence page; no session/pool
trace pointer is accessed at DIRQL. ISR operations are MMIO, fence read,
Interlocked counters and KeQueryInterruptTimePrecise (Any IRQL).

After handover, the owner retries a no-op EpiWddmSyncIsr callback each loop until
StartDevice publishes the interface. NOT_READY causes no arm or arm-related MMIO.
After readiness the owner verifies GX, snapshots STATUS/GMU UNMASKED, clears
bit20, snapshots again, synchronously publishes maps/fence and Armed=1, then
writes MASK=bit20 and checks readback. Error interrupt bits remain masked.

On the shared serial ring the owner emits:

```
70460004 80000004 70300004 FFFFFFFF B3000001
```

This writes fence DWORD1, preserving W-3a's Seq in DWORD0. It drains CP RPTR,
WPTR and shadow to the five-word target (100 ms maximum), then waits at most
10 ms for the ISR counter to increase. No further trial is submitted in this
session. Normal W-3a and heartbeat packets retain their existing non-IRQ form.

The ISR returns FALSE without MMIO while unarmed. A zero STATUS returns FALSE.
Otherwise it writes the exact raw STATUS to CLEAR, reports Seq32/Int0 with
Error=FALSE and Reserved=0, and counts the call. More than 32 consecutive calls
with nonzero STATUS after CLEAR trip the storm guard: MASK=0, Armed=0. A successful
clear resets the streak. Pointers remain published until synchronized disarm.

StopDevice, owner failure and D3 stop all leave the loop through MASK=0, CLEAR
bit20, synchronized disarm (Armed=0, pointers=NULL), before GX off or unmap.
A failed synchronized disarm retains local GPU/CP/CCU maps, GMU/SMMU/fence state,
the OOB vote and CX/GX through the existing KeepCx quarantine path. It skips
slumber and teardown. No IRQ-side DXGK completion is introduced.

## Diagnostic ABI

`EpiDiag/GpuWddmIrq` is a 120-byte REG_BINARY, version 1, little-endian.
All fields below are ULONG/NTSTATUS except the two 64-bit times. Diagnostics are
written on arm attempts, trial result, periodic session diagnostics and disarm;
there is no registry access from DIRQL.

| Offset | Field |
|---:|---|
| 0,4,8 | Version=1, Bytes=120, ArmAttempts |
| 12,16,20 | ArmStatus, DisarmStatus, TrialStatus (NTSTATUS) |
| 24,28 | STATUS / GMU UNMASKED before CLEAR |
| 32,36 | STATUS / GMU UNMASKED after CLEAR |
| 40 | MaskReadback after unmask |
| 44,48 | Marker=0xB3000001, MarkerSeen |
| 52,56 | RingPos, RingTarget |
| 60,64 | TrialIssued, TrialDone (IRQ observed after drained fence) |
| 68,72,76 | Isrs, StormTrips, Streak |
| 80,84,88 | LastInt0, AfterClear, Armed |
| 92 | alignment padding (zero) |
| 96,104 | SubmittedAt, FirstIsrAt (uint64, interrupt time in 100 ns) |
| 112,116 | FirstIsrUs from trial submission, KeepCx |

Statuses start at STATUS_NOT_FOUND; ArmStatus retains NOT_READY while waiting.
FirstIsrAt is the first handled GPU IRQ after arm. FirstIsrUs is zero until a
trial timestamp and a subsequent first ISR timestamp exist. Live counter reads
are individually atomic; the owner snapshot is not a single atomic transaction.

## Host verification

- `cmd /c tools\smmu_test\build.cmd H`: production ISR/controller source tests
  unarmed MMIO=0, zero status, exact raw CLEAR and result ABI, arm before unmask,
  mask/CLEAR before disarm, repeated NOT_READY, 10 ms IRQ timeout cleanup,
  successful delivery, storm threshold/reset/cleanup and failed-disarm retention.
- GMU tests execute the production trial packet producer at normal/wrapping ring
  positions, preserve DWORD0, drain and advance +5, then execute a normal W-3a
  fence at the next position. Owner-loop tests retry NOT_READY until stop.
- `tools\build_epinephrine.ps1`: ARM64 Release build, linked-image stack check,
  then `tools\check_gpu_irq.ps1` verifies EpiGpuIsr and the three synchronize
  callbacks in .text and g_EpiGpuIrqState in .bss/.data using Epinephrine.map.
- `tools\check_stack_test.ps1`: stack parser regression cases.

No real-device test has been run for this implementation. The requested device
validation is one attempt after reboot; inspect this diagnostic together with
WddmTrace v18, W-3a counters, DWM survival and KeepCx before changing flags again.

Verified locally on 2026-11-15: all four host suites passed; all 7 stack parser
cases passed. ARM64 Release v20.0.2.130 passed with no build warnings/errors;
linked-image stack check: 470 functions, maximum 1904 bytes (EpiGpuProbeRun).
Residency check passed for ISR, ready/arm/disarm callbacks (.text$mn), and
shared state (.bss). Build evidence is in build/build.log and
build/Release/Epinephrine.map.
