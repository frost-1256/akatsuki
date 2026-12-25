@echo off
setlocal
set ROOT=C:\Users\spring\Desktop\spacewar_woa\akatsuki-vendor
set DIR=%ROOT%\epivkprobe
set GLSLANG=C:\Users\spring\Desktop\spacewar_woa\build-tools\glslang-x64\bin\glslangValidator.exe
set CLANG="C:\Program Files\LLVM\bin\clang-cl.exe"
set EWDK=H:

set MSVC_INC=%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.51.36231\include
set MSVC_LIB=%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.51.36231\lib\arm64
set SDK_INC=%EWDK%\Program Files\Windows Kits\10\Include\10.0.28000.0
set SDK_LIB=%EWDK%\Program Files\Windows Kits\10\Lib\10.0.28000.0

echo [1/3] Compiling GLSL -> SPIR-V headers...
"%GLSLANG%" -V --vn tri_vert_spv "%DIR%\tri.vert" -o "%DIR%\tri_vert_spv.h" || exit /b 1
"%GLSLANG%" -V --vn tri_spin_vert_spv "%DIR%\tri_spin.vert" -o "%DIR%\tri_spin_vert_spv.h" || exit /b 1
"%GLSLANG%" -V --vn tri_frag_spv "%DIR%\tri.frag" -o "%DIR%\tri_frag_spv.h" || exit /b 1

echo [2/3] Compiling epivkprobe.exe for Windows ARM64...
%CLANG% --target=aarch64-pc-windows-msvc -fuse-ld=lld /nologo /O2 /MT /EHsc /D_CRT_SECURE_NO_WARNINGS -Wno-nonportable-include-path -Wno-ignored-attributes -Wno-ignored-pragma-intrinsic ^
    /I"%ROOT%\mesa\include" ^
    /I"%DIR%" ^
    /I"%MSVC_INC%" ^
    /I"%SDK_INC%\ucrt" ^
    /I"%SDK_INC%\um" ^
    /I"%SDK_INC%\shared" ^
    "%DIR%\epivkprobe.cpp" ^
    /Fe:"%DIR%\epivkprobe.exe" ^
    /link /MACHINE:ARM64 ^
    /LIBPATH:"%MSVC_LIB%" ^
    /LIBPATH:"%SDK_LIB%\ucrt\arm64" ^
    /LIBPATH:"%SDK_LIB%\um\arm64" ^
    kernel32.lib user32.lib gdi32.lib || exit /b 1

echo [3/3] Built %DIR%\epivkprobe.exe OK!
