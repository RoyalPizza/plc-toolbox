@echo off
rem ---------------------------------------------------------------------------
rem  Builds the one-shot command executable:  tools\suii\cli\bin\suii-cli.exe
rem  Requires library\obj\plc.lib to exist already.
rem  Usage:  build.bat [debug|release]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

if not exist ..\..\..\library\obj\plc.lib (
    echo [cli] ERROR: ..\..\..\library\obj\plc.lib not found. Build the library first.
    exit /b 1
)

if not exist obj mkdir obj
if not exist bin mkdir bin

if exist obj\*.obj del /q obj\*.obj

echo [cli] src\*.cpp
cl %PLC_CFLAGS% /I..\..\..\library\src src\*.cpp /Foobj\ /Fdobj\cli.pdb
if errorlevel 1 exit /b 1

echo [cli] suii-cli.exe
link %PLC_LDFLAGS% /OUT:bin\suii-cli.exe /PDB:obj\suii-cli.pdb /ILK:obj\suii-cli.ilk obj\*.obj ..\..\..\library\obj\plc.lib
if errorlevel 1 exit /b 1

echo [cli] done.
exit /b 0
