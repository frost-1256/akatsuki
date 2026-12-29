@echo off
setlocal
for %%I in ("%~dp0..\..\..\..") do set ROOT=%%~fI
set SRC=%ROOT%\akatsuki\src\epinephrine\umd_vk
set OUT=%ROOT%\akatsuki\build\umd_vk
set DXBC_INC=%ROOT%\akatsuki-vendor\dxvk\subprojects\dxbc-spirv
set DXBC_LIB=%ROOT%\akatsuki-vendor\build-dxbc-spv-arm64\libdxbc_spv.a
if not exist "%DXBC_LIB%" set DXBC_LIB=%ROOT%\akatsuki-vendor\build-dxvk-arm64\subprojects\dxbc-spirv\libdxbc_spv.a
set VK_INC=%ROOT%\akatsuki-vendor\mesa\include

set EWDK_INC=H:\Program Files\Windows Kits\10\Include\10.0.28000.0
set EWDK_LIB=H:\Program Files\Windows Kits\10\Lib\10.0.28000.0
set VC_DIR=
for /d %%D in ("H:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\*") do set VC_DIR=%%D
if not defined VC_DIR for /d %%D in ("H:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\*") do set VC_DIR=%%D
if not defined VC_DIR (
    echo ERROR: MSVC toolchain not found under H:\Program Files\Microsoft Visual Studio\{18,2022}
    exit /b 1
)

if not exist "%OUT%" mkdir "%OUT%"

set CLANG="C:\Program Files\LLVM\bin\clang-cl.exe"
set LLD="C:\Program Files\LLVM\bin\lld-link.exe"

set CFLAGS=--target=aarch64-pc-windows-msvc /MT /nologo /utf-8 /W3 /EHs-c- /clang:-std=c++17 /permissive- /O2 /Gw ^
 -DDXBC_SPV_ENABLE_SM3 -DDXBC_SPV_ENABLE_SM5 -DDXBC_SPV_ENABLE_SPIRV -D_CRT_SECURE_NO_WARNINGS -Wno-unused-command-line-argument ^
 /I"%SRC%" /imsvc "%DXBC_INC%" /I"%VK_INC%" ^
 /imsvc "%VC_DIR%\include" /imsvc "%EWDK_INC%\ucrt" /imsvc "%EWDK_INC%\shared" /imsvc "%EWDK_INC%\um"

echo [1/4] Compiling epiumd_vk_dxbc.cpp...
%CLANG% %CFLAGS% /c "%SRC%\epiumd_vk_dxbc.cpp" /Fo"%OUT%\epiumd_vk_dxbc.obj" || exit /b 1

echo [2/4] Compiling epiumd_vk_dev.cpp...
%CLANG% %CFLAGS% /c "%SRC%\epiumd_vk_dev.cpp" /Fo"%OUT%\epiumd_vk_dev.obj" || exit /b 1

echo [3/4] Compiling epiumd_vk_entry.cpp...
%CLANG% %CFLAGS% /c "%SRC%\epiumd_vk_entry.cpp" /Fo"%OUT%\epiumd_vk_entry.obj" || exit /b 1

echo [4/4] Linking epiumd_vk.dll...
%LLD% /NOLOGO /DLL /MACHINE:ARM64 /OPT:REF /OPT:ICF /DEF:"%SRC%\epiumd_vk.def" ^
 /LIBPATH:"%VC_DIR%\lib\arm64" /LIBPATH:"%EWDK_LIB%\ucrt\arm64" /LIBPATH:"%EWDK_LIB%\um\arm64" ^
 "%OUT%\epiumd_vk_dxbc.obj" "%OUT%\epiumd_vk_dev.obj" "%OUT%\epiumd_vk_entry.obj" "%DXBC_LIB%" ^
 kernel32.lib user32.lib gdi32.lib advapi32.lib /OUT:"%OUT%\epiumd_vk.dll" || exit /b 1

if defined CERT (
    echo Signing epiumd_vk.dll...
    "H:\Program Files\Windows Kits\10\bin\10.0.28000.0\x64\signtool.exe" sign /v /sha1 %CERT% /fd SHA256 "%OUT%\epiumd_vk.dll" || exit /b 1
) else (
    echo Skipping signing ^(set CERT env var to test-sign^).
)

dir "%OUT%\epiumd_vk.dll"
echo BUILD_OK
