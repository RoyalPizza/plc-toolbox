@echo off
rem ---------------------------------------------------------------------------
rem  Finds the MSVC toolchain and sets the shared compiler flags.
rem
rem  This is not a build script. Call it from one:
rem      call ..\setup_msvc.bat [debug|release]
rem
rem  On success it leaves these set for the caller:
rem      PLC_CONFIG      debug or release
rem      PLC_CFLAGS      our own C++ sources   (/W4, warnings matter)
rem      PLC_CFLAGS_TP   third-party C++       (/W0, not our problem)
rem      PLC_CFLAGS_C    third-party C         (/W0, sqlite only)
rem      PLC_LDFLAGS     linker flags
rem ---------------------------------------------------------------------------

set "PLC_CONFIG=%~1"
if "%PLC_CONFIG%"=="" set "PLC_CONFIG=debug"

if /i "%PLC_CONFIG%"=="debug"   goto :flags_debug
if /i "%PLC_CONFIG%"=="release" goto :flags_release
echo [setup] ERROR: unknown configuration "%PLC_CONFIG%". Use debug or release.
exit /b 1

:flags_debug
set "PLC_CFLAGS=/nologo /c /W4 /WX /DUNICODE /D_UNICODE /EHsc /std:c++20 /utf-8 /Zi /Od /MTd /D_CRT_SECURE_NO_WARNINGS"
set "PLC_CFLAGS_TP=/nologo /c /W0 /EHsc /std:c++20 /utf-8 /Zi /Od /MTd /D_CRT_SECURE_NO_WARNINGS"
set "PLC_CFLAGS_C=/nologo /c /W0 /Zi /Od /MTd /D_CRT_SECURE_NO_WARNINGS"
set "PLC_LDFLAGS=/nologo /DEBUG"
goto :have_flags

:flags_release
set "PLC_CFLAGS=/nologo /c /W4 /WX /DUNICODE /D_UNICODE /EHsc /std:c++20 /utf-8 /O2 /MT /DNDEBUG /D_CRT_SECURE_NO_WARNINGS"
set "PLC_CFLAGS_TP=/nologo /c /W0 /EHsc /std:c++20 /utf-8 /O2 /MT /DNDEBUG /D_CRT_SECURE_NO_WARNINGS"
set "PLC_CFLAGS_C=/nologo /c /W0 /O2 /MT /DNDEBUG /D_CRT_SECURE_NO_WARNINGS"
set "PLC_LDFLAGS=/nologo"
goto :have_flags

:have_flags
rem  vcvars64 is slow and this script gets called once per product, so skip it
rem  if the compiler is already on the path.
where cl.exe >nul 2>&1
if not errorlevel 1 goto :ready

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :no_vswhere

set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH goto :no_msvc

if not exist "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" goto :no_msvc
rem  stderr is swallowed too: vcvars64 shells out to its own copy of vswhere and
rem  complains on the way past. The checks below are what actually decide.
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 goto :no_msvc

where cl.exe >nul 2>&1
if errorlevel 1 goto :no_msvc

:ready
echo [setup] MSVC ready, configuration: %PLC_CONFIG%
exit /b 0

:no_vswhere
echo [setup] ERROR: vswhere.exe not found at
echo [setup]        %VSWHERE%
echo [setup]        Install Visual Studio or the Visual Studio Build Tools.
exit /b 1

:no_msvc
echo [setup] ERROR: no MSVC x64 toolset found.
echo [setup]        Install the "Desktop development with C++" workload.
exit /b 1
