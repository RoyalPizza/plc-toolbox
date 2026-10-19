@echo off
rem ===========================================================================
rem hmi-library/build.bat - builds hmi_library.lib (static library).
rem
rem This is the only project that is not an executable. It has no platform
rem entry point (R-PLT-08); it is just a library.
rem
rem Third-party code is compiled here and bundled into the same .lib, so an
rem executable that links hmi_library.lib gets SQLite and tomlc17 with it and
rem never needs their headers or include paths.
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
if not exist "%OBJDIR%" mkdir "%OBJDIR%"

set "TP=%~dp0third-party"
set INCLUDES=/I"%TP%\sqlite" /I"%TP%\tomlc17\src"

rem --- Third-party, compiled once. ----------------------------------------
rem These are only rebuilt when their .obj is missing, because SQLite alone
rem is 270k lines and neither dependency changes except when it is
rem deliberately updated. After updating a dependency, run: build.bat clean

if exist "%OBJDIR%\sqlite3.obj" goto skip_sqlite
echo Compiling sqlite3.c ^(this one takes a moment^)
cl %HMI_TP_CFLAGS% %HMI_CODEGEN% /c "%TP%\sqlite\sqlite3.c" /Fo"%OBJDIR%\\" /Fd"%OBJDIR%\\"
if errorlevel 1 goto failed
:skip_sqlite

if exist "%OBJDIR%\tomlc17.obj" goto skip_toml
echo Compiling tomlc17.c
cl %HMI_TP_CFLAGS% %HMI_CODEGEN% /std:c17 /c "%TP%\tomlc17\src\tomlc17.c" /Fo"%OBJDIR%\\" /Fd"%OBJDIR%\\"
if errorlevel 1 goto failed
:skip_toml

rem --- Our own sources, rebuilt every time. -------------------------------
echo Compiling hmi-library sources
cl %HMI_CXXFLAGS% %HMI_CODEGEN% %INCLUDES% /c src\*.cpp /Fo"%OBJDIR%\\" /Fd"%OBJDIR%\\"
if errorlevel 1 goto failed

rem --- Bundle everything into one static library. -------------------------
echo Creating hmi_library%HMI_SUFFIX%.lib
lib /nologo /OUT:"%OBJDIR%\hmi_library%HMI_SUFFIX%.lib" "%OBJDIR%\*.obj"
if errorlevel 1 goto failed

echo hmi-library OK -^> obj\%HMI_CONFIG%\hmi_library%HMI_SUFFIX%.lib
popd
endlocal
exit /b 0

:failed
echo hmi-library FAILED
popd
endlocal
exit /b 1
