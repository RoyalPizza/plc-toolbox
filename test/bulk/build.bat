@echo off
rem ---------------------------------------------------------------------------
rem  Builds and runs the bulk reader's tests:  test\bulk\bin\bulk-tests.exe
rem  Requires library\obj\plc.lib to exist already, in the same configuration.
rem  Usage:  build.bat [debug|release|asan] [speed | hostile <count> <seed>]
rem
rem  asan compiles the library sources it needs with AddressSanitizer.
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

set "CONFIG=%~1"
if /i "%CONFIG%"=="asan" set "CONFIG=debug"
call "%~dp0..\..\setup_msvc.bat" %CONFIG%
if errorlevel 1 exit /b 1

if not exist obj mkdir obj
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj

set "LIB_SOURCES="
set "LIBRARY=..\..\library\obj\plc.lib"
if /i not "%~1"=="asan" goto compile
set "PLC_CFLAGS=%PLC_CFLAGS% /fsanitize=address"
set "PLC_LDFLAGS=/nologo /DEBUG /INCREMENTAL:NO"
set "LIB_SOURCES=..\..\library\src\abcip.cpp ..\..\library\src\net.cpp ..\..\library\src\vplc.cpp ..\..\library\src\bulk.cpp ..\..\library\src\log.cpp ..\..\library\src\utf8.cpp"

:compile
cl %PLC_CFLAGS% /I..\..\library\src src\*.cpp %LIB_SOURCES% /Foobj\ /Fdobj\tests.pdb
if errorlevel 1 exit /b 1
link %PLC_LDFLAGS% /OUT:bin\bulk-tests.exe /PDB:obj\bulk-tests.pdb /ILK:obj\bulk-tests.ilk obj\*.obj %LIBRARY% ws2_32.lib psapi.lib
if errorlevel 1 exit /b 1

if /i "%~1"=="asan" set "PATH=%VCToolsInstallDir%bin\Hostx64\x64;%PATH%"
bin\bulk-tests.exe %~2 %~3 %~4
rem  Not "errorlevel 1": a crash gives a negative number, which that takes for success.
if not "%errorlevel%"=="0" exit /b 1
echo [bulk-tests] done.
exit /b 0
