@echo off
rem Build the four codelab programs from Windows with qcc (QNX SDP 8.0, x86_64 target).
rem Load the QNX environment (qnxsdp-env.bat) first. Output: build\ (git-ignored).
setlocal

if "%QNX_HOST%"=="" (
    echo QNX SDP environment not loaded. Run qnxsdp-env.bat from your QNX SDP 8.0 install first.
    exit /b 1
)

cd /d "%~dp0"
if not exist build mkdir build
for %%p in (step1_ipc step2_resmgr step3_watchdog step4_hog) do (
    echo %%p
    qcc -Vgcc_ntox86_64 -std=gnu11 -O2 -Wall -Wextra -o build\%%p %%p.c || goto :fail
)
echo BUILD OK
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
