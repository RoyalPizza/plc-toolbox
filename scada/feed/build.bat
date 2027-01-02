@echo off
rem ---------------------------------------------------------------------------
rem  The feed: live values and alarms from a service to its screens.
rem  docs\scada-service-design.md. Builds
rem      its tests, and runs them:  scada\feed\bin\feed-tests.exe
rem      the pretend screens:       scada\feed\bin\screen-sim.exe
rem      a made-up service:         scada\feed\bin\feed-stand-in.exe
rem      what measures them:        scada\feed\bin\feed-bench.exe
rem      PLCs, and what measures and tests the data logger with its screens:
rem                                 scada\feed\bin\feed-plcs.exe, serve-bench.exe, serve-tests.exe
rem  A program that serves screens compiles src\feed.cpp and src\messages.cpp itself.
rem  Requires library\obj\plc.lib to exist already, in the same configuration.
rem  Usage:  build.bat [debug|release|asan] [no-tests]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

set "CONFIG=%~1"
if /i "%CONFIG%"=="asan" set "CONFIG=debug"
call "%~dp0..\..\setup_msvc.bat" %CONFIG%
if not "%errorlevel%"=="0" exit /b 1

set "LIBRARY=..\..\library"
if not exist %LIBRARY%\obj\plc.lib (
    echo [feed] ERROR: library\obj\plc.lib not found. Build the library first.
    exit /b 1
)
if not exist obj mkdir obj
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj

set "MORE="
if /i not "%~1"=="asan" goto compile
set "PLC_CFLAGS=%PLC_CFLAGS% /fsanitize=address"
set "PLC_LDFLAGS=/nologo /DEBUG /INCREMENTAL:NO"
set "MORE=%LIBRARY%\src\net.cpp %LIBRARY%\src\log.cpp %LIBRARY%\src\utf8.cpp"

:compile
echo [feed] src
cl %PLC_CFLAGS% /Isrc /Isrc\sim /I%LIBRARY%\src /external:W0 /external:I %LIBRARY%\third-party\sqlite src\*.cpp src\sim\*.cpp src\tests\*.cpp %MORE% /Foobj\ /Fdobj\feed.pdb
if not "%errorlevel%"=="0" exit /b 1
set "NET="
if /i "%~1"=="asan" set "NET=obj\net.obj obj\log.obj obj\utf8.obj"
set "LIBS=%NET% %LIBRARY%\obj\plc.lib winmm.lib ws2_32.lib psapi.lib"
set "FEED=obj\feed.obj obj\messages.obj"
set "SCREENS=obj\screen.obj obj\messages.obj obj\pretend.obj obj\bench_link.obj"
link %PLC_LDFLAGS% /OUT:bin\screen-sim.exe /PDB:obj\screen-sim.pdb /ILK:obj\screen-sim.ilk obj\screen_sim.obj %SCREENS% %LIBS%
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\feed-stand-in.exe /PDB:obj\feed-stand-in.pdb /ILK:obj\feed-stand-in.ilk obj\stand_in.obj obj\bench_link.obj %FEED% %LIBS%
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\feed-bench.exe /PDB:obj\feed-bench.pdb /ILK:obj\feed-bench.ilk obj\feed_bench.obj obj\bench_tools.obj obj\messages.obj obj\bench_link.obj %LIBS%
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\feed-plcs.exe /PDB:obj\feed-plcs.pdb /ILK:obj\feed-plcs.ilk obj\plc_sim.obj obj\messages.obj obj\bench_link.obj %LIBS%
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\serve-bench.exe /PDB:obj\serve-bench.pdb /ILK:obj\serve-bench.ilk obj\serve_bench.obj obj\bench_tools.obj obj\messages.obj obj\bench_link.obj %LIBS%
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\feed-tests.exe /PDB:obj\feed-tests.pdb /ILK:obj\feed-tests.ilk obj\feed_tests.obj obj\feed.obj %SCREENS% %LIBS%
if not "%errorlevel%"=="0" exit /b 1

link %PLC_LDFLAGS% /OUT:bin\serve-tests.exe /PDB:obj\serve-tests.pdb /ILK:obj\serve-tests.ilk obj\serve_tests.obj obj\bench_tools.obj obj\bench_link.obj obj\screen.obj obj\messages.obj %LIBS%
if not "%errorlevel%"=="0" exit /b 1

if /i "%~2"=="no-tests" goto done
if /i "%~1"=="asan" set "PATH=%VCToolsInstallDir%bin\Hostx64\x64;%PATH%"
bin\feed-tests.exe
rem  Not "errorlevel 1": a crash gives a negative number, which that takes for success.
if not "%errorlevel%"=="0" exit /b 1

:done
echo [feed] done.
exit /b 0
