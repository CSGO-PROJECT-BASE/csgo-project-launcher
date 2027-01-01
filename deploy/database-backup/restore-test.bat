@echo off
rem ===========================================================================
rem  CS:GO Project - restore test
rem
rem  A backup that has never been restored is only a hope. This loads a backup
rem  into a SPARE database called csgo_project_restore_test, checks it has
rem  the same tables and the same number of players as the live one, prints the
rem  result, and then removes the spare database again.
rem
rem  The live database is never touched: the backup files carry no database
rem  name, and this script only ever names the spare one.
rem
rem  Usage:
rem      restore-test.bat                  tests the newest backup in the backups folder
rem      restore-test.bat "C:\path\file.tar.gz"   tests that file
rem
rem  To test a copy from Cloudflare R2 instead, download it from the bucket in
rem  the Cloudflare dashboard first and pass its path.
rem
rem  The database user needs permission to create and drop that spare
rem  database. If DB_USER cannot, set RESTORE_DB_USER and RESTORE_DB_PASSWORD in
rem  backup-settings.txt to a user that can, such as root.
rem ===========================================================================
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0"
set "HERE=%~dp0"
set "SETTINGS=%HERE%backup-settings.txt"
set "BACKUPS=%HERE%backups"
set "WORK=%BACKUPS%\restore-test"
set "TESTDB=csgo_project_restore_test"

if not exist "%SETTINGS%" (
    echo backup-settings.txt is missing. Fill it in first - see backup-settings.example.txt.
    goto finish
)
for /f "usebackq eol=# tokens=1,* delims==" %%A in ("%SETTINGS%") do set "%%A=%%B"
if not defined DB_HOST set "DB_HOST=127.0.0.1"
if not defined DB_PORT set "DB_PORT=3306"
if not defined DB_NAME set "DB_NAME=csgo_project"
if not defined RESTORE_DB_USER set "RESTORE_DB_USER=%DB_USER%"
if not defined RESTORE_DB_PASSWORD set "RESTORE_DB_PASSWORD=%DB_PASSWORD%"

rem --- find mariadb.exe (no brackets: see backup-database.bat) --------------------
set "CLIENT="
if not defined MARIADB_BIN goto find_mariadb
if exist "%MARIADB_BIN%\mariadb.exe" set "CLIENT=%MARIADB_BIN%\mariadb.exe"
if not defined CLIENT if exist "%MARIADB_BIN%\mysql.exe" set "CLIENT=%MARIADB_BIN%\mysql.exe"
goto found_mariadb
:find_mariadb
for /d %%M in ("%ProgramFiles%\MariaDB*" "%ProgramFiles(x86)%\MariaDB*") do if exist "%%~M\bin\mariadb.exe" set "CLIENT=%%~M\bin\mariadb.exe"
if not defined CLIENT for /d %%M in ("%ProgramFiles%\MariaDB*" "%ProgramFiles(x86)%\MariaDB*") do if exist "%%~M\bin\mysql.exe" set "CLIENT=%%~M\bin\mysql.exe"
:found_mariadb
if not defined CLIENT (
    echo Could not find mariadb.exe. Set MARIADB_BIN in backup-settings.txt to the MariaDB bin folder.
    goto finish
)

rem --- which backup ------------------------------------------------------------------
set "PACK=%~1"
if defined PACK goto have_pack
for /f "delims=" %%F in ('dir /b /o:-d "%BACKUPS%\*.tar.gz" 2^>nul') do if not defined PACK set "PACK=%BACKUPS%\%%F"
:have_pack
if not defined PACK (
    echo There is no backup to test yet. Run backup-database.bat first.
    goto finish
)
if not exist "%PACK%" (
    echo Cannot find %PACK%
    goto finish
)
echo Testing %PACK%
echo.

rem --- unpack --------------------------------------------------------------------------
if exist "%WORK%" rmdir /s /q "%WORK%"
mkdir "%WORK%"
tar -xzf "%PACK%" -C "%WORK%"
if errorlevel 1 (
    echo Could not unpack the backup. The file may be damaged.
    goto cleanup
)
set "SQL="
for %%F in ("%WORK%\*.sql") do set "SQL=%%F"
if not defined SQL (
    echo The backup did not contain a .sql file.
    goto cleanup
)

rem --- password file, as in backup-database.bat -------------------------------------------
set "CNF=%WORK%\client.cnf"
set "PASSLINE=password="%RESTORE_DB_PASSWORD%""
setlocal EnableDelayedExpansion
> "!CNF!" (
    echo [client]
    echo user=!RESTORE_DB_USER!
    echo(!PASSLINE!
)
endlocal
set "DB=--defaults-extra-file="%CNF%" --host=%DB_HOST% --port=%DB_PORT% --default-character-set=utf8mb4"

rem --- load it into the spare database -------------------------------------------------------
echo Loading into the spare database %TESTDB% ... this can take a few minutes.
"%CLIENT%" %DB% -e "DROP DATABASE IF EXISTS %TESTDB%; CREATE DATABASE %TESTDB% CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;"
if errorlevel 1 (
    echo Could not create the spare database. The user in backup-settings.txt may not be allowed to.
    echo Set RESTORE_DB_USER and RESTORE_DB_PASSWORD to a user that can, such as root.
    goto cleanup
)
"%CLIENT%" %DB% %TESTDB% < "%SQL%"
if errorlevel 1 (
    echo The backup did NOT load cleanly. This backup would not restore. Look at the error above.
    goto drop
)

rem --- compare with the live database ------------------------------------------------------------
rem Each answer goes through a small file rather than a "for /f" loop, whose
rem quoting rules do not survive a path like C:\Program Files.
set "Q_TABLES=SELECT COUNT(*) FROM information_schema.tables WHERE table_schema"
"%CLIENT%" %DB% -N -B -e "%Q_TABLES% = '%TESTDB%'" > "%WORK%\a.txt" 2>nul
"%CLIENT%" %DB% -N -B -e "%Q_TABLES% = '%DB_NAME%'" > "%WORK%\b.txt" 2>nul
"%CLIENT%" %DB% -N -B -e "SELECT COUNT(*) FROM %TESTDB%.players" > "%WORK%\c.txt" 2>nul
"%CLIENT%" %DB% -N -B -e "SELECT COUNT(*) FROM %DB_NAME%.players" > "%WORK%\d.txt" 2>nul
set "TEST_TABLES=?"
set "LIVE_TABLES=?"
set "TEST_PLAYERS=?"
set "LIVE_PLAYERS=?"
set /p TEST_TABLES=<"%WORK%\a.txt"
set /p LIVE_TABLES=<"%WORK%\b.txt"
set /p TEST_PLAYERS=<"%WORK%\c.txt"
set /p LIVE_PLAYERS=<"%WORK%\d.txt"
echo.
echo ------------------------------------------------------------
echo  Tables:   backup %TEST_TABLES%   live %LIVE_TABLES%
echo  Players:  backup %TEST_PLAYERS%   live %LIVE_PLAYERS%
echo ------------------------------------------------------------
if not "%TEST_TABLES%"=="%LIVE_TABLES%" (
    echo The table counts differ. New tables since the backup was taken is normal;
    echo missing tables in a fresh backup is not.
) else (
    echo RESTORE TEST PASSED. The backup loads and has every table.
)
echo Players can differ by however many joined since the backup was made.

:drop
"%CLIENT%" %DB% -e "DROP DATABASE IF EXISTS %TESTDB%;"
:cleanup
if exist "%WORK%" rmdir /s /q "%WORK%"
:finish
echo.
pause
