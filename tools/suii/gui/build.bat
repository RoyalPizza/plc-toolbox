@echo off
rem ---------------------------------------------------------------------------
rem  Builds the Dear ImGui executable:  tools\suii\gui\bin\suii.exe
rem  Requires library\obj\plc.lib to exist already.
rem  Usage:  build.bat [debug|release]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

if not exist ..\..\..\library\obj\plc.lib (
    echo [gui] ERROR: ..\..\..\library\obj\plc.lib not found. Build the library first.
    exit /b 1
)

set "IMGUI=third-party\imgui"
set "IMPLOT=third-party\implot"

if not exist "%IMGUI%\imgui.cpp" (
    echo [gui] ERROR: the Dear ImGui submodule is empty.
    echo [gui]        Run: git submodule update --init --recursive
    exit /b 1
)
if not exist "%IMPLOT%\implot.cpp" (
    echo [gui] ERROR: the ImPlot submodule is empty.
    echo [gui]        Run: git submodule update --init --recursive
    exit /b 1
)

if not exist obj mkdir obj
if not exist bin mkdir bin

if exist obj\*.obj del /q obj\*.obj

rem  Dear ImGui core plus the Win32 / DirectX 11 backends, then ImPlot, which
rem  is a header and two .cpp files with no build system of its own -- the same
rem  deal as Dear ImGui, so it compiles straight in. Neither demo file is built:
rem  nothing in the product opens them.
echo [gui] imgui
cl %PLC_CFLAGS_TP% /I%IMGUI% /I%IMGUI%\backends ^
   %IMGUI%\imgui.cpp %IMGUI%\imgui_draw.cpp %IMGUI%\imgui_tables.cpp ^
   %IMGUI%\imgui_widgets.cpp ^
   %IMGUI%\backends\imgui_impl_win32.cpp %IMGUI%\backends\imgui_impl_dx11.cpp ^
   /Foobj\ /Fdobj\gui.pdb
if errorlevel 1 exit /b 1

echo [gui] implot
cl %PLC_CFLAGS_TP% /I%IMGUI% /I%IMPLOT% ^
   %IMPLOT%\implot.cpp %IMPLOT%\implot_items.cpp ^
   /Foobj\ /Fdobj\gui.pdb
if errorlevel 1 exit /b 1

echo [gui] src\*.cpp
cl %PLC_CFLAGS% /I..\..\..\library\src /external:W0 /external:I %IMGUI% /external:I %IMGUI%\backends /external:I %IMPLOT% ^
   src\*.cpp /Foobj\ /Fdobj\gui.pdb
if errorlevel 1 exit /b 1

rem  Version info and manifest.
rc /nologo /I ..\..\..\library\src /fo obj\app.res src\app.rc
if errorlevel 1 exit /b 1

rem  /SUBSYSTEM:WINDOWS -- WinMain, and no console window behind the app.
rem  comdlg32 is the native New / Open file dialogs (section 7.8).
echo [gui] suii.exe
link %PLC_LDFLAGS% /SUBSYSTEM:WINDOWS /MANIFEST:NO /OUT:bin\suii.exe /PDB:obj\suii.pdb /ILK:obj\suii.ilk obj\*.obj obj\app.res ..\..\..\library\obj\plc.lib ^
     d3d11.lib d3dcompiler.lib dxgi.lib dwmapi.lib ^
     user32.lib gdi32.lib shell32.lib comdlg32.lib
if errorlevel 1 exit /b 1

echo [gui] done.
exit /b 0
