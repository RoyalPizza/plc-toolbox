@echo off
rem ===========================================================================
rem hmi-editor/build.bat - builds hmi_editor.exe.
rem
rem Dear ImGui's core is compiled here. The platform/renderer backends are
rem deliberately NOT compiled yet: picking one is a real decision, and
rem R-PLT-09 rules out the GLFW and SDL backends ImGui ships. When the window
rem goes in, add backends\imgui_impl_win32.cpp plus a renderer backend
rem (imgui_impl_dx11.cpp or imgui_impl_opengl3.cpp) to the list below.
rem
rem Usage:  build.bat [debug|release]
rem ===========================================================================

setlocal
pushd "%~dp0"

if defined HMI_BUILD_READY goto configured
call "%~dp0..\build_config.bat" %1
if errorlevel 1 goto failed
:configured

set "OBJDIR=%~dp0obj\%HMI_CONFIG%"
set "BINDIR=%~dp0bin"
set "LIBDIR=%~dp0..\hmi-library\obj\%HMI_CONFIG%"
set "IMGUI=%~dp0third-party\imgui"
if not exist "%OBJDIR%" mkdir "%OBJDIR%"
if not exist "%BINDIR%" mkdir "%BINDIR%"

if exist "%LIBDIR%\hmi_library%HMI_SUFFIX%.lib" goto have_lib
echo ERROR: hmi_library%HMI_SUFFIX%.lib not found. Build hmi-library first, or run
echo        build.bat from the repo root.
goto failed
:have_lib

rem --- Dear ImGui core, compiled once. ------------------------------------
rem Rebuilt only when the .obj is missing. After updating the submodule,
rem run: build.bat clean

if exist "%OBJDIR%\imgui.obj" goto skip_imgui
echo Compiling Dear ImGui core
cl %HMI_TP_CFLAGS% %HMI_CODEGEN% /EHsc /I"%IMGUI%" /c ^
   "%IMGUI%\imgui.cpp" "%IMGUI%\imgui_draw.cpp" ^
   "%IMGUI%\imgui_tables.cpp" "%IMGUI%\imgui_widgets.cpp" ^
   /Fo"%OBJDIR%\\" /Fd"%OBJDIR%\\"
if errorlevel 1 goto failed
:skip_imgui

rem --- Our own sources, rebuilt every time. -------------------------------
echo Compiling hmi-editor sources
cl %HMI_CXXFLAGS% %HMI_CODEGEN% /I"%~dp0..\hmi-library\src" /I"%IMGUI%" /c ^
   src\*.cpp /Fo"%OBJDIR%\\" /Fd"%OBJDIR%\\"
if errorlevel 1 goto failed

rem --- Link. ---------------------------------------------------------------
echo Linking hmi-editor
link %HMI_LINKFLAGS% /SUBSYSTEM:CONSOLE /OUT:"%BINDIR%\hmi_editor%HMI_SUFFIX%.exe" /PDB:"%OBJDIR%\hmi_editor%HMI_SUFFIX%.pdb" ^
   "%OBJDIR%\*.obj" "%LIBDIR%\hmi_library%HMI_SUFFIX%.lib" user32.lib gdi32.lib
if errorlevel 1 goto failed

echo hmi-editor OK -^> bin\hmi_editor%HMI_SUFFIX%.exe
popd
endlocal
exit /b 0

:failed
echo hmi-editor FAILED
popd
endlocal
exit /b 1
