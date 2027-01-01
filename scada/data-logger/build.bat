@echo off
rem ---------------------------------------------------------------------------
rem  Builds the data logger:      scada\data-logger\bin\datalogger.exe
rem  its simulated PLCs:          scada\data-logger\bin\data-logger-sim.exe
rem  and its tests:               scada\data-logger\bin\data-logger-tests.exe
rem                               scada\data-logger\bin\data-logger-e2e.exe
rem  Requires library\obj\plc.lib to exist already, in the same configuration.
rem  Usage:  build.bat [debug|release]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\setup_msvc.bat" %1
if not "%errorlevel%"=="0" exit /b 1

set "LIBRARY=..\..\library"
if not exist %LIBRARY%\obj\plc.lib (
    echo [data-logger] ERROR: library\obj\plc.lib not found. Build the library first.
    exit /b 1
)

if not exist obj\tests mkdir obj\tests
if not exist obj\sim mkdir obj\sim
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj
if exist obj\tests\*.obj del /q obj\tests\*.obj
if exist obj\sim\*.obj del /q obj\sim\*.obj

set "INCLUDES=/Isrc /I..\feed\src /I%LIBRARY%\src /external:W0 /external:I %LIBRARY%\third-party\sqlite"

echo [data-logger] src
cl %PLC_CFLAGS% %INCLUDES% src\*.cpp ..\feed\src\feed.cpp ..\feed\src\messages.cpp /Foobj\ /Fdobj\data-logger.pdb
if not "%errorlevel%"=="0" exit /b 1
echo [data-logger] src\tests
cl %PLC_CFLAGS% %INCLUDES% /Isrc\tests src\tests\*.cpp /Foobj\tests\ /Fdobj\tests\tests.pdb
if not "%errorlevel%"=="0" exit /b 1
echo [data-logger] src\sim
cl %PLC_CFLAGS% %INCLUDES% src\sim\*.cpp /Foobj\sim\ /Fdobj\sim\sim.pdb
if not "%errorlevel%"=="0" exit /b 1

set "LOGGER=obj\decide.obj obj\store.obj obj\logger.obj obj\list_file.obj"
link %PLC_LDFLAGS% /OUT:bin\datalogger.exe /PDB:obj\datalogger.pdb /ILK:obj\datalogger.ilk obj\main.obj obj\serve.obj obj\feed.obj obj\messages.obj %LOGGER% %LIBRARY%\obj\plc.lib winmm.lib ws2_32.lib
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\data-logger-tests.exe /PDB:obj\data-logger-tests.pdb /ILK:obj\data-logger-tests.ilk obj\tests\logger_tests.obj obj\tests\fake_bulk.obj %LOGGER% %LIBRARY%\obj\plc.lib
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\data-logger-e2e.exe /PDB:obj\data-logger-e2e.pdb /ILK:obj\data-logger-e2e.ilk obj\tests\end_to_end.obj %LIBRARY%\obj\plc.lib
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\data-logger-sim.exe /PDB:obj\data-logger-sim.pdb /ILK:obj\data-logger-sim.ilk obj\sim\*.obj %LIBRARY%\obj\plc.lib winmm.lib ws2_32.lib
if not "%errorlevel%"=="0" exit /b 1

echo [data-logger] done.
exit /b 0
