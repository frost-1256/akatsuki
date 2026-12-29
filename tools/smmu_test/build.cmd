@echo off
rem Host-only tests; never access device hardware. Usage: build.cmd H
rem Or run build.cmd vs from an x64 Visual Studio developer prompt.
setlocal
if /i "%~1"=="vs" goto visualstudio
call %1:\BuildEnv\SetupBuildEnv.cmd amd64 >nul 2>&1
@echo off
set "K=%1:\Program Files\Windows Kits\10"
set "INCLUDE=%INCLUDE%;%K%\Include\10.0.28000.0\ucrt;%K%\Include\10.0.28000.0\um;%K%\Include\10.0.28000.0\shared"
set "LIB=%LIB%;%K%\Lib\10.0.28000.0\ucrt\x64;%K%\Lib\10.0.28000.0\um\x64"
set "OUT=%~dp0..\..\build\smmu_test"
goto buildtests
:visualstudio
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" (
  echo Run from an x64 Visual Studio developer prompt.
  exit /b 1
)
set "OUT=%~dp0..\..\build\smmu_test_vs"
:buildtests
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\smmu_test.exe" "%~dp0smmu_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\smmu_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\gmu_test.exe" "%~dp0gmu_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\gmu_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\w3_test.exe" "%~dp0w3_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\w3_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\w3c_test.exe" "%~dp0w3c_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\w3c_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\w4a_test.exe" "%~dp0w4a_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\w4a_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\w4b_test.exe" "%~dp0w4b_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\w4b_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\w5_test.exe" "%~dp0w5_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\w5_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\umd_pm4_test.exe" "%~dp0umd_pm4_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\umd_pm4_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\paging_test.exe" "%~dp0paging_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\paging_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\sparse_test.exe" "%~dp0sparse_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\sparse_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\reset_test.exe" "%~dp0reset_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\reset_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\irq_test.exe" "%~dp0irq_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\irq_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\pblt_test.exe" "%~dp0pblt_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\pblt_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\umd_cfg_test.exe" "%~dp0umd_cfg_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\umd_cfg_test.exe"
if not "%errorlevel%"=="0" exit /b 1
rem Vulkan headers only; the test creates no device.
if not defined VK_INC set "VK_INC=%~dp0..\..\..\akatsuki-vendor\mesa\include"
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /I"%VK_INC%" /Fo"%OUT%\\" /Fe"%OUT%\umd_vk_test.exe" "%~dp0umd_vk_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\umd_vk_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /I"%VK_INC%" /Fo"%OUT%\\" /Fe"%OUT%\pipeline_cache_test.exe" "%~dp0pipeline_cache_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\pipeline_cache_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\profile_test.exe" "%~dp0profile_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\profile_test.exe"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /I"%~dp0." /Fo"%OUT%\\" /Fe"%OUT%\turnip_zombie_test.exe" "%~dp0turnip_zombie_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\turnip_zombie_test.exe"
exit /b %errorlevel%
