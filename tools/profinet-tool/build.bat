@echo off
setlocal enabledelayedexpansion

rem Builds bin\profinet-tool.exe (the app), bin\profinet-tests.exe (checks) and
rem bin\profinet-sim.exe (a pretend network for both). "build.bat" for debug, "build.bat release" for optimized,
rem "build.bat asan" for a debug build with AddressSanitizer in bin\asan\ (stress testing).

cd /d "%~dp0"

where cl >nul 2>nul
if not errorlevel 1 goto have_cl

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_msvc
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS_PATH=%%i"
if not defined VS_PATH goto no_msvc
rem vcvars64.bat calls vswhere itself and expects it on PATH.
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VS_PATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
where cl >nul 2>nul
if errorlevel 1 goto no_msvc

:have_cl
if not exist bin mkdir bin
if "%1"=="asan" if not exist bin\asan mkdir bin\asan
if not exist obj mkdir obj
del /q obj\*.obj 2>nul

set DEFINES=/DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE
rem The library sources it uses. None of them needs the rest of the library.
set LIBRARY=..\..\library\src
set COMMON=/nologo /MP /std:c++20 /utf-8 /EHsc /Isrc /I%LIBRARY% %DEFINES% /Fo:obj\ /Fd:obj\
set MODE=/Zi /Od /MTd
set LINK_FLAGS=/nologo /WX /DEBUG
if "%1"=="release" set MODE=/O2 /DNDEBUG /MT
if "%1"=="release" set LINK_FLAGS=/nologo /WX
set OUT=bin
if "%1"=="asan" set MODE=/Zi /Od /MD /fsanitize=address
if "%1"=="asan" set LINK_FLAGS=/nologo /WX /DEBUG /INCREMENTAL:NO
if "%1"=="asan" set OUT=bin\asan
rem /we4062: a switch on an enum must handle every member.
set OURS=%COMMON% %MODE% /W4 /WX /we4062
set IMGUI_INCLUDE=/external:I third-party\imgui /external:I third-party\imgui\backends /external:W0

rem Every .cpp under src: src\gui is the app, src\tests the test program, src\sim the simulator,
rem the rest is shared.
set SHARED=%LIBRARY%\profinet_frames.cpp %LIBRARY%\profinet_rpc.cpp %LIBRARY%\profinet.cpp %LIBRARY%\raw_ethernet.cpp
set SHARED_OBJ=obj\profinet_frames.obj obj\profinet_rpc.obj obj\profinet.obj obj\raw_ethernet.obj
set GUI=
set GUI_OBJ=
set TESTS=
set TESTS_OBJ=
set SIM=
set SIM_OBJ=
if exist obj\names.txt del obj\names.txt
for /r src %%f in (*.cpp) do (
    set "FILE=%%f"
    echo %%~nf>>obj\names.txt
    if not "!FILE:\src\gui\=!"=="!FILE!" (
        set GUI=!GUI! "%%f"
        set GUI_OBJ=!GUI_OBJ! obj\%%~nf.obj
    ) else if not "!FILE:\src\tests\=!"=="!FILE!" (
        set TESTS=!TESTS! "%%f"
        set TESTS_OBJ=!TESTS_OBJ! obj\%%~nf.obj
    ) else if not "!FILE:\src\sim\=!"=="!FILE!" (
        set SIM=!SIM! "%%f"
        set SIM_OBJ=!SIM_OBJ! obj\%%~nf.obj
    ) else (
        set SHARED=!SHARED! "%%f"
        set SHARED_OBJ=!SHARED_OBJ! obj\%%~nf.obj
    )
)

rem Every object file goes to obj\ by file name, so names must be unique across src.
for /f "usebackq delims=" %%n in ("obj\names.txt") do (
    set COUNT=0
    for /f "usebackq delims=" %%m in ("obj\names.txt") do (
        if /i "%%n"=="%%m" set /a COUNT+=1
    )
    if !COUNT! gtr 1 (
        echo error: more than one source file is named %%n.cpp; names must be unique across src
        exit /b 1
    )
)

set IMGUI=third-party\imgui\imgui.cpp third-party\imgui\imgui_draw.cpp third-party\imgui\imgui_tables.cpp third-party\imgui\imgui_widgets.cpp third-party\imgui\backends\imgui_impl_win32.cpp third-party\imgui\backends\imgui_impl_dx11.cpp
set IMGUI_OBJ=obj\imgui.obj obj\imgui_draw.obj obj\imgui_tables.obj obj\imgui_widgets.obj obj\imgui_impl_win32.obj obj\imgui_impl_dx11.obj
set LIBS=user32.lib shell32.lib ws2_32.lib iphlpapi.lib

rem Icon, version info and manifest. Paths in the .rc are from this folder.
rc /nologo /I src /fo obj\app.res src\gui\app.rc
if errorlevel 1 exit /b 1

cl /c %OURS% %SHARED% %TESTS% %SIM%
if errorlevel 1 exit /b 1
cl /c %OURS% %IMGUI_INCLUDE% %GUI%
if errorlevel 1 exit /b 1
rem Vendored code: warnings off, never fails the build on them.
cl /c %COMMON% %MODE% /W0 /Ithird-party\imgui %IMGUI%
if errorlevel 1 exit /b 1

link %LINK_FLAGS% /SUBSYSTEM:CONSOLE /OUT:%OUT%\profinet-tests.exe %SHARED_OBJ% %TESTS_OBJ% obj\sim_network.obj %LIBS%
if errorlevel 1 exit /b 1
link %LINK_FLAGS% /SUBSYSTEM:CONSOLE /OUT:%OUT%\profinet-sim.exe %SHARED_OBJ% %SIM_OBJ% %LIBS%
if errorlevel 1 exit /b 1
link %LINK_FLAGS% /SUBSYSTEM:WINDOWS /MANIFEST:NO /OUT:%OUT%\profinet-tool.exe %SHARED_OBJ% %GUI_OBJ% obj\sim_network.obj %IMGUI_OBJ% obj\app.res %LIBS% gdi32.lib ole32.lib d3d11.lib dxgi.lib d3dcompiler.lib dwmapi.lib comdlg32.lib
if errorlevel 1 exit /b 1
rem The AddressSanitizer runtime comes with MSVC; the exes need it next to them.
if "%1"=="asan" copy /y "%VCToolsInstallDir%bin\Hostx64\x64\clang_rt.asan_dynamic-x86_64.dll" %OUT%\ >nul
exit /b 0

:no_msvc
echo error: MSVC not found. Install Visual Studio with the C++ workload.
exit /b 1
