@echo off
rem ---------------------------------------------------------------------------
rem  Builds the station, a test app for the library:  test\station\bin\station.exe
rem  Requires library\obj\plc.lib to exist already, in the same configuration.
rem  Usage:  build.bat [debug|release]
rem
rem  Its simulated PLC (src\plc) and its tests (src\tests) are built only when the library has
rem  the virtual PLC they stand on: library\src\vplc.hpp.
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

if not exist ..\..\library\obj\plc.lib (
    echo [station] ERROR: ..\..\library\obj\plc.lib not found. Build the library first.
    exit /b 1
)

rem  Dear ImGui and the screenshot code are the trend app's: this is a test tool, not a product.
set "IMGUI=..\..\tools\suii\gui\third-party\imgui"
if not exist "%IMGUI%\imgui.cpp" (
    echo [station] ERROR: the Dear ImGui submodule is empty.
    echo [station]        Run: git submodule update --init --recursive
    exit /b 1
)

if not exist obj mkdir obj
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj

set "OURS=%PLC_CFLAGS% /DWIN32_LEAN_AND_MEAN /DNOMINMAX /Isrc /I..\..\library\src /I..\..\tools\suii\gui\src"

echo [station] imgui
cl %PLC_CFLAGS_TP% /MP /I%IMGUI% /I%IMGUI%\backends ^
   %IMGUI%\imgui.cpp %IMGUI%\imgui_draw.cpp %IMGUI%\imgui_tables.cpp %IMGUI%\imgui_widgets.cpp ^
   %IMGUI%\backends\imgui_impl_win32.cpp %IMGUI%\backends\imgui_impl_dx11.cpp ^
   /Foobj\ /Fdobj\imgui.pdb
if errorlevel 1 exit /b 1

echo [station] src
cl %OURS% /external:W0 /external:I %IMGUI% /external:I %IMGUI%\backends ^
   src\station.cpp src\gui\gui_main.cpp ..\..\tools\suii\gui\src\screenshot.cpp /Foobj\ /Fdobj\station.pdb
if errorlevel 1 exit /b 1

echo [station] station.exe
link %PLC_LDFLAGS% /SUBSYSTEM:WINDOWS /OUT:bin\station.exe /PDB:obj\station-exe.pdb ^
     /ILK:obj\station.ilk obj\station.obj obj\gui_main.obj obj\screenshot.obj obj\imgui*.obj ^
     ..\..\library\obj\plc.lib d3d11.lib d3dcompiler.lib dxgi.lib dwmapi.lib ^
     user32.lib gdi32.lib shell32.lib
if errorlevel 1 exit /b 1

if not exist ..\..\library\src\vplc.hpp (
    echo [station] no virtual PLC in the library yet: station-plc.exe and the tests are left out.
    exit /b 0
)

echo [station] the simulated PLC and the tests
cl %OURS% src\plc\station_plc.cpp src\plc\plc_main.cpp src\tests\station_tests.cpp ^
   /Foobj\ /Fdobj\station.pdb
if errorlevel 1 exit /b 1
link %PLC_LDFLAGS% /OUT:bin\station-plc.exe /PDB:obj\station-plc.pdb /ILK:obj\station-plc.ilk ^
     obj\plc_main.obj obj\station_plc.obj ..\..\library\obj\plc.lib
if errorlevel 1 exit /b 1
link %PLC_LDFLAGS% /OUT:bin\station-tests.exe /PDB:obj\station-tests.pdb ^
     /ILK:obj\station-tests.ilk obj\station_tests.obj obj\station_plc.obj obj\station.obj ^
     ..\..\library\obj\plc.lib
if errorlevel 1 exit /b 1

bin\station-tests.exe
rem  Not "errorlevel 1": a crash gives a negative number, which that takes for success.
if not "%errorlevel%"=="0" exit /b 1

echo [station] done.
exit /b 0
