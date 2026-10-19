@echo off
rem ===========================================================================
rem hmi-runtime-client/build.bat - builds hmi_runtime_client.exe.
rem
rem Console subsystem for now. When the real window goes in, this becomes a
rem windowed app and picks up user32/gdi32 (or a renderer's libraries) here.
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
if not exist "%OBJDIR%" mkdir "%OBJDIR%"
if not exist "%BINDIR%" mkdir "%BINDIR%"

if exist "%LIBDIR%\hmi_library%HMI_SUFFIX%.lib" goto have_lib
echo ERROR: hmi_library%HMI_SUFFIX%.lib not found. Build hmi-library first, or run
echo        build.bat from the repo root.
goto failed
:have_lib

echo Compiling and linking hmi-runtime-client
cl %HMI_CXXFLAGS% %HMI_CODEGEN% /I"%~dp0..\hmi-library\src" src\*.cpp ^
   /Fo"%OBJDIR%\\" /Fd"%OBJDIR%\\" /Fe"%BINDIR%\hmi_runtime_client%HMI_SUFFIX%.exe" ^
   /link %HMI_LINKFLAGS% /PDB:"%OBJDIR%\hmi_runtime_client%HMI_SUFFIX%.pdb" "%LIBDIR%\hmi_library%HMI_SUFFIX%.lib" user32.lib gdi32.lib
if errorlevel 1 goto failed

echo hmi-runtime-client OK -^> bin\hmi_runtime_client%HMI_SUFFIX%.exe
popd
endlocal
exit /b 0

:failed
echo hmi-runtime-client FAILED
popd
endlocal
exit /b 1
