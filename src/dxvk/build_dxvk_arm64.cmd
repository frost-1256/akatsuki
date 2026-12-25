@echo off
setlocal
set "MSVC_ROOT=H:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.51.36231"
set "WK_INC=H:\Program Files\Windows Kits\10\Include\10.0.28000.0"
set "WK_LIB=H:\Program Files\Windows Kits\10\Lib\10.0.28000.0"
set "WK_BIN=H:\Program Files\Windows Kits\10\bin\10.0.28000.0\x64"
set "INCLUDE=%MSVC_ROOT%\include;%WK_INC%\ucrt;%WK_INC%\um;%WK_INC%\shared"
set "LIB=%MSVC_ROOT%\lib\ARM64;%WK_LIB%\ucrt\arm64;%WK_LIB%\um\arm64"
set "PATH=C:\Program Files\LLVM\bin;C:\Users\spring\Desktop\spacewar_woa\build-tools\glslang-x64\bin;%WK_BIN%;%PATH%"

set "DXVK_SRC=C:\Users\spring\Desktop\spacewar_woa\akatsuki-vendor\dxvk"
set "BUILD_DIR=C:\Users\spring\Desktop\spacewar_woa\akatsuki-vendor\build-dxvk-arm64"
set "CROSS_FILE=C:\Users\spring\Desktop\spacewar_woa\akatsuki-vendor\win-arm64-clang-cl.txt"

if "%1"=="compile" goto :do_compile
meson setup "%BUILD_DIR%" "%DXVK_SRC%" ^
  --cross-file "%CROSS_FILE%" ^
  --buildtype=release ^
  -Denable_dxgi=true ^
  -Denable_d3d11=true ^
  -Denable_d3d8=false ^
  -Denable_d3d9=false ^
  -Denable_d3d10=false ^
  -Dstrip=false ^
  %2 %3 %4
exit /b %ERRORLEVEL%

:do_compile
ninja -C "%BUILD_DIR%" -k 10 src/dxgi/dxgi.dll src/d3d11/d3d11.dll
exit /b %ERRORLEVEL%
