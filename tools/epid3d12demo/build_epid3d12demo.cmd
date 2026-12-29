@echo off
setlocal

set "TOOL_DIR=%~dp0"
if "%TOOL_DIR:~-1%"=="\" set "TOOL_DIR=%TOOL_DIR:~0,-1%"
for %%I in ("%TOOL_DIR%\..\..") do set "REPO_ROOT=%%~fI"
set "OUT_DIR=%REPO_ROOT%\build\epid3d12demo"
set "GEN_DIR=%OUT_DIR%\gen"

if not defined EWDK set "EWDK=H:"
if not defined MSVC_VER set "MSVC_VER=14.51.36231"
if not defined SDK_VER set "SDK_VER=10.0.28000.0"
if not defined LLVM_BIN set "LLVM_BIN=C:\Program Files\LLVM\bin"

set "DXC=%EWDK%\Program Files\Windows Kits\10\bin\%SDK_VER%\x64\dxc.exe"
set "CLANG=%LLVM_BIN%\clang-cl.exe"
set "MSVC_INC=%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\%MSVC_VER%\include"
set "MSVC_LIB=%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\%MSVC_VER%\lib\arm64"
set "SDK_INC=%EWDK%\Program Files\Windows Kits\10\Include\%SDK_VER%"
set "SDK_LIB=%EWDK%\Program Files\Windows Kits\10\Lib\%SDK_VER%"

if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
if not exist "%GEN_DIR%" mkdir "%GEN_DIR%"

echo [1/3] Compiling HLSL SM 6.0 -> DXIL headers with dxc.exe...
"%DXC%" -nologo -T vs_6_0 -E VSMain     -Fh "%GEN_DIR%\tri_vs.h"      -Vn g_TriVs     "%TOOL_DIR%\triangle.hlsl" || exit /b 1
"%DXC%" -nologo -T ps_6_0 -E PSMain     -Fh "%GEN_DIR%\tri_ps.h"      -Vn g_TriPs     "%TOOL_DIR%\triangle.hlsl" || exit /b 1
"%DXC%" -nologo -T vs_6_0 -E VSAnimMain -Fh "%GEN_DIR%\tri_anim_vs.h" -Vn g_TriAnimVs "%TOOL_DIR%\triangle.hlsl" || exit /b 1
"%DXC%" -nologo -T cs_6_0 -E CSMain     -Fh "%GEN_DIR%\comp_cs.h"     -Vn g_CompCs    "%TOOL_DIR%\compute.hlsl"  || exit /b 1

echo [2/3] Compiling epid3d12demo.exe for Windows ARM64...
"%CLANG%" --target=aarch64-pc-windows-msvc -fuse-ld=lld /nologo /std:c++17 /O2 /MT /EHsc /D_CRT_SECURE_NO_WARNINGS ^
    -Wno-nonportable-include-path -Wno-ignored-attributes -Wno-ignored-pragma-intrinsic -Wno-pragma-pack ^
    /I"%GEN_DIR%" ^
    /I"%TOOL_DIR%" ^
    /I"%MSVC_INC%" ^
    /I"%SDK_INC%\ucrt" ^
    /I"%SDK_INC%\um" ^
    /I"%SDK_INC%\shared" ^
    "%TOOL_DIR%\epid3d12demo.cpp" ^
    /Fo"%OUT_DIR%\epid3d12demo.obj" ^
    /Fe:"%OUT_DIR%\epid3d12demo.exe" ^
    /link /MACHINE:ARM64 ^
    /LIBPATH:"%MSVC_LIB%" ^
    /LIBPATH:"%SDK_LIB%\ucrt\arm64" ^
    /LIBPATH:"%SDK_LIB%\um\arm64" ^
    d3d12.lib dxgi.lib kernel32.lib user32.lib || exit /b 1

echo [3/3] Built %OUT_DIR%\epid3d12demo.exe OK!
endlocal
