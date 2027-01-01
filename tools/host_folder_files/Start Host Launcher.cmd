@echo off
rem Starts the community host.
rem
rem The executable beside this file is already a host: it is named
rem CsgoProjectHost.exe, and the launcher treats that name as host mode.
rem So this script exists only for people who would rather double-click a
rem script, and for Task Scheduler entries that want a command to run.
cd /d "%~dp0"
if not exist "CsgoProjectHost.exe" (
    echo.
    echo  [X] CsgoProjectHost.exe is not in this folder.
    echo      Run build.bat in the project to rebuild it.
    echo.
    pause
    exit /b 1
)
start "CSGO Project Host" "CsgoProjectHost.exe"
