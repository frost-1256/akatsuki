@echo off
rem Build and run the Milestone C (W-7b-2 MDSS snapshot / RM692E5 cold init / FOD HBM) host unit test.
rem Usage: build_mdss_cold.cmd [EWDK drive letter, default H]
setlocal
set "DRV=%~1"
if "%DRV%"=="" set "DRV=H"
if not exist "%DRV%:\BuildEnv\SetupBuildEnv.cmd" (
    echo ERROR: EWDK SetupBuildEnv.cmd not found on %DRV%:
    exit /b 1
)
call "%DRV%:\BuildEnv\SetupBuildEnv.cmd" amd64 >nul 2>&1
@echo off
set "K=%DRV%:\Program Files\Windows Kits\10"
set "INCLUDE=%INCLUDE%;%K%\Include\10.0.28000.0\ucrt;%K%\Include\10.0.28000.0\um;%K%\Include\10.0.28000.0\shared"
set "LIB=%LIB%;%K%\Lib\10.0.28000.0\ucrt\x64;%K%\Lib\10.0.28000.0\um\x64"
set "OUT=%~dp0..\..\build\edid_test"
if not exist "%OUT%" mkdir "%OUT%"

cl /nologo /EHsc /W4 /WX /std:c++17 /Fo"%OUT%\\" /Fe"%OUT%\mdss_cold_test.exe" "%~dp0mdss_cold_test.cxx"
if not "%errorlevel%"=="0" exit /b 1

set "XML=%~dp0..\..\..\silicium\Device-Binaries\spacewar\RawFiles\Panel_rm692e5_fhd_plus_120hz_dsc_cmd.xml"
if exist "%XML%" (
    "%OUT%\mdss_cold_test.exe" "%XML%"
) else (
    "%OUT%\mdss_cold_test.exe"
)
exit /b %errorlevel%
