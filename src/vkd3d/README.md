# Akatsuki vkd3d-proton (`d3d12.dll`, `d3d12core.dll`) for Windows ARM64

Upstream **vkd3d-proton v3.2** (`16ff748bd71a8662ac993fdf66f79370357608c4`) cross-compiled for **native Windows 11 ARM64** (`aarch64-w64-mingw32`, `llvm-mingw` UCRT + `meson` + `ninja`) to translate Direct3D 12 (including DXIL SM 6.0+) onto Akatsuki's **Mesa Turnip Vulkan 1.3** driver on Adreno 642L (`a635`).

## Adreno 642L (`a635`) & Native Windows 11 Audit

- **Patches required:** **None** (upstream v3.2 builds and passes all Turnip capability checks cleanly).
- **Mandatory Vulkan 1.3 requirements vs Turnip `a6xx_gen4`:**
  - `VK_API_VERSION_1_3`, `descriptorIndexing` (including variable descriptor count & non-uniform indexing), `KHR_push_descriptor`, `KHR_maintenance5/6`, `EXT_robustness2` (`robustBufferAccess2`, `robustImageAccess2`, `nullDescriptor`), `EXT_vertex_attribute_divisor` (including zero divisor), `EXT_transform_feedback` (`transformFeedbackQueries`), `samplerMirrorClampToEdge`, `shaderDrawParameters`, single-texel buffer offset alignment, `EXT_descriptor_buffer`, `EXT_mutable_descriptor_type` — **100% supported by Turnip on Adreno 642L**.
- **A7xx-only features absent on Adreno 642L (all optional in v3.2):**
  - `storageBuffer8BitAccess`: optional (only guards the optional DirectStorage GDeflate compute pipeline in `libs/vkd3d/meta.c`).
  - `sparseBinding` / `sparseResidency*`: optional (`TiledResourcesTier = 0`, which sets default `MaxSupportedFeatureLevel = D3D_FEATURE_LEVEL_11_1`; DXIL SM 6.0+ works on FL `11_1`, and `VKD3D_FEATURE_LEVEL=12_0` can override for apps requiring FL `12_0`).
  - `shaderBufferInt64Atomics`, `EXT_conservative_rasterization`, `KHR_ray_query` / `KHR_acceleration_structure`, `KHR_fragment_shading_rate`: all strictly optional.
- **Turnip-specific optimizations already built in upstream:**
  - `tiler_renderpass_barriers` and `tiler_suspend_resume` enabled automatically for `VK_DRIVER_ID_MESA_TURNIP`, plus Turnip's descriptor heap vtable variant (`heap_128_16_planar`).
- **Native Windows 11 compatibility:**
  - All Wine lookups (`winevulkan.dll`, `wineopenxr.dll`, `__wine_*`, `Software\Wine\VR`) are strictly dynamic (`LoadLibraryA` / `GetProcAddress`) with safe fallback to `vulkan-1.dll`.
  - Static C++ / winpthreads linking (`-static -static-libgcc -static-libstdc++`): zero external MinGW runtime DLL dependencies (`KERNEL32.dll`, `GDI32.dll`, `ADVAPI32.dll`, `VERSION.dll`, `dxgi.dll`, Windows UCRT / `api-ms-win-core-path-l1-1-0.dll` only).

## DXGI SwapChain Behavior on Native Windows 11

- **Headless D3D12 (offscreen rendering + compute + readback):** works with either Windows inbox `dxgi.dll` or DXVK's ARM64 `dxgi.dll`. `d3d12core.dll` matches `DXGI_ADAPTER_DESC::AdapterLuid` to Turnip's `VkPhysicalDeviceIDProperties::deviceLUID` (with PCI ID and first-device fallback).
- **Windowed `CreateSwapChainForHwnd` (`--window`):** requires **DXVK's ARM64 `dxgi.dll`** alongside `d3d12.dll` and `d3d12core.dll`. Windows inbox `dxgi.dll` queries undocumented internal Microsoft D3D12/WDDM interfaces on `ID3D12CommandQueue`, whereas DXVK's `dxgi.dll` queries `IDXGIVkSwapChainFactory` (`e7d6c3ca-23a0-4e08-9f2f-ea5231df6633`), which `vkd3d-proton`'s `ID3D12CommandQueue` implements to drive `VK_KHR_win32_surface` + `VK_KHR_swapchain` directly on Turnip WSI.

## Reproducing the Build

1. Prerequisites on Windows x64 host:
   - Python 3.12 with `meson` and `ninja`
   - `mstorsjo/llvm-mingw` UCRT x86_64 extracted to `..\build-tools\llvm-mingw` (or set `LLVM_MINGW_BIN`)
   - Khronos `glslang` / `glslangValidator` (x64) in `..\build-tools\glslang-x64\bin` (or set `GLSLANG_BIN`)
2. Shallow-clone `HansKristian-Work/vkd3d-proton` at tag `v3.2` (`--recurse-submodules --shallow-submodules`) into `..\akatsuki-vendor\vkd3d-proton` (set `core.longpaths=true` if Windows rejects long test paths inside `SPIRV-Cross`).
3. Configure, compile, and install (set `CERT` to test-sign):
   ```cmd
   src\vkd3d\build_vkd3d_arm64.cmd all
   ```
4. Build the standalone ARM64 D3D12 DXIL verification tool:
   ```cmd
   tools\epid3d12demo\build_epid3d12demo.cmd
   ```
5. Deploy next to `epid3d12demo.exe` on target:
   - Headless (`epid3d12demo.exe`): `d3d12.dll`, `d3d12core.dll`
   - Windowed (`epid3d12demo.exe --window`): `d3d12.dll`, `d3d12core.dll`, and DXVK's ARM64 `dxgi.dll`
