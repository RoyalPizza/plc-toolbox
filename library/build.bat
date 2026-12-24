@echo off
rem ---------------------------------------------------------------------------
rem  Builds the static library:  library\obj\plc.lib
rem  Usage:  build.bat [debug|release]
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

if not exist obj mkdir obj

rem  Everything is recompiled every time, so clear the old objects out --
rem  lib globs obj\*.obj and would happily archive a renamed source twice.
if exist obj\*.obj del /q obj\*.obj

rem  SQLITE_THREADSAFE=0 is deliberate: the engine is a single-threaded tick
rem  loop, so sqlite's mutexes are pure overhead. See docs/library-design.md section 5.7.
set "SQLITE_DEFINES=/DSQLITE_THREADSAFE=0 /DSQLITE_DEFAULT_MEMSTATUS=0 /DSQLITE_DQS=0 /DSQLITE_OMIT_DEPRECATED /DSQLITE_OMIT_SHARED_CACHE /DSQLITE_LIKE_DOESNT_MATCH_BLOBS /DSQLITE_DEFAULT_WAL_SYNCHRONOUS=1"

echo [library] sqlite3.c
cl %PLC_CFLAGS_C% %SQLITE_DEFINES% third-party\sqlite\sqlite3.c /Foobj\ /Fdobj\library.pdb
if errorlevel 1 exit /b 1

echo [library] src\*.cpp
cl %PLC_CFLAGS% /external:W0 /external:I third-party\sqlite src\*.cpp /Foobj\ /Fdobj\library.pdb
if errorlevel 1 exit /b 1

echo [library] plc.lib
lib /nologo /OUT:obj\plc.lib obj\*.obj
if errorlevel 1 exit /b 1

echo [library] done.
exit /b 0
