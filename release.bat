@echo off
rem ---------------------------------------------------------------------------
rem  The release: every finished program in one zip.
rem      release\plc-toolbox-<version>.zip
rem  Builds everything in release first. Run the tests before it; what goes out
rem  is what is in the bin folders then. Steps and rules: CLAUDE.md, Releases.
rem  Usage:  release.bat [no-build]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

set "VERSION="
for /f "tokens=3" %%v in ('findstr /c:"#define VERSION_TEXT" library\src\version.hpp') do set "VERSION=%%~v"
if not defined VERSION goto :failed
set "NAME=plc-toolbox-%VERSION%"
set "OUT=release\%NAME%"

if /i "%~1"=="no-build" goto :collect
call "%~dp0build.bat" release
if errorlevel 1 goto :failed
call "%~dp0test\plcspeed\build.bat" release
if errorlevel 1 goto :failed
call "%~dp0test\station\build.bat" release
if errorlevel 1 goto :failed

:collect
if exist "%OUT%" rmdir /s /q "%OUT%"
if exist "%OUT%.zip" del /q "%OUT%.zip"
mkdir "%OUT%"
copy /y docs\release-readme.md "%OUT%\README.md" >nul || goto :failed

call :add suii          tools\suii\gui\bin\suii.exe                       tools\suii\gui\README.md || goto :failed
call :add suii          tools\suii\cli\bin\suii-cli.exe                   || goto :failed
call :add data-logger   scada\data-logger\bin\datalogger.exe              scada\data-logger\README.md || goto :failed
call :add data-logger   scada\data-logger\bin\data-logger-sim.exe         || goto :failed
call :add enip-scan     tools\enip-scan\bin\enip-scan.exe                 tools\enip-scan\README.md || goto :failed
call :add enet-tool     tools\enet-tool\bin\gui\release\plc_enet_tool.exe tools\enet-tool\README.md || goto :failed
call :add enet-tool     tools\enet-tool\bin\cli\release\plc_enet_tool_cli.exe || goto :failed
call :add profinet-tool tools\profinet-tool\bin\profinet-tool.exe         tools\profinet-tool\README.md || goto :failed
call :add profinet-tool tools\profinet-tool\bin\profinet-sim.exe          || goto :failed
call :add ac500-card    tools\abb-plc\bin\ac500-card.exe                  tools\abb-plc\README.md || goto :failed
call :add plc-check     test\plccheck\bin\plccheck.exe                    test\plccheck\README.md || goto :failed
call :add plc-check     test\plccheck\bin\plccheck-sim.exe                || goto :failed
call :add speed-test    test\plcspeed\bin\plcspeed.exe                    test\plcspeed\README.md || goto :failed
call :add speed-test    test\plcspeed\bin\plcspeed-sim.exe                || goto :failed
call :add station       test\station\bin\station.exe                      test\station\README.md || goto :failed
call :add station       test\station\bin\station-plc.exe                  || goto :failed

powershell -NoProfile -Command "Compress-Archive -Path '%OUT%' -DestinationPath '%OUT%.zip'"
if errorlevel 1 goto :failed
echo [release] %OUT%.zip
exit /b 0

rem  A folder, a program, and a README for the folder.
:add
if not exist "%OUT%\%~1" mkdir "%OUT%\%~1"
if not exist "%~2" (
    echo [release] ERROR: %~2 is not there.
    exit /b 1
)
copy /y "%~2" "%OUT%\%~1\" >nul || exit /b 1
if "%~3"=="" exit /b 0
copy /y "%~3" "%OUT%\%~1\README.md" >nul || exit /b 1
exit /b 0

:failed
echo [release] FAILED.
exit /b 1
