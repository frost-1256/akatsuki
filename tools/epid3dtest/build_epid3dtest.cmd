@echo off
rem Builds epid3dtest.exe for Windows ARM64 with the EWDK (H:) and LLVM. Run it on the phone only.
setlocal
set EWDK=H:
for /d %%D in ("%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\*") do set MSVC=%%D
set SDK_INC=%EWDK%\Program Files\Windows Kits\10\Include\10.0.28000.0
set SDK_LIB=%EWDK%\Program Files\Windows Kits\10\Lib\10.0.28000.0
set OUT=%~dp0..\..\build\epid3dtest
if not exist "%OUT%" mkdir "%OUT%"
"C:\Program Files\LLVM\bin\clang-cl.exe" --target=aarch64-pc-windows-msvc -fuse-ld=lld /nologo /O2 /MT /EHsc /utf-8 /W3 /std:c++17 /DUNICODE /D_UNICODE -D_CRT_SECURE_NO_WARNINGS ^
    /imsvc "%MSVC%\include" /imsvc "%SDK_INC%\ucrt" /imsvc "%SDK_INC%\um" /imsvc "%SDK_INC%\shared" /imsvc "%SDK_INC%\winrt" ^
    "%~dp0epid3dtest.cpp" /Fo"%OUT%\epid3dtest.obj" /Fe:"%OUT%\epid3dtest.exe" ^
    /link /MACHINE:ARM64 /LIBPATH:"%MSVC%\lib\arm64" /LIBPATH:"%SDK_LIB%\ucrt\arm64" /LIBPATH:"%SDK_LIB%\um\arm64" ^
    kernel32.lib user32.lib gdi32.lib d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib dwmapi.lib || exit /b 1
echo BUILD_OK
