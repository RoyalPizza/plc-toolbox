@echo off
rem ---------------------------------------------------------------------------
rem  The service between the data logger's file and the screens:
rem      scada\relay\bin\relay.exe
rem  and its tests, which need data-logger built, and a good minute:
rem      scada\relay\bin\relay-tests.exe
rem  Requires library\obj\plc.lib to exist already, in the same configuration.
rem  Usage:  build.bat [debug|release]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\setup_msvc.bat" %1
if not "%errorlevel%"=="0" exit /b 1

set "LIBRARY=..\..\library"
if not exist %LIBRARY%\obj\plc.lib (
    echo [relay] ERROR: library\obj\plc.lib not found. Build the library first.
    exit /b 1
)
if not exist obj mkdir obj
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj
if not exist obj\tests mkdir obj\tests

cl %PLC_CFLAGS% /Isrc /I..\feed\src /I..\data-logger\src /I%LIBRARY%\src /external:W0 /external:I %LIBRARY%\third-party\sqlite src\*.cpp ..\feed\src\feed.cpp ..\feed\src\messages.cpp ..\data-logger\src\store.cpp ..\data-logger\src\decide.cpp /Foobj\ /Fdobj\relay.pdb
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\relay.exe /PDB:obj\relay.pdb /ILK:obj\relay.ilk obj\*.obj %LIBRARY%\obj\plc.lib winmm.lib ws2_32.lib
if not "%errorlevel%"=="0" exit /b 1

cl %PLC_CFLAGS% /Isrc /I..\feed\src /I..\feed\src\sim /I%LIBRARY%\src src\tests\both_tests.cpp ..\feed\src\screen.cpp ..\feed\src\messages.cpp ..\feed\src\sim\bench_tools.cpp ..\feed\src\sim\bench_link.cpp /Foobj\tests\ /Fdobj\relay-tests.pdb
if not "%errorlevel%"=="0" exit /b 1
link %PLC_LDFLAGS% /OUT:bin\relay-tests.exe /PDB:obj\relay-tests.pdb /ILK:obj\relay-tests.ilk obj\tests\*.obj %LIBRARY%\obj\plc.lib winmm.lib ws2_32.lib
if not "%errorlevel%"=="0" exit /b 1

echo [relay] done.
exit /b 0
