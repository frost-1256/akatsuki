@echo off
setlocal
set DIR=C:\Users\spring\Desktop\spacewar_woa\akatsuki-vendor\epid3d11demo
set FXC="H:\Program Files\Windows Kits\10\bin\10.0.28000.0\x64\fxc.exe"
set CLANG="C:\Program Files\LLVM\bin\clang-cl.exe"
set EWDK=H:

set MSVC_INC=%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.51.36231\include
set MSVC_LIB=%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.51.36231\lib\arm64
set SDK_INC=%EWDK%\Program Files\Windows Kits\10\Include\10.0.28000.0
set SDK_LIB=%EWDK%\Program Files\Windows Kits\10\Lib\10.0.28000.0

echo [1/3] Compiling HLSL -> DXBC headers...
%FXC% /nologo /T vs_4_0 /E VSMain /Fh "%DIR%\cube_vs.h" /Vn g_CubeVs "%DIR%\cube.hlsl" || exit /b 1
%FXC% /nologo /T ps_4_0 /E PSMain /Fh "%DIR%\cube_ps.h" /Vn g_CubePs "%DIR%\cube.hlsl" || exit /b 1

echo [2/3] Compiling epid3d11demo.exe for Windows ARM64...
%CLANG% --target=aarch64-pc-windows-msvc -fuse-ld=lld /nologo /O2 /MT /EHsc /D_CRT_SECURE_NO_WARNINGS -Wno-nonportable-include-path -Wno-ignored-attributes -Wno-ignored-pragma-intrinsic -Wno-pragma-pack ^
    /I"%DIR%" ^
    /I"%MSVC_INC%" ^
    /I"%SDK_INC%\ucrt" ^
    /I"%SDK_INC%\um" ^
    /I"%SDK_INC%\shared" ^
    "%DIR%\epid3d11demo.cpp" ^
    /Fe:"%DIR%\epid3d11demo.exe" ^
    /link /MACHINE:ARM64 ^
    /LIBPATH:"%MSVC_LIB%" ^
    /LIBPATH:"%SDK_LIB%\ucrt\arm64" ^
    /LIBPATH:"%SDK_LIB%\um\arm64" ^
    kernel32.lib user32.lib gdi32.lib d3d11.lib dxgi.lib || exit /b 1

echo [3/3] Built %DIR%\epid3d11demo.exe OK!
