@echo off
setlocal

rem PLC Enet Tool build script
rem
rem   build.bat        build everything
rem   build.bat cli    build plc_enet_tool_cli.exe and plc_enet_tool_cli_debug.exe
rem   build.bat gui    build plc_enet_tool.exe and plc_enet_tool_debug.exe
rem   build.bat fake   build plc_enet_fake_device.exe and plc_enet_fake_device_debug.exe (test tool)
rem
rem Output mirrors obj\: bin\<cli|gui|fake>\<release|debug>\. bin\ holds only the exes; .pdb and .ilk stay in obj\.

cd /d "%~dp0"

set TARGET=%~1
if "%TARGET%"=="" set TARGET=all
if /i "%TARGET%"=="all" goto target_ok
if /i "%TARGET%"=="cli" goto target_ok
if /i "%TARGET%"=="gui" goto target_ok
if /i "%TARGET%"=="fake" goto target_ok
echo usage: build.bat [all^|cli^|gui^|fake]
exit /b 1
:target_ok

rem find MSVC if cl is not already on the path
where cl >nul 2>nul
if not errorlevel 1 goto have_cl
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto no_cl
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
where cl >nul 2>nul
if not errorlevel 1 goto have_cl
:no_cl
echo ERROR: MSVC cl.exe not found
exit /b 1
:have_cl

set COMMON=/nologo /W4 /EHsc /std:c++17 /DUNICODE /D_UNICODE /Isrc\lib

rem src\lib: library shared by cli and gui
set LIB_SOURCES=src\lib\net.cpp src\lib\enip.cpp src\lib\raw.cpp src\lib\arp.cpp src\lib\cip.cpp src\lib\bootp.cpp src\lib\commission.cpp src\lib\ini.cpp src\lib\trace.cpp
set LIB_LIBS=ws2_32.lib iphlpapi.lib

rem src\cli and src\gui: the two front ends; src\fake-device: the test tool
set CLI_SOURCES=src\cli\cli.cpp
set FAKE_SOURCES=src\fake-device\fake_device.cpp
set GUI_SOURCES=src\gui\gui.cpp src\gui\gui_log.cpp src\gui\gui_discover.cpp src\gui\gui_bootp.cpp src\gui\gui_device.cpp src\gui\gui_arp.cpp src\gui\gui_probe.cpp

rem Dear ImGui (GUI only)
set IMGUI=third-party\imgui
set IMGUI_SOURCES=%IMGUI%\imgui.cpp %IMGUI%\imgui_draw.cpp %IMGUI%\imgui_tables.cpp %IMGUI%\imgui_widgets.cpp %IMGUI%\backends\imgui_impl_win32.cpp %IMGUI%\backends\imgui_impl_dx11.cpp
set IMGUI_FLAGS=/I%IMGUI% /I%IMGUI%\backends

if not exist %IMGUI%\imgui.h (
    echo ERROR: Dear ImGui is missing. Run: git submodule update --init
    exit /b 1
)

if /i not "%TARGET%"=="all" if /i not "%TARGET%"=="cli" goto skip_cli
call :build plc_enet_tool_cli cli CONSOLE "%CLI_SOURCES% %LIB_SOURCES%" "%LIB_LIBS%" ""
if errorlevel 1 exit /b 1
:skip_cli

if /i not "%TARGET%"=="all" if /i not "%TARGET%"=="gui" goto skip_gui
call :build plc_enet_tool gui WINDOWS "%GUI_SOURCES% %LIB_SOURCES% %IMGUI_SOURCES%" "user32.lib d3d11.lib %LIB_LIBS%" "%IMGUI_FLAGS%"
if errorlevel 1 exit /b 1
:skip_gui

if /i not "%TARGET%"=="all" if /i not "%TARGET%"=="fake" goto skip_fake
call :build plc_enet_fake_device fake CONSOLE "%FAKE_SOURCES% %LIB_SOURCES%" "%LIB_LIBS%" ""
if errorlevel 1 exit /b 1
:skip_fake

echo Done.
exit /b 0


rem :build <exe name> <obj folder> <subsystem> "<sources>" "<libs>" "<extra compiler flags>"
rem builds bin\<target>\release\<exe name>.exe and bin\<target>\debug\<exe name>_debug.exe
:build
set B_NAME=%~1
set B_OBJ=obj\%~2
set B_BIN=bin\%~2
set B_SUBSYSTEM=%~3
set B_SOURCES=%~4
set B_LIBS=%~5
set B_FLAGS=%~6

if not exist %B_OBJ%\release mkdir %B_OBJ%\release
if not exist %B_OBJ%\debug mkdir %B_OBJ%\debug
if not exist %B_BIN%\release mkdir %B_BIN%\release
if not exist %B_BIN%\debug mkdir %B_BIN%\debug

echo Building %B_NAME% (release)...
cl %COMMON% %B_FLAGS% /O2 /MT /DNDEBUG /Fo%B_OBJ%\release\ /Fd%B_OBJ%\release\ /Fe%B_BIN%\release\%B_NAME%.exe %B_SOURCES% /link /SUBSYSTEM:%B_SUBSYSTEM% %B_LIBS%
if errorlevel 1 exit /b 1

echo Building %B_NAME% (debug)...
cl %COMMON% %B_FLAGS% /Od /Zi /MTd /D_DEBUG /Fo%B_OBJ%\debug\ /Fd%B_OBJ%\debug\ /Fe%B_BIN%\debug\%B_NAME%_debug.exe %B_SOURCES% /link /DEBUG /SUBSYSTEM:%B_SUBSYSTEM% /PDB:%B_OBJ%\debug\%B_NAME%_debug.pdb /ILK:%B_OBJ%\debug\%B_NAME%_debug.ilk %B_LIBS%
if errorlevel 1 exit /b 1

exit /b 0
