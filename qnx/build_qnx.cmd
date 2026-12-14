@echo off
rem Build every RiderCore QNX program from Windows with qcc (QNX SDP 8.0, x86_64 target).
rem Usage: load the QNX environment (qnxsdp-env.bat), then run   qnx\build_qnx.cmd
rem Output goes to qnx\<program>\build\ (git-ignored).
setlocal

if "%QNX_HOST%"=="" (
    echo QNX SDP environment not loaded. Run qnxsdp-env.bat from your QNX SDP 8.0 install first.
    exit /b 1
)

cd /d "%~dp0"
set CC=qcc -Vgcc_ntox86_64
set CFLAGS=-std=gnu11 -O2 -Wall -Wextra -I..\common -I..\core -Icommon

for %%d in (udp_probe sensord ringdump crashd rcctl recorder supervisor clusterd navmedia) do if not exist %%d\build mkdir %%d\build

echo [1/9] udp_probe
%CC% %CFLAGS% -o udp_probe\build\udp_probe udp_probe\udp_probe.c -lsocket -lm || goto :fail
echo [2/9] sensord
%CC% %CFLAGS% -o sensord\build\sensord sensord\sensord.c ..\core\ring.c -lsocket -lm || goto :fail
echo [3/9] ringdump
%CC% %CFLAGS% -o ringdump\build\ringdump ringdump\ringdump.c ..\core\ring.c -lm || goto :fail
echo [4/9] crashd
%CC% %CFLAGS% -o crashd\build\crashd crashd\crashd.c ..\core\detector.c ..\core\ecall.c ..\core\ring.c -lm || goto :fail
echo [5/9] rcctl
%CC% %CFLAGS% -o rcctl\build\rcctl rcctl\rcctl.c || goto :fail
echo [6/9] recorder
%CC% %CFLAGS% -o recorder\build\recorder recorder\recorder.c ..\core\hashchain.c ..\core\hmac.c ..\core\sha256.c ..\core\ring.c || goto :fail
echo [7/9] supervisor
%CC% %CFLAGS% -o supervisor\build\supervisor supervisor\supervisor.c || goto :fail
echo [8/9] clusterd
%CC% %CFLAGS% -o clusterd\build\clusterd clusterd\clusterd.c clusterd\webcheck.c ..\core\ring.c -lsocket || goto :fail
echo [9/9] navmedia
%CC% %CFLAGS% -o navmedia\build\navmedia navmedia\navmedia.c || goto :fail

echo BUILD OK
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
