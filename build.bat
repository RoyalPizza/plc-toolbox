@echo off
rem ---------------------------------------------------------------------------
rem  Builds everything, in order: library, cli, gui, scada, enet-tool, enip-scan, abb-plc.
rem  Usage:  build.bat [debug|release]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

rem  Set the toolchain up once here. The three product scripts inherit it and
rem  skip their own vcvars64 call, which is the slow part.
call "%~dp0setup_msvc.bat" %1
if errorlevel 1 goto :failed

call "%~dp0library\build.bat" %1
if errorlevel 1 goto :failed

call "%~dp0cli\build.bat" %1
if errorlevel 1 goto :failed

call "%~dp0gui\build.bat" %1
if errorlevel 1 goto :failed

rem  scada and enet-tool came from their own repos and keep their own build
rem  scripts. enet-tool always builds both debug and release.
call "%~dp0scada\build.bat" %1
if errorlevel 1 goto :failed

call "%~dp0enet-tool\build.bat"
if errorlevel 1 goto :failed

call "%~dp0enip-scan\build.bat" %1
if errorlevel 1 goto :failed

call "%~dp0abb-plc\build.bat" %1
if errorlevel 1 goto :failed

echo.
echo [build] everything built.
echo [build]   cli\bin\plc.exe
echo [build]   gui\bin\suii.exe
echo [build]   scada\*\bin\
echo [build]   enet-tool\bin\
echo [build]   enip-scan\bin\enip-scan.exe
echo [build]   abb-plc\bin\ac500-card.exe
exit /b 0

:failed
echo.
echo [build] FAILED.
exit /b 1
