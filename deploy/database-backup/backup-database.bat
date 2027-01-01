@echo off
rem ===========================================================================
rem  CS:GO Project - database backup
rem
rem  Makes a full copy of the CS:GO Project database, packs it, and sends it
rem  to Cloudflare R2, away from this machine. Run it by hand to test it, then
rem  run install-nightly-backup.bat once so Windows runs it every night.
rem
rem  Where the copies go in the R2 bucket:
rem      nightly\   one every night    (Cloudflare deletes them after 14 days)
rem      monthly\   the one made on the 1st of each month (kept about 6 months)
rem  The deleting is done by two rules you set once in Cloudflare - see
rem  "READ ME - database backups.txt". This script never deletes anything in R2.
rem
rem  It also keeps the last few days on this machine, in the backups folder
rem  next to this file, and writes what it did to backup-log.txt.
rem
rem  Settings come from backup-settings.txt in this folder.
rem ===========================================================================
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0"

set "HERE=%~dp0"
set "LOG=%HERE%backup-log.txt"
set "SETTINGS=%HERE%backup-settings.txt"
set "BACKUPS=%HERE%backups"

rem --- the date and time, for the file name ---------------------------------
rem Taken from PowerShell because %DATE% is written differently depending on
rem the language Windows is set to. This is a single command, not a script.
set "STAMP="
for /f "delims=" %%D in ('powershell -NoProfile -Command "Get-Date -Format yyyy-MM-dd_HHmm"') do set "STAMP=%%D"
if not defined STAMP (
    call :fail "Could not read the date from Windows."
    exit /b 1
)
set "DAY=%STAMP:~8,2%"

call :log "Backup started."

rem --- settings ---------------------------------------------------------------
if not exist "%SETTINGS%" (
    call :fail "backup-settings.txt is missing. Copy backup-settings.example.txt to backup-settings.txt and fill it in."
    exit /b 1
)
for /f "usebackq eol=# tokens=1,* delims==" %%A in ("%SETTINGS%") do set "%%A=%%B"

if not defined DB_HOST set "DB_HOST=127.0.0.1"
if not defined DB_PORT set "DB_PORT=3306"
if not defined DB_NAME set "DB_NAME=csgo_project"
if not defined LOCAL_KEEP_DAYS set "LOCAL_KEEP_DAYS=3"
if not defined DB_USER (
    call :fail "DB_USER is empty in backup-settings.txt."
    exit /b 1
)
for %%V in (R2_ACCOUNT_ID R2_BUCKET R2_ACCESS_KEY R2_SECRET_KEY) do (
    if not defined %%V (
        call :fail "%%V is empty in backup-settings.txt."
        exit /b 1
    )
)

rem --- find the tools ------------------------------------------------------------
rem No brackets around this part on purpose: the (x86) in a Program Files
rem path would end a bracketed block early.
set "DUMP="
if not defined MARIADB_BIN goto find_mariadb
if exist "%MARIADB_BIN%\mariadb-dump.exe" set "DUMP=%MARIADB_BIN%\mariadb-dump.exe"
if not defined DUMP if exist "%MARIADB_BIN%\mysqldump.exe" set "DUMP=%MARIADB_BIN%\mysqldump.exe"
goto found_mariadb
:find_mariadb
for /d %%M in ("%ProgramFiles%\MariaDB*" "%ProgramFiles(x86)%\MariaDB*") do if exist "%%~M\bin\mariadb-dump.exe" set "DUMP=%%~M\bin\mariadb-dump.exe"
if not defined DUMP for /d %%M in ("%ProgramFiles%\MariaDB*" "%ProgramFiles(x86)%\MariaDB*") do if exist "%%~M\bin\mysqldump.exe" set "DUMP=%%~M\bin\mysqldump.exe"
:found_mariadb
if not defined DUMP (
    call :fail "Could not find mariadb-dump.exe. Set MARIADB_BIN in backup-settings.txt to the MariaDB bin folder."
    exit /b 1
)

set "CURL=curl.exe"
if defined CURL_EXE set "CURL=%CURL_EXE%"
"%CURL%" --version 2>nul | findstr /r /c:"^curl [89]\." >nul
if errorlevel 1 (
    call :fail "curl is missing or older than version 8. Download curl for Windows from curl.se, unzip it anywhere, and set CURL_EXE in backup-settings.txt to the full path of curl.exe."
    exit /b 1
)

if not exist "%BACKUPS%" mkdir "%BACKUPS%"

rem --- the password goes in a temporary file, never on the command line -------
rem (anything on a command line can be seen by every program on the machine).
rem Written with delayed expansion switched on only for the echo, so a password
rem containing & < > | ^ or ! is written exactly as it is.
set "CNF=%BACKUPS%\client-%RANDOM%%RANDOM%.cnf"
set "PASSLINE=password="%DB_PASSWORD%""
setlocal EnableDelayedExpansion
> "!CNF!" (
    echo [client]
    echo user=!DB_USER!
    echo(!PASSLINE!
)
endlocal

rem --- 1. dump ---------------------------------------------------------------------
rem Without --databases on purpose: the copy then carries no "use this database"
rem line, so the restore test can load it into a spare database and can never
rem write over the live one by accident.
set "NAME=csgo_project_%STAMP%"
set "SQL=%BACKUPS%\%NAME%.sql"
set "PACK=%BACKUPS%\%NAME%.tar.gz"

"%DUMP%" --defaults-extra-file="%CNF%" --host=%DB_HOST% --port=%DB_PORT% --single-transaction --quick --routines --triggers --events --hex-blob --default-character-set=utf8mb4 %DB_NAME% > "%SQL%" 2>> "%LOG%"
set "DUMP_RESULT=%ERRORLEVEL%"
del /q "%CNF%" >nul 2>&1
if not "%DUMP_RESULT%"=="0" (
    del /q "%SQL%" >nul 2>&1
    call :fail "mariadb-dump failed with code %DUMP_RESULT%. The reason is in backup-log.txt just above this line."
    exit /b 1
)
rem A dump that stopped half way has no closing line. Refuse to call it a backup.
findstr /c:"-- Dump completed" "%SQL%" >nul
if errorlevel 1 (
    del /q "%SQL%" >nul 2>&1
    call :fail "The database copy is incomplete (no end marker), so it was thrown away."
    exit /b 1
)

rem --- 2. pack --------------------------------------------------------------------
tar -czf "%PACK%" -C "%BACKUPS%" "%NAME%.sql"
if errorlevel 1 (
    call :fail "Could not pack the copy with tar."
    exit /b 1
)
del /q "%SQL%" >nul 2>&1
for %%F in ("%PACK%") do set "PACK_SIZE=%%~zF"

rem --- 3. send to Cloudflare R2 -----------------------------------------------------
set "R2=https://%R2_ACCOUNT_ID%.r2.cloudflarestorage.com/%R2_BUCKET%"
call :upload "nightly/%NAME%.tar.gz"
if errorlevel 1 exit /b 1
if "%DAY%"=="01" (
    call :upload "monthly/%NAME%.tar.gz"
    if errorlevel 1 exit /b 1
)

rem --- 4. tidy the local copies -----------------------------------------------------
forfiles /p "%BACKUPS%" /m *.tar.gz /d -%LOCAL_KEEP_DAYS% /c "cmd /c del /q @path" >nul 2>&1

call :log "Backup finished: %NAME%.tar.gz, %PACK_SIZE% bytes, sent to R2 bucket %R2_BUCKET%."
echo.
echo Backup finished: %NAME%.tar.gz
exit /b 0


rem ===========================================================================
:upload
rem %~1 = the name inside the bucket
"%CURL%" -sS --fail --retry 3 --retry-delay 10 --aws-sigv4 "aws:amz:auto:s3" --user "%R2_ACCESS_KEY%:%R2_SECRET_KEY%" -T "%PACK%" "%R2%/%~1" >> "%LOG%" 2>&1
if errorlevel 1 (
    call :fail "Upload to R2 failed for %~1. Check the R2 settings and that the API token can write to the bucket."
    exit /b 1
)
call :log "Sent %~1"
exit /b 0

:log
>> "%LOG%" echo [%STAMP%] %~1
exit /b 0

:fail
>> "%LOG%" echo [%STAMP%] FAILED: %~1
echo.
echo BACKUP FAILED: %~1
echo See backup-log.txt for details.
rem No brackets here either: the message itself may contain them.
if not defined ALERT_WEBHOOK_URL exit /b 1
"%CURL%" -sS -H "Content-Type: application/json" -d "{\"content\": \"Database backup FAILED on %COMPUTERNAME%: %~1\"}" "%ALERT_WEBHOOK_URL%" >nul 2>&1
exit /b 1
