@echo off
rem ---------------------------------------------------------------------------
rem  Builds and runs the library tests:  test\library\bin\library-tests.exe
rem  Requires library\obj\plc.lib to exist already, in the same configuration.
rem  Starts tools\fake_logix.py for the Allen-Bradley tests; needs Python 3.
rem  Usage:  build.bat [debug|release]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

if not exist obj mkdir obj
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj

cl %PLC_CFLAGS% /I..\..\library\src /external:W0 /external:I ..\..\library\third-party\sqlite src\*.cpp /Foobj\ /Fdobj\tests.pdb
if errorlevel 1 exit /b 1
link %PLC_LDFLAGS% /OUT:bin\library-tests.exe /PDB:obj\library-tests.pdb obj\*.obj ..\..\library\obj\plc.lib
if errorlevel 1 exit /b 1

python -I tools\run_tests.py bin\library-tests.exe
if errorlevel 1 exit /b 1

echo [library-tests] done.
exit /b 0
