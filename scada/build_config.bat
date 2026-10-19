@echo off
rem ===========================================================================
rem build_config.bat - shared build settings for every project in the repo.
rem
rem Called by build.bat and by each project's build.bat. Sets up the MSVC
rem environment once per shell, then defines the compiler flags everything
rem else uses. Nothing here compiles anything.
rem
rem Usage:  call build_config.bat [debug|release]
rem ===========================================================================

rem --- Pick the configuration. Default is debug. --------------------------
set "HMI_CONFIG=%~1"
if "%HMI_CONFIG%"=="" set "HMI_CONFIG=debug"

if /i "%HMI_CONFIG%"=="debug"   goto config_ok
if /i "%HMI_CONFIG%"=="release" goto config_ok
echo ERROR: unknown configuration "%HMI_CONFIG%". Use debug or release.
exit /b 1
:config_ok

rem --- Repo root, with no trailing backslash. -----------------------------
set "HMI_ROOT=%~dp0"
if "%HMI_ROOT:~-1%"=="\" set "HMI_ROOT=%HMI_ROOT:~0,-1%"

rem --- Find MSVC, but only once per shell. --------------------------------
rem vcvars64.bat is slow and appends to PATH every time it runs, so skip it
rem if cl.exe already answers.
where cl.exe >nul 2>&1
if not errorlevel 1 goto compiler_ready

rem %ProgramFiles(x86)% has parentheses in its name, which confuses batch
rem inside if-blocks. Copy it to a plain name out here first.
set "PROGFILES_X86=%ProgramFiles(x86)%"
set "VSWHERE=%PROGFILES_X86%\Microsoft Visual Studio\Installer\vswhere.exe"

if not exist "%VSWHERE%" goto no_vswhere

set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"

if not defined VSPATH goto no_vstools
if not exist "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" goto no_vstools

echo Setting up MSVC from "%VSPATH%"
rem stderr is discarded too: vcvars64.bat in VS 18 prints a harmless
rem "'vswhere.exe' is not recognized" from its own internals even when it
rem succeeds. Nothing is being hidden - the "where cl.exe" check below is
rem what actually decides whether the environment came up.
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
if errorlevel 1 goto vcvars_failed

where cl.exe >nul 2>&1
if errorlevel 1 goto vcvars_failed

:compiler_ready

rem --- Flags for our own C++ code. ----------------------------------------
rem   /nologo  no banner
rem   /W4      high warning level; we want to hear about our own mistakes
rem   /EHsc    standard C++ exception model
rem   /FC      full paths in diagnostics, so editors can jump to them
rem   /std:c++17
set "HMI_CXXFLAGS=/nologo /W4 /EHsc /FC /std:c++17 /D_CRT_SECURE_NO_WARNINGS"

rem --- Flags for third-party code we did not write. -----------------------
rem Same code generation, but quiet. Their warnings are not ours to fix,
rem and SQLite at /W4 buries everything else in noise.
set "HMI_TP_CFLAGS=/nologo /W1 /FC /D_CRT_SECURE_NO_WARNINGS"

rem --- Per-configuration code generation. ---------------------------------
rem /MT and /MTd link the CRT statically. That matters here: deployment is
rem "copy the folder to the target machine" (R-DEP-01), and a static CRT
rem means no Visual C++ redistributable to chase.
rem HMI_SUFFIX is appended to output file names so both configurations can
rem sit side by side in one bin\ directory:
rem     bin\hmi_cli.exe          release
rem     bin\hmi_cli_debug.exe    debug
if /i "%HMI_CONFIG%"=="debug" goto flags_debug

set "HMI_CODEGEN=/O2 /MT /DNDEBUG"
set "HMI_LINKFLAGS=/nologo"
set "HMI_SUFFIX="
goto flags_done

:flags_debug
rem /INCREMENTAL:NO keeps the linker from dropping a .ilk scratch file next to
rem the exe. Incremental linking is on by default whenever /DEBUG is used.
rem Release does not need the flag: without /DEBUG the linker is already
rem non-incremental.
set "HMI_CODEGEN=/Od /Zi /MTd /RTC1 /D_DEBUG"
set "HMI_LINKFLAGS=/nologo /DEBUG /INCREMENTAL:NO"
set "HMI_SUFFIX=_debug"

:flags_done

set HMI_BUILD_READY=1
exit /b 0

rem ===========================================================================
rem Failure paths
rem ===========================================================================

:no_vswhere
echo.
echo ERROR: cl.exe is not on PATH and vswhere.exe was not found at
echo        "%VSWHERE%"
echo.
echo Install Visual Studio 2022 (or the bare Build Tools) with the
echo "Desktop development with C++" workload, or run this from a
echo "x64 Native Tools Command Prompt for VS".
exit /b 1

:no_vstools
echo.
echo ERROR: Visual Studio was found but the C++ tools were not.
echo        Re-run the Visual Studio Installer and add the
echo        "Desktop development with C++" workload.
exit /b 1

:vcvars_failed
echo.
echo ERROR: vcvars64.bat ran but cl.exe still is not available.
exit /b 1
