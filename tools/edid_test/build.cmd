@echo off
rem Build the host EDID test with the EWDK (x64 host compiler). Usage: build.cmd <EWDK drive letter, e.g. H>
setlocal
call %1:\BuildEnv\SetupBuildEnv.cmd amd64 >nul 2>&1
@echo off
rem The EWDK build env targets drivers; add the user-mode UCRT/UM paths for this host tool.
set "K=%1:\Program Files\Windows Kits\10"
set "INCLUDE=%INCLUDE%;%K%\Include\10.0.28000.0\ucrt;%K%\Include\10.0.28000.0\um;%K%\Include\10.0.28000.0\shared"
set "LIB=%LIB%;%K%\Lib\10.0.28000.0\ucrt\x64;%K%\Lib\10.0.28000.0\um\x64"
set OUT=%~dp0..\..\build\edid_test
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /EHsc /W4 /WX /std:c++17 /Fo"%OUT%\\" /Fe"%OUT%\edid_test.exe" "%~dp0edid_test.cxx" "%~dp0..\..\src\epinephrine\epi_edid.cxx"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /Fo"%OUT%\\" /Fe"%OUT%\refresh_test.exe" "%~dp0refresh_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
cl /nologo /EHsc /W4 /WX /std:c++17 /Fo"%OUT%\\" /Fe"%OUT%\dsi_boost_test.exe" "%~dp0dsi_boost_test.cxx"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\edid_test.exe" "%~dp0pcfg_spacewar.xml" "%~dp0golden_shp1c70.hex"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\refresh_test.exe"
if not "%errorlevel%"=="0" exit /b 1
"%OUT%\dsi_boost_test.exe"
exit /b %errorlevel%
