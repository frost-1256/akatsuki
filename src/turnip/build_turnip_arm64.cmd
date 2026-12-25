@echo off
setlocal
set "MSVC_ROOT=H:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.51.36231"
set "WK_INC=H:\Program Files\Windows Kits\10\Include\10.0.28000.0"
set "WK_LIB=H:\Program Files\Windows Kits\10\Lib\10.0.28000.0"
set "INCLUDE=%MSVC_ROOT%\include;%WK_INC%\ucrt;%WK_INC%\um;%WK_INC%\shared"
set "LIB=%MSVC_ROOT%\lib\ARM64;%WK_LIB%\ucrt\arm64;%WK_LIB%\um\arm64"
set "PATH=C:\Program Files\LLVM\bin;C:\Users\spring\Desktop\spacewar_woa\build-tools\glslang-x64\bin;C:\Users\spring\AppData\Local\Microsoft\WinGet\Packages\WinFlexBison.win_flex_bison_Microsoft.Winget.Source_8wekyb3d8bbwe;%PATH%"

set "MESA_SRC=C:\Users\spring\Desktop\spacewar_woa\akatsuki-vendor\mesa"
set "BUILD_DIR=C:\Users\spring\Desktop\spacewar_woa\akatsuki-vendor\build-turnip-arm64"
set "CROSS_FILE=C:\Users\spring\Desktop\spacewar_woa\akatsuki-vendor\win-arm64-clang-cl.txt"

if "%1"=="compile" goto :do_compile
meson setup "%BUILD_DIR%" "%MESA_SRC%" ^
  --cross-file "%CROSS_FILE%" ^
  --buildtype=release ^
  -Dplatforms=windows ^
  -Dvulkan-drivers=freedreno ^
  -Dfreedreno-kmds=epinephrine ^
  -Dgallium-drivers= ^
  -Dllvm=disabled ^
  -Dglx=disabled ^
  -Degl=disabled ^
  -Dgles1=disabled ^
  -Dgles2=disabled ^
  -Dopengl=false ^
  -Dshared-glapi=disabled ^
  -Dmicrosoft-clc=disabled ^
  -Dzstd=disabled ^
  -Dxmlconfig=disabled ^
  -Dperfetto=false ^
  -Dbuild-tests=false ^
  -Dzlib:default_library=static ^
  -Dstrip=false ^
  %2 %3 %4
exit /b %ERRORLEVEL%

:do_compile
ninja -C "%BUILD_DIR%" -k 20 src/freedreno/vulkan/vulkan_freedreno.dll
exit /b %ERRORLEVEL%

