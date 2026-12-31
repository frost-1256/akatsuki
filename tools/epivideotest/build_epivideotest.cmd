@echo off
rem Builds epivideotest.exe for Windows ARM64 with EWDK (H:) and LLVM.
setlocal
set EWDK=H:
set MSVC=
for /d %%D in ("%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\*") do set MSVC=%%D
if not defined MSVC for /d %%D in ("%EWDK%\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\*") do set MSVC=%%D
if not defined MSVC (
    echo ERROR: MSVC toolchain not found under %EWDK%
    exit /b 1
)
set SDK_INC=%EWDK%\Program Files\Windows Kits\10\Include\10.0.28000.0
set SDK_LIB=%EWDK%\Program Files\Windows Kits\10\Lib\10.0.28000.0
set OUT=%~dp0..\..\build\epivideotest
if not exist "%OUT%" mkdir "%OUT%"
"C:\Program Files\LLVM\bin\clang-cl.exe" --target=aarch64-pc-windows-msvc -fuse-ld=lld /nologo /O2 /MT /EHsc /utf-8 /W3 /std:c++17 /DUNICODE /D_UNICODE -D_CRT_SECURE_NO_WARNINGS ^
    /imsvc "%MSVC%\include" /imsvc "%SDK_INC%\ucrt" /imsvc "%SDK_INC%\um" /imsvc "%SDK_INC%\shared" /imsvc "%SDK_INC%\winrt" ^
    "%~dp0epivideotest.cpp" /Fo"%OUT%\epivideotest.obj" /Fe:"%OUT%\epivideotest.exe" ^
    /link /MACHINE:ARM64 /LIBPATH:"%MSVC%\lib\arm64" /LIBPATH:"%SDK_LIB%\ucrt\arm64" /LIBPATH:"%SDK_LIB%\um\arm64" ^
    kernel32.lib user32.lib d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib || exit /b 1
dir "%OUT%\epivideotest.exe"
echo BUILD_OK
