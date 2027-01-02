@echo off
rem ---------------------------------------------------------------------------
rem  Builds the check of the library against a real processor:
rem      test\plccheck\bin\plccheck.exe        carry this one, alone
rem      test\plccheck\bin\plccheck-sim.exe    PLCs to try it on
rem  and builds and runs its tests:
rem      test\plccheck\bin\plccheck-tests.exe
rem  Requires library\obj\plc.lib to exist already, in the same configuration.
rem  Usage:  build.bat [debug|release] [no-tests]     (release is the one to carry)
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

rem  The guard in packet.cpp is what counts. This keeps the writes in one file.
findstr /i /r /c:"live_write" /c:"abcip_write" /c:"protocol_write" src\main.cpp src\checks.cpp src\guided.cpp src\reader.cpp >nul
if not errorlevel 1 (
    echo [plccheck] ERROR: only src\write.cpp may name a write.
    exit /b 1
)

set "LIBRARY=..\..\library"
if not exist %LIBRARY%\obj\plc.lib (
    echo [plccheck] ERROR: library\obj\plc.lib not found. Build the library first.
    exit /b 1
)
if not exist obj mkdir obj
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj

cl %PLC_CFLAGS% /Isrc /Isrc\sim /I%LIBRARY%\src src\*.cpp src\sim\*.cpp src\tests\*.cpp /Foobj\ /Fdobj\plccheck-build.pdb
if errorlevel 1 exit /b 1
set "LIBS=%LIBRARY%\obj\plc.lib ws2_32.lib winmm.lib"
link %PLC_LDFLAGS% /OUT:bin\plccheck.exe /PDB:obj\plccheck.pdb /ILK:obj\plccheck.ilk obj\main.obj obj\checks.obj obj\guided.obj obj\write.obj obj\reader.obj obj\packet.obj obj\report.obj %LIBS%
if errorlevel 1 exit /b 1
link %PLC_LDFLAGS% /OUT:bin\plccheck-sim.exe /PDB:obj\plccheck-sim.pdb /ILK:obj\plccheck-sim.ilk obj\plccheck_sim.obj obj\pretend_plc.obj %LIBS%
if errorlevel 1 exit /b 1
link %PLC_LDFLAGS% /OUT:bin\plccheck-tests.exe /PDB:obj\plccheck-tests.pdb /ILK:obj\plccheck-tests.ilk obj\plccheck_tests.obj obj\pretend_plc.obj obj\packet.obj obj\report.obj %LIBS%
if errorlevel 1 exit /b 1

if /i "%~2"=="no-tests" goto done
bin\plccheck-tests.exe
rem  Not "errorlevel 1": a crash gives a negative number, which that takes for success.
if not "%errorlevel%"=="0" exit /b 1

:done
echo [plccheck] done.
exit /b 0
