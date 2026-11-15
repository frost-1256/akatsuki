// SPDX-License-Identifier: MIT
#pragma once
// Primitive-only W-3b interface (G0_GPU_SURVEY section 9.21.97), shared by the DXGK side and the GPU owner side.
//
// W-3b-0: the DXGK ISR (BASIC_DISPLAY_DRIVER::InterruptRoutine) calls EpiGpuIsr first, then the INTF1 VSync ISR,
// on every interrupt, and records the calls (WddmTrace version 18). Completion stays with the W-3a polling.

// Filled by EpiGpuIsr when it returns TRUE.
struct EPI_GPU_ISR_RESULT {
    ULONG FenceSeq;     // last Seq32 read from the W-3 fence page
    ULONG Int0;         // raw RBBM_INT_0_STATUS read by this ISR call
    BOOLEAN Error;      // an enabled error bit was set (the owner decides which bits are errors)
    UCHAR Reserved[3];  // 0
};
static_assert(sizeof(EPI_GPU_ISR_RESULT) == 12, "W-3b ISR result ABI");

// GPU owner side (user). Called at DIRQL on every interrupt of this adapter, in DOD and WDDM mode alike.
// Must not block, allocate or touch the registry. Returns FALSE without any MMIO access unless armed (GX on and the
// GPU mappings valid). When armed: reads the interrupt status; if the interrupt is the GPU's, clears it, fills
// *Result and returns TRUE; otherwise returns FALSE.
BOOLEAN EpiGpuIsr(_Out_ EPI_GPU_ISR_RESULT* Result);

// DXGK side. Runs Fn(Ctx) synchronized with the ISR, at the ISR's DIRQL (DxgkCbSynchronizeExecution), and returns
// Fn's result in *Ret. Use it to arm and disarm EpiGpuIsr: once a disarming Fn has returned, no ISR call can still
// be touching GPU MMIO. Call at IRQL <= DISPATCH_LEVEL, from StartDevice's return until StopDevice stops the GPU
// session. Outside that window it returns STATUS_DEVICE_NOT_READY without calling Fn; then do not arm.
typedef BOOLEAN (*EPI_SYNC_ISR_FN)(PVOID Ctx);
NTSTATUS EpiWddmSyncIsr(_In_ EPI_SYNC_ISR_FN Fn, _In_opt_ PVOID Ctx, _Out_opt_ BOOLEAN* Ret);
