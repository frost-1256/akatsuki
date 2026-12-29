@echo off
setlocal

set "SCRIPT_DIR=%~dp0"
if "%SCRIPT_DIR:~-1%"=="\" set "SCRIPT_DIR=%SCRIPT_DIR:~0,-1%"
for %%I in ("%SCRIPT_DIR%\..\..") do set "REPO_ROOT=%%~fI"
for %%I in ("%REPO_ROOT%\..") do set "WS_ROOT=%%~fI"

if not defined VKD3D_SRC set "VKD3D_SRC=%WS_ROOT%\akatsuki-vendor\vkd3d-proton"
if not defined BUILD_DIR set "BUILD_DIR=%WS_ROOT%\akatsuki-vendor\build-vkd3d-proton-arm64"
if not defined OUT_DIR set "OUT_DIR=%REPO_ROOT%\build\vkd3d"
if not defined LLVM_MINGW_BIN set "LLVM_MINGW_BIN=%WS_ROOT%\build-tools\llvm-mingw\bin"
if not defined GLSLANG_BIN set "GLSLANG_BIN=%WS_ROOT%\build-tools\glslang-x64\bin"
if not defined SIGNTOOL set "SIGNTOOL=H:\Program Files\Windows Kits\10\bin\10.0.28000.0\x64\signtool.exe"

set "CROSS_FILE=%SCRIPT_DIR%\win-arm64-llvm-mingw.txt"
set "NATIVE_FILE=%SCRIPT_DIR%\native-win.txt"
set "PATH=%LLVM_MINGW_BIN%;%GLSLANG_BIN%;%PATH%"

if "%1"=="compile" goto :do_compile
if "%1"=="install" goto :do_install
if "%1"=="all" goto :do_all

:do_setup
meson setup "%BUILD_DIR%" "%VKD3D_SRC%" ^
  --cross-file "%CROSS_FILE%" ^
  --native-file "%NATIVE_FILE%" ^
  --buildtype=release ^
  -Denable_tests=false ^
  -Denable_extras=false ^
  -Dstrip=false ^
  %2 %3 %4 %5
exit /b %ERRORLEVEL%

:do_compile
ninja -C "%BUILD_DIR%" libs/d3d12/d3d12.dll libs/d3d12core/d3d12core.dll
exit /b %ERRORLEVEL%

:do_install
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
copy /y "%BUILD_DIR%\libs\d3d12\d3d12.dll" "%OUT_DIR%\d3d12.dll" || exit /b 1
copy /y "%BUILD_DIR%\libs\d3d12core\d3d12core.dll" "%OUT_DIR%\d3d12core.dll" || exit /b 1
if defined CERT (
  "%SIGNTOOL%" sign /fd sha256 /s My /sha1 "%CERT%" "%OUT_DIR%\d3d12.dll" || exit /b 1
  "%SIGNTOOL%" sign /fd sha256 /s My /sha1 "%CERT%" "%OUT_DIR%\d3d12core.dll" || exit /b 1
)
echo Installed ARM64 d3d12.dll + d3d12core.dll into %OUT_DIR%
exit /b 0

:do_all
if not exist "%BUILD_DIR%\build.ninja" (
  call "%~f0" setup || exit /b 1
)
call "%~f0" compile || exit /b 1
call "%~f0" install || exit /b 1
exit /b 0
