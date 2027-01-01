@echo off
rem ===========================================================================
rem  CS:GO Project - switch on the nightly database backup
rem
rem  Run this ONCE on the backend machine, after backup-database.bat has worked
rem  when you ran it by hand. Right-click it and choose "Run as administrator".
rem
rem  It adds a Windows scheduled task that runs backup-database.bat every night
rem  at 04:00 (this machine's clock), even when nobody is logged in. Running it
rem  again simply replaces the task, so it is safe to repeat.
rem
rem  To switch it off:  schtasks /Delete /TN "CSGO Project database backup" /F
rem ===========================================================================
setlocal EnableExtensions
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo This needs to run as administrator. Right-click the file and choose "Run as administrator".
    echo.
    pause
    exit /b 1
)

if not exist "%~dp0backup-settings.txt" (
    echo backup-settings.txt is missing. Copy backup-settings.example.txt to backup-settings.txt,
    echo fill it in, run backup-database.bat once by hand, then run this again.
    echo.
    pause
    exit /b 1
)

schtasks /Create /F /TN "CSGO Project database backup" /SC DAILY /ST 04:00 /RU SYSTEM /RL HIGHEST /TR "\"%~dp0backup-database.bat\""
if errorlevel 1 (
    echo.
    echo Could not create the scheduled task. The message above says why.
) else (
    echo.
    echo Done. The backup will run every night at 04:00 by this machine's clock.
    echo Check backup-log.txt in this folder the next morning to see it worked.
)
echo.
pause
