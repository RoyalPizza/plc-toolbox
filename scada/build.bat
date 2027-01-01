@echo off
rem ===========================================================================
rem build.bat - build every project in the repo.
rem
rem Usage:
rem   build.bat            build everything, debug
rem   build.bat release    build everything, release
rem   build.bat clean      delete all obj/ and bin/ output
rem
rem Both configurations land in the same bin\ directory, told apart by name:
rem   bin\hmi_cli.exe          release
rem   bin\hmi_cli_debug.exe    debug
rem Object files still go to obj\debug\ and obj\release\, because debug and
rem release objects share a file name and would otherwise overwrite each other.
rem
rem Each project also has its own build.bat and can be built on its own.
rem hmi-library is built first because the hmi programs link against it. data-logger is different: it
rem links library\obj\plc.lib, which must be of the same configuration, and its exes have no _debug.
rem ===========================================================================

setlocal

set "ARG=%~1"
if /i "%ARG%"=="clean" goto do_clean

call "%~dp0build_config.bat" %ARG%
if errorlevel 1 exit /b 1

echo.
echo === Building all projects [%HMI_CONFIG%] ===

rem hmi-library must come first; the four executables link against it.
call :build_one hmi-library
if errorlevel 1 goto failed

call :build_one hmi-cli
if errorlevel 1 goto failed

call :build_one hmi-editor
if errorlevel 1 goto failed

call :build_one hmi-runtime-client
if errorlevel 1 goto failed

call :build_one hmi-runtime-server
if errorlevel 1 goto failed

rem data-logger links the repo's shared library, not hmi-library.
if not exist "%HMI_ROOT%\..\library\obj\plc.lib" call "%HMI_ROOT%\..\library\build.bat" %HMI_CONFIG%
call :build_one data-logger
if errorlevel 1 goto failed
call "%HMI_ROOT%\feed\build.bat" %HMI_CONFIG% no-tests
if errorlevel 1 goto failed
call :build_one relay
if errorlevel 1 goto failed

echo.
echo === Build succeeded [%HMI_CONFIG%] ===
echo Output is in each project's bin\ as ^<name^>%HMI_SUFFIX%.exe
endlocal
exit /b 0

:build_one
echo.
echo --- %~1 ---
call "%HMI_ROOT%\%~1\build.bat" %HMI_CONFIG%
exit /b %errorlevel%

:failed
echo.
echo === BUILD FAILED ===
endlocal
exit /b 1

rem ===========================================================================
rem clean
rem ===========================================================================
:do_clean
echo Cleaning build output...
for %%p in (hmi-library hmi-cli hmi-editor hmi-runtime-client hmi-runtime-server) do (
    if exist "%~dp0%%p\obj" rmdir /s /q "%~dp0%%p\obj"
    if exist "%~dp0%%p\bin" rmdir /s /q "%~dp0%%p\bin"
    mkdir "%~dp0%%p\obj"
    if not "%%p"=="hmi-library" mkdir "%~dp0%%p\bin"
    rem Keep the directories in git; .gitignore ignores their contents.
    type nul > "%~dp0%%p\obj\.gitkeep"
    if not "%%p"=="hmi-library" type nul > "%~dp0%%p\bin\.gitkeep"
)
for %%d in (obj bin) do if exist "%~dp0data-logger\%%d" rmdir /s /q "%~dp0data-logger\%%d"
echo Done.
endlocal
exit /b 0
