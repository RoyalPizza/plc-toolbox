@echo off
rem ---------------------------------------------------------------------------
rem  Builds everything, in order: library, Suii, scada, then the other tools\.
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

call "%~dp0tools\suii\cli\build.bat" %1
if errorlevel 1 goto :failed

call "%~dp0tools\suii\gui\build.bat" %1
if errorlevel 1 goto :failed

rem  scada and enet-tool came from their own repos and keep their own build
rem  scripts. enet-tool always builds both debug and release.
call "%~dp0scada\build.bat" %1
if errorlevel 1 goto :failed

rem  Goes along to a real PLC.
call "%~dp0test\plccheck\build.bat" %1 no-tests
if errorlevel 1 goto :failed

call "%~dp0tools\enet-tool\build.bat"
if errorlevel 1 goto :failed

call "%~dp0tools\enip-scan\build.bat" %1
if errorlevel 1 goto :failed

call "%~dp0tools\abb-plc\build.bat" %1
if errorlevel 1 goto :failed

call "%~dp0tools\profinet-tool\build.bat" %1
if errorlevel 1 goto :failed

echo.
echo [build] everything built.
echo [build]   tools\suii\cli\bin\suii-cli.exe
echo [build]   tools\suii\gui\bin\suii.exe
echo [build]   scada\*\bin\
echo [build]   test\plccheck\bin\plccheck.exe
echo [build]   tools\enet-tool\bin\
echo [build]   tools\enip-scan\bin\enip-scan.exe
echo [build]   tools\abb-plc\bin\ac500-card.exe
echo [build]   tools\profinet-tool\bin\profinet-tool.exe
exit /b 0

:failed
echo.
echo [build] FAILED.
exit /b 1
