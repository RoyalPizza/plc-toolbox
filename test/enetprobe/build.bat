@echo off
rem ---------------------------------------------------------------------------
rem  Builds the read-only EtherNet/IP discovery probe:  test\enetprobe\bin\enetprobe.exe
rem  Usage:  build.bat [debug|release]          (release is the one to carry)
rem
rem  Compiles the enet-tool library files it needs -- net, enip, cip, trace --
rem  straight from tools\enet-tool\src\lib, with the static C runtime (/MT), so the exe
rem  runs on a machine with no Visual C++ runtime installed. The files that serve
rem  addresses or change device settings (bootp, commission, arp, raw) are not
rem  compiled in. Copy bin\enetprobe.exe and bin\enetprobe.ini.
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"

call "%~dp0..\..\setup_msvc.bat" %1
if errorlevel 1 exit /b 1

rem  The probe changes nothing. A source that names a settings-changing call
rem  does not build.
findstr /c:"CIP_JOB_DISABLE" /c:"SET_ATTRIBUTE" /c:"bootp_" /c:"commission_" /c:"arp_" /c:"raw_" src\enetprobe.cpp >nul
if not errorlevel 1 (
    echo [enetprobe] ERROR: src\enetprobe.cpp references something that changes a device. It must not.
    exit /b 1
)

set "ENET=..\..\tools\enet-tool\src\lib"
set "CF=/nologo /c /W4 /EHsc /std:c++17 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /I%ENET%"
if /i "%PLC_CONFIG%"=="debug" (
    set "CF=%CF% /Zi /Od /MTd"
    set "LF=/nologo /DEBUG"
) else (
    set "CF=%CF% /O2 /MT /DNDEBUG"
    set "LF=/nologo"
)

if not exist obj mkdir obj
if not exist bin mkdir bin
if exist obj\*.obj del /q obj\*.obj

echo [enetprobe] enet-tool library: net enip cip trace
cl %CF% %ENET%\net.cpp %ENET%\enip.cpp %ENET%\cip.cpp %ENET%\trace.cpp /Foobj\ /Fdobj\enetprobe.pdb
if errorlevel 1 exit /b 1

echo [enetprobe] src\*.cpp
cl %CF% src\*.cpp /Foobj\ /Fdobj\enetprobe.pdb
if errorlevel 1 exit /b 1

echo [enetprobe] enetprobe.exe
link %LF% /OUT:bin\enetprobe.exe /PDB:obj\enetprobe.pdb /ILK:obj\enetprobe.ilk obj\*.obj ws2_32.lib iphlpapi.lib
if errorlevel 1 exit /b 1

if not exist bin\enetprobe.ini copy /y enetprobe.ini bin\enetprobe.ini >nul

echo [enetprobe] done.
exit /b 0