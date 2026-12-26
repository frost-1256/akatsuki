# W-3c owner (v134)

`EPI_GMU_PROBE2_W3C_FILL=0x20000`, full flags `0x3FFFF`: FILL.
`EPI_GMU_PROBE2_W3C_COPY=0x40000`, full flags `0x7FFFF`: FILL + COPY.
Both retain the full W-3b-2 prerequisite chain. Earlier flag sets keep their
existing behavior. Owner implementation: `epi_w3c_owner.inc`, included by
`epi_gmu.cxx`. The shared 64-byte interface is `epi_w3c.hxx`.

## Address-space and cache facts checked

Linux [a6xx_set_pagetable](https://raw.githubusercontent.com/torvalds/linux/master/drivers/gpu/drm/msm/adreno/a6xx_gpu.c)
uses CP_SMMU_TABLE_UPDATE followed by CACHE_INVALIDATE. Rob Clark's original
[TLB-invalidation change discussion](https://lkml.iu.edu/2208.2/07571.html)
explicitly explains that the table-update command invalidates the TLB. W-3c
always emits it, including when reusing RootPa/ASID2 after CPU page-table edits;
it does not apply Linux's same-context shortcut. The boot root keeps its
existing ASID1. UCHE invalidation is emitted separately on each switch.
These are the same table-update assumptions used by W-2b; no new MMIO TLB or
CP base-register writes are added. Host tests verify command emission/order,
not the device's SQE microcode or real cache/TLB behavior.

Mesa [r2d/copy_buffer/tu_CmdFillBuffer](https://raw.githubusercontent.com/chaotic-cx/mesa-mirror/main/src/freedreno/vulkan/tu_clear_blit.cc)
and [register definitions](https://raw.githubusercontent.com/chaotic-cx/mesa-mirror/main/src/freedreno/registers/adreno/a6xx.xml)
were read for hardware facts. Code is independently written; implementations
were not imported. R32_UINT is format 0x4B, R2D_INT32 is 7, UINT output type is 2.
For partial-line stores, Mesa's handle_buffer_unaligned_store requires CCU
synchronization and idle; its
[cache flush implementation](https://chromium.googlesource.com/chromiumos/third_party/mesa/+/refs/heads/stabilize-13982.70.B-chromeos-amd/src/freedreno/vulkan/tu_cmd_buffer.c)
flushes CCU before invalidation. W-3c additionally uses WFI between these phases.

## Execution

The owner calls EpiW3cOpen(ops) immediately after EpiW3Open. After arm/trial,
it takes a paging job only between drained W-3b-2 batches, with no outstanding
command reservation or busy CP. All root changes/blits use the existing serial
ring. No heartbeat/W-2b/P-2/W-3 packet is submitted under the borrowed root.

1. Validate op, flags/reserved, nonzero 512-byte-aligned root below 2^36,
   4-byte-aligned VA/size, size >= 4096, 36-bit end bounds, and nonoverlapping
   COPY ranges. Verify boot root, CP bases and raw CB0/CB1/global fault baseline.
2. Flush old-context CCU, wait, invalidate color, flush UCHE, wait; select the
   paging root with ASID2, invalidate UCHE, wait. This happens even for the same
   RootPa/Generation as a previous job.
3. Split the transfer into one-row R32_UINT blits. Bases are aligned down to
   64 bytes; dx=(dst&63)/4 and sx=(src&63)/4. Width is the minimum of remaining
   DWORDs, 0x4000-dx, and (for COPY) 0x4000-sx. FILL sets RB_A2D_CLEAR_COLOR_DW0
   (the former SRC_SOLID_C0) to Pattern. COPY uses the texture source with
   integer coordinates; no CPU data copy is done by the owner.
4. Before a partial-line chunk, flush CCU color, wait, invalidate and wait.
   The first-context preflush is unconditional as an extra conservative step.
   Configure sysmem CCU, disabled blending, UINT output and linear buffers;
   WFI then CP_BLIT SCALE. Flush PC_CCU_FLUSH_COLOR_TS and wait before the
   non-IRQ CACHE_FLUSH_TS progress fence. The next chunk is posted only after
   fence/RPTR/WPTR/shadow/idle confirm drain, so <=128 words fit even across
   ring wrap and no unconsumed command is overwritten.
5. After the last data fence, submit a separate boot-root table update,
   UCHE invalidate, wait, restoration fence and wait. Verify boot TTBR0 before
   reporting success with GpuUs. The root remains borrowed until that point.

Fence page DWORD0 (W-3 Seq32) and DWORD1 (W-3b-0 trial) are untouched. DWORD2 is
the W-3c progress/restoration fence (1=data chunk drained, 2=boot restored).
DWORD3 is the CCU/UCHE flush dummy. All W-3c event IRQ bits are zero.

A single 100 ms budget starts at the FIRST WPTR publication, covering every
chunk and boot restoration; a new chunk never restarts it. The precise clock
also supplies GpuUs (rounded up). Every polling pass checks CP/live state and
raw SMMU faults. Existing FORMAT-only FSR/stale-syndrome handling is preserved.
No registry operations occur in the timed run.

## Borrowed lifetime and failure

Success Complete occurs only after boot restoration/drain verification.
A failure before any WPTR write can Complete immediately because it created no
GPU reference. Any submitted timeout, fault, CP error or restoration failure
keeps the job pending and stops the session. No speculative root/base restore
is attempted after a hang. After successful EpiSmmuDisable (the detach boundary),
GmuW3cDetached returns the original failure Status once, THEN calls EpiW3cClose.
An untaken request is cancelled by Close. Both normal stop and failed session
follow that same detach-before-Close rule. If teardown cannot detach, the
existing KeepCx quarantine retains maps, memory, borrowed job and power; it
does not wake a worker that could release pages still referenced by the GPU.

## Diagnostics

EpiDiag/GpuWddmBlit is REG_BINARY, version 1, 400 bytes, little-endian:

| Offset | Type/fields |
|---:|---|
| 0,4 | ULONG Version=1, Bytes=400 |
| 8,12,16 | ULONG Jobs, Good, Failed |
| 20,24,28 | ULONG Blits, PreFlushes, MaxUs |
| 32 | uint64 SumUs |
| 40 | EPI_W3C_JOB Last (64 bytes) |
| 104 | EPI_W3C_JOB FirstBad (64 bytes) |
| 168 | EPI_W2B_CP_TRACE Cp (96 bytes) |
| 264 | EPI_W2B_FAULT_TRACE Fault (120 bytes, raw pre/post CB0/CB1/global) |
| 384,388 | ULONG Stage, FenceSeen |
| 392,396 | ULONG RingPos, RingTarget |

Blits counts submitted blit packets; PreFlushes counts additional submitted
partial-line preflushes, excluding the unconditional context preflush.
Stage: 0=preflight, 1=data phase, 2=boot restoration phase, 3=boot verified.
MaxUs includes submitted failures. Cp.Before/After.Done refers to DWORD2 here;
CP interrupt status is also retained in the existing GpuSession Cp diagnostics.
Records are written after Open, each job, periodically, after detach, and on
KeepCx. FirstBad retains the first failing request. No existing ABI is changed.

## Verification

All five host suites passed: SMMU, GMU (including production W-3c owner), W-3,
W-3c worker's 10 supplied cases, IRQ. Owner tests interpret actual PM4, check
parity/fields and cache/root ordering, and execute modeled memory operations:

- Multi-chunk FILL/COPY with high 36-bit VAs, both alignment offsets, width
  limits and ring wrap; destination contents and every outside DWORD checked.
- All 16 DWORD offsets within a line x 16 size remainders for FILL.
- Same-root subsequent job still emits both table updates and invalidations.
- Twelve invalid/disabled-op cases rejected before WPTR, including overlap,
  alignment, root/range overflow and malformed flags/reserved fields.
- First/later chunk hang, whole-job timeout across chunks, SMMU fault, CP error;
  pre/post fault snapshots and original failure status retained.
- Real owner loop Open ordering, successful completion after boot restoration,
  pending failure retained before detach, restoration-packet hang, and failure
  Complete followed by Close after detach. Existing pipeline tests still pass.

ARM64 Release 20.0.2.134 built without warnings/errors. Stack check passed:
503 functions, maximum frame 1904 bytes (EpiGpuProbeRun). Map check passed for
ISR/ready/arm/disarm callbacks in .text$mn and shared ISR state in .bss. All 7
stack parser regressions passed. Evidence: build/build.log and Epinephrine.map.

Validation was host-only. No reboot, deployment, driver restart or device test
was run; actual GPU cache/TLB/blit behavior remains for a future device run.
