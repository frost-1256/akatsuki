@echo off
setlocal
for %%I in ("%~dp0..\..\..\..") do set "ROOT=%%~fI"
set "SRC=%ROOT%\akatsuki\src\epinephrine\umd12_vk"
set "OUT=%ROOT%\akatsuki\build\umd12_vk"
set "VK_INC=%ROOT%\akatsuki-vendor\mesa\include"
set "DXIL_INC=%ROOT%\akatsuki-vendor\vkd3d-proton\subprojects\dxil-spirv"
set "DXIL_LIB_ARM64=%ROOT%\akatsuki-vendor\build-dxil-spv-arm64\dxil_spirv.lib"
set "DXIL_LIB_X64=%ROOT%\akatsuki-vendor\build-dxil-spv-x64\dxil_spirv.lib"
set "DEMO_TOOLS=%ROOT%\akatsuki\tools\epid3d12demo"
set "DEMO_GEN=%ROOT%\akatsuki\build\epid3d12demo\gen"

if not defined EWDK set "EWDK=H:"
if not defined LLVM_BIN set "LLVM_BIN=C:\Program Files\LLVM\bin"

set "EWDK_INC=%EWDK%\Program Files\Windows Kits\10\Include\10.0.28000.0"
set "EWDK_LIB=%EWDK%\Program Files\Windows Kits\10\Lib\10.0.28000.0"
set "EWDK_BIN=%EWDK%\Program Files\Windows Kits\10\bin\10.0.28000.0\x64"
set "VC_DIR="
for /d %%D in ("%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\*") do set "VC_DIR=%%D"
if not defined VC_DIR for /d %%D in ("%EWDK%\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\*") do set "VC_DIR=%%D"
if not defined VC_DIR (
    echo ERROR: MSVC toolchain not found under %EWDK%\Program Files\Microsoft Visual Studio\{18,2022}
    exit /b 1
)

if not exist "%DXIL_LIB_ARM64%" (
    echo dxil_spirv.lib ^(arm64^) missing; building via build_dxil_spirv.cmd...
    call "%SRC%\build_dxil_spirv.cmd" arm64 || exit /b 1
)
if not exist "%DXIL_LIB_X64%" (
    echo dxil_spirv.lib ^(x64^) missing; building via build_dxil_spirv.cmd...
    call "%SRC%\build_dxil_spirv.cmd" x64 || exit /b 1
)

if not exist "%OUT%" mkdir "%OUT%"

set "CLANG=%LLVM_BIN%\clang-cl.exe"
set "LLD=%LLVM_BIN%\lld-link.exe"

set ARM64_CFLAGS=--target=aarch64-pc-windows-msvc /MT /nologo /utf-8 /W3 /EHs-c- /GR- /clang:-std=c++17 /permissive- /O2 /Gw ^
 -D_CRT_SECURE_NO_WARNINGS -D_HAS_EXCEPTIONS=0 -Wno-unused-command-line-argument ^
 /I"%SRC%" /I"%VK_INC%" /I"%DXIL_INC%" ^
 /imsvc "%VC_DIR%\include" /imsvc "%EWDK_INC%\ucrt" /imsvc "%EWDK_INC%\shared" /imsvc "%EWDK_INC%\um"

echo [1/4] Compiling ARM64 epiumd12_vk_dev.cpp...
"%CLANG%" %ARM64_CFLAGS% /c "%SRC%\epiumd12_vk_dev.cpp" /Fo"%OUT%\epiumd12_vk_dev.obj" || exit /b 1

echo [2/4] Compiling ARM64 epiumd12_vk_entry.cpp...
"%CLANG%" %ARM64_CFLAGS% /c "%SRC%\epiumd12_vk_entry.cpp" /Fo"%OUT%\epiumd12_vk_entry.obj" || exit /b 1

echo [3/4] Linking ARM64 epiumd12_vk.dll ^(with dxil_spirv.lib^)...
"%LLD%" /NOLOGO /DLL /MACHINE:ARM64 /OPT:REF /OPT:ICF /DEF:"%SRC%\epiumd12_vk.def" ^
 /LIBPATH:"%VC_DIR%\lib\arm64" /LIBPATH:"%EWDK_LIB%\ucrt\arm64" /LIBPATH:"%EWDK_LIB%\um\arm64" ^
 "%OUT%\epiumd12_vk_dev.obj" "%OUT%\epiumd12_vk_entry.obj" "%DXIL_LIB_ARM64%" ^
 kernel32.lib user32.lib gdi32.lib advapi32.lib /OUT:"%OUT%\epiumd12_vk.dll" || exit /b 1

if defined CERT (
    echo Signing epiumd12_vk.dll...
    "%EWDK_BIN%\signtool.exe" sign /v /sha1 %CERT% /fd SHA256 "%OUT%\epiumd12_vk.dll" || exit /b 1
) else (
    echo Skipping signing ^(set CERT env var to test-sign^).
)

echo [4/4] Building and running x64 host unit test ^(umd12_host_test.exe^)...
set "TEST_SHADER_INC=%DEMO_GEN%"
if not exist "%DEMO_GEN%\tri_vs.h" (
    set "TEST_SHADER_INC=%OUT%\test_gen"
    if not exist "%OUT%\test_gen" mkdir "%OUT%\test_gen"
    "%EWDK_BIN%\dxc.exe" -nologo -T vs_6_0 -E VSMain     -Fh "%OUT%\test_gen\tri_vs.h"      -Vn g_TriVs     "%DEMO_TOOLS%\triangle.hlsl" || exit /b 1
    "%EWDK_BIN%\dxc.exe" -nologo -T ps_6_0 -E PSMain     -Fh "%OUT%\test_gen\tri_ps.h"      -Vn g_TriPs     "%DEMO_TOOLS%\triangle.hlsl" || exit /b 1
    "%EWDK_BIN%\dxc.exe" -nologo -T vs_6_0 -E VSAnimMain -Fh "%OUT%\test_gen\tri_anim_vs.h" -Vn g_TriAnimVs "%DEMO_TOOLS%\triangle.hlsl" || exit /b 1
    "%EWDK_BIN%\dxc.exe" -nologo -T cs_6_0 -E CSMain     -Fh "%OUT%\test_gen\comp_cs.h"     -Vn g_CompCs    "%DEMO_TOOLS%\compute.hlsl"  || exit /b 1
)

set X64_CFLAGS=--target=x86_64-pc-windows-msvc /MT /nologo /utf-8 /W3 /EHs-c- /GR- /clang:-std=c++17 /permissive- /O2 ^
 -D_CRT_SECURE_NO_WARNINGS -D_HAS_EXCEPTIONS=0 -Wno-unused-command-line-argument ^
 /I"%SRC%" /I"%DXIL_INC%" /I"%TEST_SHADER_INC%" ^
 /imsvc "%VC_DIR%\include" /imsvc "%EWDK_INC%\ucrt" /imsvc "%EWDK_INC%\shared" /imsvc "%EWDK_INC%\um"

"%CLANG%" %X64_CFLAGS% /c "%SRC%\umd12_host_test.cpp" /Fo"%OUT%\umd12_host_test.obj" || exit /b 1
"%LLD%" /NOLOGO /MACHINE:X64 /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF ^
 /LIBPATH:"%VC_DIR%\lib\x64" /LIBPATH:"%EWDK_LIB%\ucrt\x64" /LIBPATH:"%EWDK_LIB%\um\x64" ^
 "%OUT%\umd12_host_test.obj" "%DXIL_LIB_X64%" kernel32.lib advapi32.lib /OUT:"%OUT%\umd12_host_test.exe" || exit /b 1

"%OUT%\umd12_host_test.exe" || exit /b 1

dir "%OUT%\epiumd12_vk.dll"
echo BUILD_OK
