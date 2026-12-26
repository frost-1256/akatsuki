# Akatsuki Mesa Turnip (`vulkan_freedreno.dll`) for Windows ARM64

Upstream Mesa **Turnip** (Adreno A6xx Vulkan 1.3 driver, SPIR-V → NIR → `ir3` → PM4) ported to **Windows 11 ARM64** with a native WDDM 2.3 / `D3DKMT*` kernel backend (`tu_knl_epinephrine.cc`) directly targeting `Epinephrine.sys` (W-5a protected PM4 IB1 execution).

## Architecture

- **Zero LLVM dependency**: Built with `-Dllvm=disabled` using `clang-cl` + `lld-link` targeting `aarch64-pc-windows-msvc` and static `zlib` + static CRT (`/MT`).
- **Inbox DLLs only**: `vulkan_freedreno.dll` imports only `GDI32.dll`, `KERNEL32.dll`, `USER32.dll`, and `api-ms-win-core-synch-l1-2-0.dll` (zero DXGI/DComp dependency).
- **Win32 WSI**: Enables `VK_KHR_surface`, `VK_KHR_win32_surface`, and `VK_KHR_swapchain` (`wsi_common_win32` `sw_device = true` blit path on `_WIN32`), discovered automatically by the official LunarG Windows ARM64 Vulkan Loader (`vulkan-1.dll`) via `epinephrine_icd.arm64.json`.
- **Direct IB1 submission**: Adreno A6xx CP supports 2 indirect buffer levels (`RB0 → IB1 → IB2`). `tu_knl_epinephrine.cc` submits each command buffer as a top-level IB1 via `D3DKMTSubmitCommand` so Turnip's internal draw-state IB2 calls execute natively under `Epinephrine.sys` hardware `CP_SET_PROTECTED_MODE(1)`. The `tu_cs_entry`s of a command buffer are chained with `CP_INDIRECT_BUFFER_CHAIN`, and each of them is limited to 64 KiB.
- **Lost devices**: the KMD completes the fence of an IB1 that did not run. After every fence wait `device_check_status` asks for the context's dropped IB1s (`D3DKMTEscape`, `EPI_ESCAPE_CONTEXT_STATUS`) and reports `VK_ERROR_DEVICE_LOST`.
- **Memory & Sync**: Write-Combined VidMem BOs (`D3DKMTCreateAllocation2` + `MakeResident` + `MapGpuVirtualAddress` + `Lock2`) and binary/timeline `vk_sync` backed by WDDM `D3DDDI_MONITORED_FENCE`.
- **Windows ARM64 EL0 cache ops**: `src/util/cache_ops_aarch64.c` avoids `mrs ctr_el0` / `dc cvac` (which trap with `0xC000001D` under Windows ARM64 EL0 `SCTLR_EL1.UCT=0, UCI=0`) and uses `dsb sy` for Write-Combined buffers.

## Reproducing the Build

1. Prerequisites on Windows x64 host:
   - Python 3.12 with `meson`, `ninja`, `mako`, `PyYAML`
   - LLVM (`clang-cl`, `lld-link`, `llvm-lib`)
   - `win_flex_bison`, Khronos `glslangValidator` (x64)
   - Mounted EWDK (`H:\`) with MSVC ARM64 libs and Windows 11 SDK (`d3dkmthk.h`)
2. Shallow-clone upstream Mesa at base commit `80b500ce96678ba025c26a8e80e5eef0956897f2` outside the `akatsuki` git repo (e.g., `..\akatsuki-vendor\mesa`):
   ```powershell
   git apply akatsuki\src\turnip\patches\mesa-win-arm64-epinephrine.patch
   copy akatsuki\src\turnip\tu_knl_epinephrine.cc ..\akatsuki-vendor\mesa\src\freedreno\vulkan\
   ```
3. Configure and build:
   ```cmd
   build_turnip_arm64.cmd
   build_turnip_arm64.cmd compile
   ```
4. Build the standalone Vulkan 1.3 verification probe:
   ```cmd
   tools\epivkprobe\build_epivkprobe.cmd
   ```

## Verified Milestone M2 Output

On Nothing Phone (1) (SM7325 / Adreno 642L / Windows 11 ARM64, 8 cores, `Epinephrine.sys` v152):
- `GPU: 'Turnip Adreno 7c+ Gen 3' api=1.3.370 vendor=0x5143 device=0x6030500`
- `vkCreateGraphicsPipelines`: live SPIR-V → NIR → `ir3` compilation on device
- Both `TU_DEBUG=sysmem` (2/2 rounds) and default mode (2/2 rounds): **7,200/7,200 triangle interior pixels & 56,288/56,288 background pixels bit-exact (`maxErr(B,G,R)=(0,0,0)`)**, GPU time **≤ 174 µs**, `CP_PROTECT=0x0`, `CP_HW_FAULT=0x0`, `POST_STOP_PNP=OK`.

![Turnip M2 Triangle](../../docs/m2/tri_gmem.png)
