@echo off
rem ---------------------------------------------------------------------------
rem  Builds the read-only Allen-Bradley probe:  test\abprobe\bin\abprobe.exe
rem  Usage:  build.bat [debug|release]          (release is the one to carry)
rem
rem  Compiles the library sources itself rather than linking plc.lib, so it can
rem  use the static C runtime (/MT): the exe then runs on a machine with no
rem  Visual C++ runtime installed. Copy bin\abprobe.exe and bin\abprobe.ini.
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

rem  The probe never writes. A source that so much as names the write entry
rem  does not build. The packet guard in abprobe.cpp is the runtime half.
findstr /c:"abcip_write" /c:"g_protocols" /c:"->write" src\abprobe.cpp >nul
if not errorlevel 1 (
    echo [abprobe] ERROR: src\abprobe.cpp references a write path. It must not.
    exit /b 1
)

rem  /MDd becomes /MTd and /MD becomes /MT, in that order.
set "CF=%PLC_CFLAGS:/MDd=/MTd%"
set "CF=%CF:/MD=/MT%"
set "CFC=%PLC_CFLAGS_C:/MDd=/MTd%"
set "CFC=%CFC:/MD=/MT%"

if not exist obj mkdir obj
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj

set "SQLITE_DEFINES=/DSQLITE_THREADSAFE=0 /DSQLITE_DEFAULT_MEMSTATUS=0 /DSQLITE_DQS=0 /DSQLITE_OMIT_DEPRECATED /DSQLITE_OMIT_SHARED_CACHE"

echo [abprobe] sqlite3.c
cl %CFC% %SQLITE_DEFINES% ..\..\library\third-party\sqlite\sqlite3.c /Foobj\ /Fdobj\test.pdb
if errorlevel 1 exit /b 1

echo [abprobe] library\src\*.cpp
cl %CF% /I..\..\library\third-party\sqlite ..\..\library\src\*.cpp /Foobj\ /Fdobj\test.pdb
if errorlevel 1 exit /b 1

echo [abprobe] src\*.cpp
cl %CF% /I..\..\library\src src\*.cpp /Foobj\ /Fdobj\test.pdb
if errorlevel 1 exit /b 1

echo [abprobe] abprobe.exe
link %PLC_LDFLAGS% /OUT:bin\abprobe.exe /PDB:obj\abprobe.pdb /ILK:obj\abprobe.ilk obj\*.obj
if errorlevel 1 exit /b 1

if not exist bin\abprobe.ini copy /y abprobe.ini bin\abprobe.ini >nul

echo [abprobe] done.
exit /b 0
