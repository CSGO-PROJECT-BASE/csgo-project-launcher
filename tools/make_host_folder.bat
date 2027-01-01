@echo off
rem ===========================================================================
rem  Builds the "HOST LAUNCHER HERE" folder.
rem
rem  That folder is a complete community host: one exe, the assets it needs,
rem  and nothing that belongs to a player. Copy the whole folder to the machine
rem  that hosts the community and double-click the exe inside it.
rem
rem  build.bat runs this at the end of every build that has the case-opening
rem  library, so in normal use you never run it by hand.
rem
rem  What goes in:
rem    CsgoProjectHost.exe   its own build since 22 Dec 2026: the admin
rem                              launcher plus the host's own parts
rem                              (owner\host). A file name that starts
rem                              "CsgoProjectHost" means host mode.
rem    assets\                   the interface, fonts, price sheet, item lists.
rem    csgo_project_db.cfg   copied from LAUNCHER HERE only if this folder
rem                              has none yet. The host's own copy always wins.
rem    Start Host Launcher.cmd   and READ ME FIRST.txt, from
rem                              tools\host_folder_files.
rem    csgo_project_news.example.json  also from there: how to write the
rem                              launcher news file. The real one,
rem                              csgo_project_news.json, is never touched.
rem
rem  This replaces make_host_folder.ps1 (PowerShell is not used any more).
rem ===========================================================================

setlocal EnableExtensions
cd /d "%~dp0.."

set "SRC=LAUNCHER HERE"
set "DEST=HOST LAUNCHER HERE"

echo.
echo  Assembling the host launcher folder
echo    from: %CD%\%SRC%
echo    into: %CD%\%DEST%
echo.

rem --- 1. the exe: the host's own build, never a launcher ------------------
set "HOSTNEW=HOST PROGRAM BUILT HERE\CsgoProjectHost.exe"
if exist "%HOSTNEW%" goto have_host
echo  [X] No freshly built host program at:
echo      %CD%\%HOSTNEW%
echo      Run build.bat first. The build has to include CsgoProjectHost.
exit /b 1
:have_host

if not exist "assets\ui\host.html" goto no_host_page

if not exist "%DEST%" mkdir "%DEST%"
move /y "%HOSTNEW%" "%DEST%\CsgoProjectHost.exe" >nul
if errorlevel 1 goto copy_failed
echo    CsgoProjectHost.exe

rem --- 2. the assets ---------------------------------------------------------
rem Robocopy copies only what changed. Its exit codes 0 to 7 all mean success;
rem 8 and above are real failures.
robocopy "assets" "%DEST%\assets" /E /NFL /NDL /NJH /NJS /NP >nul
if errorlevel 8 goto assets_failed
echo    assets\  ^(interface, fonts, price sheet, item lists^)

rem --- 3. the database settings: never overwritten --------------------------
if exist "%DEST%\csgo_project_db.cfg" goto db_kept
if exist "%SRC%\csgo_project_db.cfg" goto db_copy
echo    csgo_project_db.cfg  ^(none found - the host writes a template on first run^)
goto db_done
:db_copy
copy /y "%SRC%\csgo_project_db.cfg" "%DEST%\csgo_project_db.cfg" >nul
echo    csgo_project_db.cfg  ^(copied from LAUNCHER HERE^)
goto db_done
:db_kept
echo    csgo_project_db.cfg  ^(left alone - this folder already has one^)
:db_done

rem --- 4. the helper and the note -------------------------------------------
copy /y "tools\host_folder_files\Start Host Launcher.cmd" "%DEST%\Start Host Launcher.cmd" >nul
copy /y "tools\host_folder_files\READ ME FIRST.txt" "%DEST%\READ ME FIRST.txt" >nul
copy /y "tools\host_folder_files\csgo_project_news.example.json" "%DEST%\csgo_project_news.example.json" >nul
rem 2 Nov 2026: honour duels (the settings to fill in)
copy /y "tools\host_folder_files\csgo_project_duels.example.cfg" "%DEST%\csgo_project_duels.example.cfg" >nul
echo    Start Host Launcher.cmd, READ ME FIRST.txt, csgo_project_news.example.json

echo.
echo  Host launcher folder ready:
echo    %CD%\%DEST%
echo.
exit /b 0

:no_host_page
echo  [X] assets\ui\host.html is missing, so the host window would refuse to
echo      start. It is made by the interface build: npm --prefix ui run build
exit /b 1

:copy_failed
echo  [X] Could not move the host program. If the host is running from
echo      "%DEST%" on this PC, close it and run build.bat again.
exit /b 1

:assets_failed
echo  [X] Copying the assets failed ^(robocopy^). See the message above.
exit /b 1
