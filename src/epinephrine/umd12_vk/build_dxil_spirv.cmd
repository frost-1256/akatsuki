@echo off
setlocal EnableDelayedExpansion

for %%I in ("%~dp0..\..\..\..") do set "ROOT=%%~fI"
set "DXIL_SRC=%ROOT%\akatsuki-vendor\vkd3d-proton\subprojects\dxil-spirv"
set "DXBC_SRC=%DXIL_SRC%\subprojects\dxbc-spirv"

if not exist "%DXIL_SRC%\dxil_spirv_c.cpp" (
    echo ERROR: dxil-spirv source not found at "%DXIL_SRC%"
    exit /b 1
)

if not defined EWDK set "EWDK=H:"
if not defined LLVM_BIN set "LLVM_BIN=C:\Program Files\LLVM\bin"

set "EWDK_INC=%EWDK%\Program Files\Windows Kits\10\Include\10.0.28000.0"
if not exist "%EWDK_INC%\ucrt\stdio.h" (
    for /d %%D in ("%EWDK%\Program Files\Windows Kits\10\Include\*") do set "EWDK_INC=%%D"
)

set "VC_DIR="
for /d %%D in ("%EWDK%\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\*") do set "VC_DIR=%%D"
if not defined VC_DIR for /d %%D in ("%EWDK%\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\*") do set "VC_DIR=%%D"
if not defined VC_DIR (
    echo ERROR: MSVC toolchain not found under %EWDK%\Program Files\Microsoft Visual Studio\{18,2022}
    exit /b 1
)

set "CLANG=%LLVM_BIN%\clang-cl.exe"
set "LLVMLIB=%LLVM_BIN%\llvm-lib.exe"
if not exist "%CLANG%" (
    echo ERROR: clang-cl.exe not found at "%CLANG%"
    exit /b 1
)
if not exist "%LLVMLIB%" (
    echo ERROR: llvm-lib.exe not found at "%LLVMLIB%"
    exit /b 1
)

set "TARGET_ARCH=%~1"
if "%TARGET_ARCH%"=="" set "TARGET_ARCH=all"

if /i "%TARGET_ARCH%"=="all" (
    call :build_arch arm64 || exit /b 1
    call :build_arch x64 || exit /b 1
    echo DXIL_SPIRV_BUILD_ALL_OK
    exit /b 0
)
if /i "%TARGET_ARCH%"=="arm64" (
    call :build_arch arm64 || exit /b 1
    exit /b 0
)
if /i "%TARGET_ARCH%"=="x64" (
    call :build_arch x64 || exit /b 1
    exit /b 0
)

echo Usage: %~nx0 [arm64^|x64^|all]
exit /b 1

:build_arch
set "ARCH=%~1"
if /i "%ARCH%"=="arm64" (
    set "TRIPLE=aarch64-pc-windows-msvc"
    set "OUT_DIR=%ROOT%\akatsuki-vendor\build-dxil-spv-arm64"
) else (
    set "TRIPLE=x86_64-pc-windows-msvc"
    set "OUT_DIR=%ROOT%\akatsuki-vendor\build-dxil-spv-x64"
)

set "OBJ_DIR=%OUT_DIR%\obj"
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
if not exist "%OBJ_DIR%" mkdir "%OBJ_DIR%"

echo === Building dxil_spirv.lib ^(%ARCH% / %TRIPLE%^) ===

set "COMMON_FLAGS=--target=%TRIPLE% /MT /nologo /utf-8 /EHs-c- /GR- /permissive- /O2 /Gw /w -D_CRT_SECURE_NO_WARNINGS -DNOMINMAX -D_HAS_EXCEPTIONS=0 -Wno-unused-command-line-argument /imsvc "%VC_DIR%\include" /imsvc "%EWDK_INC%\ucrt" /imsvc "%EWDK_INC%\shared" /imsvc "%EWDK_INC%\um""

set "DXIL_FLAGS=%COMMON_FLAGS% /clang:-std=c++14 -DAMD_EXTENSIONS -DHAVE_LLVMBC /I"%DXIL_SRC%" /I"%DXIL_SRC%\bc" /I"%DXIL_SRC%\debug" /I"%DXIL_SRC%\util" /I"%DXIL_SRC%\third_party\bc-decoder" /I"%DXIL_SRC%\third_party\glslang-spirv" /I"%DXIL_SRC%\third_party\spirv-headers\include\spirv\unified1""

set "DXBC_BRIDGE_FLAGS=%COMMON_FLAGS% /clang:-std=c++17 -DAMD_EXTENSIONS -DHAVE_LLVMBC -DDXBC_SPV_ENABLE_SM5 /I"%DXIL_SRC%" /I"%DXIL_SRC%\bc" /I"%DXIL_SRC%\debug" /I"%DXIL_SRC%\util" /I"%DXIL_SRC%\third_party\bc-decoder" /I"%DXIL_SRC%\third_party\glslang-spirv" /I"%DXIL_SRC%\third_party\spirv-headers\include\spirv\unified1" /I"%DXBC_SRC%""

set "DXBC_FLAGS=%COMMON_FLAGS% /clang:-std=c++17 -DDXBC_SPV_ENABLE_SM5 /I"%DXBC_SRC%""

set "DXIL_FILES=dxil_spirv_c.cpp third_party\bc-decoder\llvm_decoder.cpp third_party\glslang-spirv\SpvBuilder.cpp bc\value.cpp bc\instruction.cpp bc\function.cpp bc\context.cpp bc\type.cpp bc\module.cpp bc\metadata.cpp bc\disassembler.cpp spirv_module.cpp descriptor_qa.cpp spirv_module_instrumentation.cpp memory_stream.cpp llvm_bitcode_parser.cpp dxil_converter.cpp cfg_structurizer.cpp cfg_structurizer_debug.cpp cfg_structurizer_operations.cpp cfg_structurizer_passes.cpp cfg_structurizer_traversal.cpp node_pool.cpp node.cpp dxil_parser.cpp opcodes\dxil\dxil_ags.cpp opcodes\dxil\dxil_nvapi.cpp opcodes\dxil\dxil_common.cpp opcodes\dxil\dxil_resources.cpp opcodes\dxil\dxil_compute.cpp opcodes\dxil\dxil_arithmetic.cpp opcodes\dxil\dxil_pixel_ops.cpp opcodes\dxil\dxil_geometry.cpp opcodes\dxil\dxil_tessellation.cpp opcodes\dxil\dxil_waveops.cpp opcodes\dxil\dxil_sampling.cpp opcodes\dxil\dxil_buffer.cpp opcodes\dxil\dxil_ray_tracing.cpp opcodes\dxil\dxil_mesh.cpp opcodes\dxil\dxil_workgraph.cpp opcodes\opcodes_llvm_builtins.cpp opcodes\opcodes_dxil_builtins.cpp util\thread_local_allocator.cpp debug\logging.cpp"

set "DXBC_FILES=dxbc\dxbc_api.cpp dxbc\dxbc_container.cpp dxbc\dxbc_converter.cpp dxbc\dxbc_disasm.cpp dxbc\dxbc_interface.cpp dxbc\dxbc_io_map.cpp dxbc\dxbc_parser.cpp dxbc\dxbc_registers.cpp dxbc\dxbc_resources.cpp dxbc\dxbc_signature.cpp dxbc\dxbc_types.cpp ir\ir.cpp ir\ir_builder.cpp ir\ir_disasm.cpp ir\ir_divergence.cpp ir\ir_dominance.cpp ir\ir_legalize.cpp ir\ir_serialize.cpp ir\ir_utils.cpp ir\passes\ir_pass_arithmetic.cpp ir\passes\ir_pass_buffer_indexing.cpp ir\passes\ir_pass_buffer_kind.cpp ir\passes\ir_pass_cfg_cleanup.cpp ir\passes\ir_pass_cfg_convert.cpp ir\passes\ir_pass_conditions.cpp ir\passes\ir_pass_cse.cpp ir\passes\ir_pass_derivative.cpp ir\passes\ir_pass_descriptor_indexing.cpp ir\passes\ir_pass_eval.cpp ir\passes\ir_pass_function.cpp ir\passes\ir_pass_lower_consume.cpp ir\passes\ir_pass_lower_io.cpp ir\passes\ir_pass_lower_min16.cpp ir\passes\ir_pass_propagate_resource_types.cpp ir\passes\ir_pass_propagate_types.cpp ir\passes\ir_pass_remove_unused.cpp ir\passes\ir_pass_scalarize.cpp ir\passes\ir_pass_scratch.cpp ir\passes\ir_pass_ssa.cpp ir\passes\ir_pass_sync.cpp util\util_float16.cpp util\util_log.cpp util\util_md5.cpp util\util_swizzle.cpp"

where ninja >nul 2>nul
if !errorlevel! equ 0 (
    call :build_with_ninja || exit /b 1
) else (
    call :build_sequential || exit /b 1
)

if not exist "%OUT_DIR%\dxil_spirv.lib" (
    echo ERROR: "%OUT_DIR%\dxil_spirv.lib" was not produced!
    exit /b 1
)
dir "%OUT_DIR%\dxil_spirv.lib"
echo BUILT %OUT_DIR%\dxil_spirv.lib OK
exit /b 0

:build_with_ninja
set "NINJA_FILE=%OUT_DIR%\build.ninja"
set "RSP_FILE=%OUT_DIR%\objs.rsp"
> "%NINJA_FILE%" (
    echo rule cxx_dxil
    echo   command = "%CLANG%" %DXIL_FLAGS% /c "$in" /Fo"$out"
    echo   description = CXX[dxil/%ARCH%] $in
    echo.
    echo rule cxx_bridge
    echo   command = "%CLANG%" %DXBC_BRIDGE_FLAGS% /c "$in" /Fo"$out"
    echo   description = CXX[bridge/%ARCH%] $in
    echo.
    echo rule cxx_dxbc
    echo   command = "%CLANG%" %DXBC_FLAGS% /c "$in" /Fo"$out"
    echo   description = CXX[dxbc/%ARCH%] $in
    echo.
)

> "%RSP_FILE%" type nul

for %%F in (%DXIL_FILES%) do (
    set "REL=%%F"
    set "SAFE=!REL:\=_!"
    set "OBJ=%OBJ_DIR%\dxil_!SAFE:.cpp=.obj!"
    set "IN_N=%DXIL_SRC%\%%F"
    set "IN_N=!IN_N::=$:!"
    set "OUT_N=!OBJ::=$:!"
    >> "%NINJA_FILE%" echo build !OUT_N!: cxx_dxil !IN_N!
    >> "%RSP_FILE%" echo "!OBJ!"
)

set "OBJ=%OBJ_DIR%\bridge_bc_module_dxbc_ir.obj"
set "IN_N=%DXIL_SRC%\bc\module_dxbc_ir.cpp"
set "IN_N=!IN_N::=$:!"
set "OUT_N=!OBJ::=$:!"
>> "%NINJA_FILE%" echo build !OUT_N!: cxx_bridge !IN_N!
>> "%RSP_FILE%" echo "!OBJ!"

for %%F in (%DXBC_FILES%) do (
    set "REL=%%F"
    set "SAFE=!REL:\=_!"
    set "OBJ=%OBJ_DIR%\dxbc_!SAFE:.cpp=.obj!"
    set "IN_N=%DXBC_SRC%\%%F"
    set "IN_N=!IN_N::=$:!"
    set "OUT_N=!OBJ::=$:!"
    >> "%NINJA_FILE%" echo build !OUT_N!: cxx_dxbc !IN_N!
    >> "%RSP_FILE%" echo "!OBJ!"
)

ninja -f "%NINJA_FILE%" || exit /b 1
echo AR[%ARCH%] "%OUT_DIR%\dxil_spirv.lib"
"%LLVMLIB%" /nologo /out:"%OUT_DIR%\dxil_spirv.lib" @"%RSP_FILE%" || exit /b 1
exit /b 0

:build_sequential
set "RSP_FILE=%OUT_DIR%\objs.rsp"
> "%RSP_FILE%" type nul

for %%F in (%DXIL_FILES%) do (
    set "REL=%%F"
    set "SAFE=!REL:\=_!"
    set "OBJ=%OBJ_DIR%\dxil_!SAFE:.cpp=.obj!"
    "%CLANG%" %DXIL_FLAGS% /c "%DXIL_SRC%\%%F" /Fo"!OBJ!" || exit /b 1
    >> "%RSP_FILE%" echo "!OBJ!"
)

set "OBJ=%OBJ_DIR%\bridge_bc_module_dxbc_ir.obj"
"%CLANG%" %DXBC_BRIDGE_FLAGS% /c "%DXIL_SRC%\bc\module_dxbc_ir.cpp" /Fo"!OBJ!" || exit /b 1
>> "%RSP_FILE%" echo "!OBJ!"

for %%F in (%DXBC_FILES%) do (
    set "REL=%%F"
    set "SAFE=!REL:\=_!"
    set "OBJ=%OBJ_DIR%\dxbc_!SAFE:.cpp=.obj!"
    "%CLANG%" %DXBC_FLAGS% /c "%DXBC_SRC%\%%F" /Fo"!OBJ!" || exit /b 1
    >> "%RSP_FILE%" echo "!OBJ!"
)

"%LLVMLIB%" /nologo /out:"%OUT_DIR%\dxil_spirv.lib" @"%RSP_FILE%"
exit /b !errorlevel!
