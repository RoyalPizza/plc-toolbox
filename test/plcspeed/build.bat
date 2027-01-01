@echo off
rem ---------------------------------------------------------------------------
rem  Builds the read-only speed test:  test\plcspeed\bin\plcspeed.exe
rem  and PLCs to try it on:            test\plcspeed\bin\plcspeed-sim.exe
rem  Usage:  build.bat [debug|release]          (release is the one to carry)
rem
rem  Compiles the library sources itself, as abprobe does, so plcspeed.exe
rem  stands alone. Copy that one file.
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

rem  The speed test never writes. A source that so much as names a write does
rem  not build. guard_request in plcspeed.cpp is the runtime half.
findstr /i /r /c:"abcip_write" /c:"protocol_write" /c:"write_tag" /c:"0x4D" /c:"0x4E" /c:"0x53" src\*.cpp >nul
if not errorlevel 1 (
    echo [plcspeed] ERROR: src names a write service. It must not.
    exit /b 1
)

if not exist obj\library mkdir obj\library
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj
if exist obj\library\*.obj del /q obj\library\*.obj

set "SQLITE_DEFINES=/DSQLITE_THREADSAFE=0 /DSQLITE_DEFAULT_MEMSTATUS=0 /DSQLITE_DQS=0 /DSQLITE_OMIT_DEPRECATED /DSQLITE_OMIT_SHARED_CACHE"

echo [plcspeed] library
cl %PLC_CFLAGS_C% %SQLITE_DEFINES% ..\..\library\third-party\sqlite\sqlite3.c /Foobj\library\ /Fdobj\library.pdb
if errorlevel 1 exit /b 1
cl %PLC_CFLAGS% /external:W0 /external:I ..\..\library\third-party\sqlite ..\..\library\src\*.cpp /Foobj\library\ /Fdobj\library.pdb
if errorlevel 1 exit /b 1
lib /nologo /OUT:obj\library.lib obj\library\*.obj
if errorlevel 1 exit /b 1

echo [plcspeed] src
cl %PLC_CFLAGS% /I..\..\library\src src\plcspeed.cpp src\sim\plcspeed_sim.cpp /Foobj\ /Fdobj\plcspeed-build.pdb
if errorlevel 1 exit /b 1
link %PLC_LDFLAGS% /OUT:bin\plcspeed.exe /PDB:obj\plcspeed.pdb /ILK:obj\plcspeed.ilk obj\plcspeed.obj obj\library.lib
if errorlevel 1 exit /b 1
link %PLC_LDFLAGS% /OUT:bin\plcspeed-sim.exe /PDB:obj\plcspeed-sim.pdb /ILK:obj\plcspeed-sim.ilk obj\plcspeed_sim.obj obj\library.lib
if errorlevel 1 exit /b 1

echo [plcspeed] done.
exit /b 0
