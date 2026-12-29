@echo off
rem Build and run the Milestone C (W-7b-2 MDSS snapshot / PoFx / RM692E5 cold init / FOD HBM) test suite.
rem Verifies:
rem   1. MSVC x64 host build & run (/W4 /WX /std:c++17)
rem   2. clang-cl x64 host build & run (/W4 /WX /std:c++17)
rem   3. EWDK ARM64 /kernel compile check of epi_pofx.hxx, epi_mdss_snap.hxx, epi_dsi_cold.hxx, epi_dsi.hxx (/W4 /WX /kernel)
rem Usage: build_mdss_cold.cmd [EWDK drive letter, default H]
setlocal enabledelayedexpansion
set "DRV=%~1"
if "%DRV%"=="" set "DRV=H"
if not exist "%DRV%:\BuildEnv\SetupBuildEnv.cmd" (
    echo ERROR: EWDK SetupBuildEnv.cmd not found on %DRV%:
    exit /b 1
)

set "OUT=%~dp0..\..\build\edid_test"
if not exist "%OUT%" mkdir "%OUT%"
set "XML=%~dp0..\..\..\silicium\Device-Binaries\spacewar\RawFiles\Panel_rm692e5_fhd_plus_120hz_dsc_cmd.xml"
set "SRC=%~dp0..\..\src\epinephrine"

rem ---- 1. MSVC x64 host build & run ----
call "%DRV%:\BuildEnv\SetupBuildEnv.cmd" amd64 >nul 2>&1
@echo off
set "K=%DRV%:\Program Files\Windows Kits\10"
set "KINC=%K%\Include\10.0.28000.0"
set "INCLUDE=%INCLUDE%;%KINC%\ucrt;%KINC%\um;%KINC%\shared"
set "LIB=%LIB%;%K%\Lib\10.0.28000.0\ucrt\x64;%K%\Lib\10.0.28000.0\um\x64"

echo === [1/3] MSVC x64 /W4 /WX ===
cl /nologo /EHsc /W4 /WX /std:c++17 /Fo"%OUT%\\" /Fe"%OUT%\mdss_cold_test.exe" "%~dp0mdss_cold_test.cxx"
if not "!errorlevel!"=="0" exit /b 1

if exist "%XML%" (
    "%OUT%\mdss_cold_test.exe" "%XML%"
) else (
    "%OUT%\mdss_cold_test.exe"
)
if not "!errorlevel!"=="0" exit /b 1

rem ---- 2. clang-cl x64 host build & run ----
set "CLANG_CL="
where clang-cl >nul 2>&1
if "!errorlevel!"=="0" set "CLANG_CL=clang-cl"
if "!CLANG_CL!"=="" if exist "C:\Program Files\LLVM\bin\clang-cl.exe" set "CLANG_CL=C:\Program Files\LLVM\bin\clang-cl.exe"
if "!CLANG_CL!"=="" (
    echo ERROR: clang-cl not found on PATH or C:\Program Files\LLVM\bin\clang-cl.exe
    exit /b 1
)
echo === [2/3] clang-cl x64 /W4 /WX ===
"!CLANG_CL!" /nologo /EHsc /W4 /WX /std:c++17 /Fo"%OUT%\mdss_cold_test_clang.obj" /Fe"%OUT%\mdss_cold_test_clang.exe" "%~dp0mdss_cold_test.cxx"
if not "!errorlevel!"=="0" exit /b 1

if exist "%XML%" (
    "%OUT%\mdss_cold_test_clang.exe" "%XML%"
) else (
    "%OUT%\mdss_cold_test_clang.exe"
)
if not "!errorlevel!"=="0" exit /b 1

rem ---- 3. EWDK ARM64 /kernel compile check (zero warnings on epi_*.hxx under _KERNEL_MODE) ----
echo === [3/3] EWDK ARM64 /kernel /W4 /WX ===
set "ARM64_CL=%VCToolsInstallDir%bin\Hostx64\arm64\cl.exe"
if not exist "!ARM64_CL!" (
    echo ERROR: ARM64 cl.exe not found at !ARM64_CL!
    exit /b 1
)
set "KCHK=%OUT%\pofx_kernel_check.cxx"
(
echo extern "C" {
echo #include ^<ntddk.h^>
echo #include ^<windef.h^>
echo #include ^<wingdi.h^>
echo #include ^<winddi.h^>
echo #include ^<ntddvdeo.h^>
echo #include ^<d3dkmddi.h^>
echo #include ^<dispmprt.h^>
echo }
echo #include "epi_pofx.hxx"
echo NTSTATUS EpiPofxKernelCompileCheck^(EPI_POFX_STATE* S, UINT Idx, DXGK_POWER_RUNTIME_COMPONENT* Out, EPI_MDSS_POWER_GUARD* G^)
echo {
echo     if ^(!EpiMdssGuardIsPowered^(G^)^) { return STATUS_DEVICE_NOT_READY; }
echo     EPI_MDSS_MMIO_LEASE lease^(G^);
echo     if ^(!lease^) { return STATUS_DEVICE_NOT_READY; }
echo     return EpiPofxFillComponentInfo^(S, Idx, Out^);
echo }
) > "%KCHK%"

"!ARM64_CL!" /nologo /c /kernel /W4 /WX /external:W0 /std:c++17 /D_ARM64_ /DARM64 /DNTDDI_VERSION=0x0A00000C /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 /I"%SRC%" /external:I"%KINC%\km" /external:I"%KINC%\shared" /external:I"%KINC%\km\crt" /Fo"%OUT%\pofx_kernel_check.obj" "%KCHK%"
if not "!errorlevel!"=="0" exit /b 1
echo EWDK ARM64 /kernel check: PASS
exit /b 0
