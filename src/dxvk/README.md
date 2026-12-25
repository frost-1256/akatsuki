# Akatsuki DXVK (`d3d11.dll`, `dxgi.dll`) for Windows ARM64

Upstream **DXVK v3.2.1** (`83247ae03db742faee609d31619a86dcdbfe0a3e`) cross-compiled for **Windows 11 ARM64** (`aarch64-pc-windows-msvc`, `clang-cl` + `lld-link` + `meson`) to translate standard Direct3D 11 calls onto Akatsuki's **Mesa Turnip Vulkan 1.3** driver on Adreno 642L.

## Patch Summary

- [patches/dxvk-v3.2.1-adreno-a6xx.patch](patches/dxvk-v3.2.1-adreno-a6xx.patch) (1-line change in `src/dxvk/dxvk_device_info.cpp`):
  - Changes `vk12.storageBuffer8BitAccess` from required (`true`) to optional (`false`), since Adreno A6xx hardware does not expose native 8-bit SSBO access.

## Reproducing the Build

1. Prerequisites on Windows x64 host:
   - Python 3.12 with `meson`, `ninja`
   - LLVM (`clang-cl`, `lld-link`, `llvm-lib`), Khronos `glslangValidator` (x64)
   - Mounted EWDK (`H:\`) providing ARM64 MSVC / Windows SDK libs and `rc.exe`
2. Shallow-clone `doitsujin/dxvk` at tag `v3.2.1` (`--recurse-submodules`) outside `akatsuki` (e.g., `..\akatsuki-vendor\dxvk`):
   ```powershell
   git -C ..\akatsuki-vendor\dxvk apply akatsuki\src\dxvk\patches\dxvk-v3.2.1-adreno-a6xx.patch
   ```
3. Configure and build:
   ```cmd
   build_dxvk_arm64.cmd
   build_dxvk_arm64.cmd compile
   ```
4. Build the standalone Direct3D 11 3D cube demo:
   ```cmd
   tools\epid3d11demo\build_epid3d11demo.cmd
   ```

## Verified Milestone M3 Output

On Nothing Phone (1) (SM7325 / Adreno 642L / Windows 11 ARM64, 8 cores, official LunarG ARM64 `vulkan-1.dll` 1.4.370.0 + Mesa Turnip WSI):
- App: [epid3d11demo.cpp](../../tools/epid3d11demo/epid3d11demo.cpp) (`fxc.exe` `vs_4_0` / `ps_4_0` DXBC, 6-color rotating 3D RGB cube with `D24_UNORM_S8_UINT` depth buffer)
- `DXVK_HUD=fps,devinfo,api`: `D3D_FEATURE_LEVEL_11_1`, `Turnip Adreno 7c+ Gen 3`
- **800 / 800 frames in 9.07 s (88.2 FPS)**, **5,203 / 5,203 GPU PM4 IB1s** (997,162 PM4 DWORDs, avg 260 µs), `CP_PROTECT=0x0`, `CP_HW_FAULT=0x0`, `POST_STOP_PNP=OK`.
