# `epiumd12_vk` — Native WDDM 2.2 D3D12 UMD (`OpenAdapter12`)

Standalone Vulkan 1.3-backed Direct3D 12 User-Mode Driver (`epiumd12_vk.dll`) for the Epinephrine WDDM driver stack on Adreno 642L / Freedreno Turnip.

## Architecture (M5.0–M5.3 Core)

- **Zero external loader or runtime dependencies**: Loads `vulkan_freedreno.dll` directly via `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` (with `C:\epinephrine\turnip\vulkan_freedreno.dll` fallback). Statically links `dxil-spirv` (+ `dxbc-spirv`) built with `clang-cl /MT` (zero LLVM runtime, zero MinGW). Imports **only `KERNEL32.dll`**.
- **DDI Baseline**: `D3D12DDI_SUPPORTED_0022` (WDDM 2.2), Feature Level `11_0` (`D3D12DDI_3DPIPELINELEVEL_11_0`), **Shader Model 6.0 & 5.1** (`D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011` + `D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011` via `D3D12DDICAPS_TYPE_0011_SHADER_MODELS`, plus `D3D12DDI_SHADER_CAPS_0015`), `ResourceBindingTier = 1`, `ResourceHeapTier = 2`, `MaxGPUVirtualAddressBitsPerResource = 36`, `UMA = TRUE`, `TileBasedDeferredRenderer = TRUE`.
- **Safe Opt-In Gate (`D3d12Apps=`)**: Reads `[umd] D3d12Apps` from `C:\ProgramData\Epinephrine\umd.cfg`. Default is empty (`""`) so inbox/OS processes stay safely on WARP until explicitly opted in (e.g., `D3d12Apps=epid3d12demo.exe`).
- **GPU Usability Probe**: Verifies `EPI_VK_ADAPTER_INFO` (`EPI_VK_INFO_MAGIC`) and executes a lightweight Vulkan `vkCmdFillBuffer` self-test before returning `S_OK` from `OpenAdapter12`.
- **Implemented Subsystems**:
  - **M5.1 Resources, Descriptors, Sync & Present**:
    - Vulkan 1.3 device (`dynamicRendering`, `synchronization2`, `timelineSemaphore`, `bufferDeviceAddress`, `descriptorIndexing` / `descriptorBindingPartiallyBound`, `scalarBlockLayout`, `shaderDemoteToHelperInvocation`) + WDDM `CreatePagingQueue` / `CreateContextVirtual`
    - Heaps & Resources (`UPLOAD` / `READBACK` / `DEFAULT` buffers + 1D/2D/3D textures + KMD swapchain/primary surfaces via `pfnAllocateCb` + `VkImportEpinephrineGpuVaInfoEPI`), GPU-VA-to-`VkBuffer` registry, `MapHeap` / `UnmapHeap`, `CheckResourceAllocationInfo` / `CheckSubresourceInfo` / `CheckResourceVirtualAddress`
    - Descriptor Heaps (`RTV`, `DSV`, `CBV_SRV_UAV`, `SAMPLER`), 64-byte stride CPU/GPU handles, view creation (`RTV`/`DSV`/`SRV`/`UAV`/`CBV`/`Sampler`, including typed `VkBufferView` and ownership-safe `CopyDescriptors` / `CopyDescriptorsSimple`)
    - Fences (`CreateFence` / `DestroyFence` / `SignalFence` / `WaitForFence`) synchronized with Vulkan timeline semaphores + WDDM monitored fences
    - Command Allocator / List / Queue (`ExecuteCommandLists`, `ResourceBarrier` via `vkCmdPipelineBarrier2`, `ClearRenderTargetView`, `ClearDepthStencilView`, `CopyBufferRegion`, `CopyTextureRegion`, `ResourceCopy`, `Present` / `DXGI1_4`+`DXGI1_5`)
  - **M5.2 + M5.3 Core — DXIL/DXBC→SPIR-V, Root Signature, PSOs, Draw & Dispatch**:
    - **Root Signature (`epiumd12_vk_rs.h` + `epiumd12_vk_pipe.inc`)**: Bounds-checked `RTS0` v1.0 / v1.1 / v1.2 binary blob parser (raw `RTS0` or DXBC-wrapped) and DDI `0013` (`D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013`) ingest, producing a deterministic Push Constant + Set 0 `VkDescriptorSetLayout` / `VkPipelineLayout` (root 32-bit constants → push constants; root CBV/SRV/UAV, descriptor tables of CBV/SRV/UAV/Sampler ranges with typed/raw/structured/image disambiguation, and immutable static `VkSampler`s → Set 0)
    - **DXIL/DXBC→SPIR-V (`epiumd12_vk_dxil.h`)**: Wraps `dxil_spirv_c.h` (`dxil_spv_begin_thread_allocator_context`, `dxil_spv_parse_dxil_blob`, `dxil_spv_parse_dxil`, remapper callbacks driven by `EpiVk12RsPlan`). Auto-detects full `DXBC` containers, Windows DDI `0022` runtime-stripped `DxilProgramHeader` (`pShaderCode[2] == 'DXIL'`), raw LLVM bitcode, and SM 5.1 raw `SHEX` token streams. Uses Vulkan 1.1+ negative viewport height (`VK_KHR_maintenance1` core) so vertex shaders require no Y-flip and CW front-face winding matches D3D12 natively
    - **Graphics & Compute PSOs (`epiumd12_vk_pipe.inc`)**: Full DDI `0022` state sub-objects (`ElementLayout`, `BlendState`, `DepthStencilState`, `RasterizerState`, `Vertex`/`Pixel`/`Compute`/`Geometry`/`Hull`/`Domain` shaders) assembled into Vulkan 1.3 Dynamic Rendering graphics pipelines (`VkPipelineRenderingCreateInfo` + `VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY` / `PRIMITIVE_RESTART_ENABLE` / `VERTEX_INPUT_BINDING_STRIDE`) and compute pipelines
    - **Command List State, Draw & Dispatch (`epiumd12_vk_cmd.inc`)**: `IASetVertexBuffers` (`vkCmdBindVertexBuffers2`), `IASetIndexBuffer`, `IASetTopology`, `RSSetViewports` (negative viewport height), `RSSetScissorRects`, `OMSetRenderTargets`, `OMSetBlendFactor`, `OMSetStencilRef`, `SetPipelineState`, `SetDescriptorHeaps`, all `Set{Graphics,Compute}Root*` functions, per-allocator transient `VkDescriptorPool`s reset in lockstep with `ResetCommandAllocator`, lazy `vkCmdBeginRendering`/`vkCmdEndRendering`, `DrawInstanced`, `DrawIndexedInstanced`, and `Dispatch`

## Files

| File | Role |
|---|---|
| `epiumd12_vk.def` | DLL export table (`OpenAdapter12`) |
| `epiumd12_vk_util.h` | Pure C++17 format table, layout math, descriptor handle encoding, `D3d12Apps` filter, Sync2 state map |
| `epiumd12_vk_rs.h` | Pure C++17 bounds-checked `RTS0` v1.0/v1.1/v1.2 parser & deterministic Vulkan Set 0 / push constant planner |
| `epiumd12_vk_dxil.h` | `dxil-spirv` C API wrapper (DXBC container, stripped `DxilProgramHeader`, raw `SHEX` → SPIR-V + SPIR-V inspector) |
| `epiumd12_vk_dev.h` | D3D12 DDI `0022` & Vulkan 1.3 device, resource, descriptor, root signature, PSO & command structures |
| `epiumd12_vk_entry.cpp` | `OpenAdapter12`, opt-in check, caps (FL 11_0, SM 6.0), adapter DDI, logging (`C:\ProgramData\Epinephrine\umd12_vk.log`) |
| `epiumd12_vk_dev.cpp` | Vulkan 1.3 loader/init, GPU probe, DDI `0022` table wiring |
| `epiumd12_vk_res.inc` | Heaps, resources, GPU-VA buffer registry, KMD surface import, descriptor heaps/views, fences |
| `epiumd12_vk_pipe.inc` | Root signature, ElementLayout/Blend/Rasterizer/DepthStencil/Shader sub-objects, Graphics & Compute PSO creation |
| `epiumd12_vk_cmd.inc` | Command allocator/list/queue, transient descriptor pools, root args, lazy dynamic rendering, Draw/Dispatch, barriers/clears/copies/present |
| `epiumd12_vk_dxgi.inc` | DXGI 1.4 / 1.5 base DDI table |
| `umd12_host_test.cpp` | x64 host unit tests (helpers, `RTS0` v1.0/v1.1 parser & planner, real SM 6.0 DXIL→SPIR-V compilation) |
| `build_dxil_spirv.cmd` | Reproducible out-of-tree `clang-cl /MT` static build of `dxil_spirv.lib` (ARM64 + x64) |
| `build_epiumd12_vk.cmd` | Builds ARM64 `epiumd12_vk.dll` (optional `%CERT%` signing) and runs x64 unit tests |

## Build & Test

```cmd
akatsuki\src\epinephrine\umd12_vk\build_dxil_spirv.cmd all
akatsuki\src\epinephrine\umd12_vk\build_epiumd12_vk.cmd
```

`build_epiumd12_vk.cmd` automatically invokes `build_dxil_spirv.cmd` if `dxil_spirv.lib` is missing. To test-sign the ARM64 DLL, set `CERT=<sha1-thumbprint>` in the environment before running `build_epiumd12_vk.cmd`.

## Live Silicon Verification (2026-12-29 / `v20.0.2.198`)

Verified live on Nothing Phone (1) (`SM7325` / Adreno 642L) through **Windows 11 inbox `C:\Windows\System32\d3d12.dll` + `d3d12core.dll` + `dxgi.dll`** (`epiumd.dll!OpenAdapter12` → `epiumd12_vk.dll` → `dxil-spirv` → Turnip Vulkan 1.3 → Epinephrine KMD `v20.0.2.198`, zero `vkd3d-proton` DLLs):

- **Adapter & Caps (`device` PASS)**: `Epinephrine Adreno 642L`, `MinFL=11_0`, `MaxSupportedFL=11_0`, `HighestShaderModel=6.0`, `WaveOps=1 [64..128]`, `Int64ShaderOps=1`, `ResourceHeapTier=2`.
- **Graphics (`clear_and_triangle` PASS)**: `vs_6_0` + `ps_6_0` DXIL → SPIR-V → Vulkan 1.3 Dynamic Rendering, **bit-exact `maxErr=(0,0,0)`, `alphaErr=0`, `bgRows=512/512`**.
- **Compute (`compute_cs6` PASS)**: `cs_6_0` DXIL + Root Signature UAV descriptor table → `vkCmdDispatch`, **1024/1024 dwords exact** (`[0]=0xA55A1234`, `[1023]=0xA65910CB`), `lost=0`.
- **Safe Opt-Out Verified**: With default `umd.cfg` (no `D3d12Apps=`), non-opted-in processes cleanly bypass `epiumd12_vk.dll` and fall back to WARP D3D12.
