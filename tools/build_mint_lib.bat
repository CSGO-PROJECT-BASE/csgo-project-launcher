@echo off
rem ===========================================================================
rem  CS:GO Project - build the case-opening library (csgo_gc_mint).
rem
rem  The community host rolls every item - unboxing,
rem  trade-up contracts, store purchases and gifts - with the GC's own code.
rem  That code lives in the GC folder and is built here into a small library
rem  that the launcher links.
rem
rem  Usage:
rem      tools\build_mint_lib.bat
rem          uses the GC folder next to this project:
rem          ...\GC
rem      tools\build_mint_lib.bat "D:\somewhere\csgo_gc"
rem          uses a different GC folder (the one that holds mint_roll.h)
rem
rem  What it does:
rem    1. Builds csgo_gc_mint from the GC folder into build-mint (in this
rem       project), using tools\gc_mint_root\CMakeLists.txt as the top level,
rem       because the GC folder does not have one of its own.
rem    2. Copies unusual_loot_lists.txt from the GC folder into assets\gc.
rem    3. Writes tools\mint_lib_flags.txt, which build.bat reads, so the
rem       launcher build finds the library.
rem
rem  build.bat runs this for you on every build, so normally you never need
rem  to run it by hand. The first run downloads nothing if the GC folder still
rem  has its old build32 folder (protobuf is reused from there); otherwise it
rem  needs Git and an internet connection once.
rem
rem  The library is built as Release, to match build.bat. build.bat debug sets
rem  CS_MINT_CONFIG=Debug so the two match (MSVC cannot link a Release library
rem  into a Debug exe or the other way round).
rem
rem  Needs Visual Studio 2022 with "Desktop development with C++", the same as
rem  the launcher.
rem ===========================================================================

setlocal EnableExtensions

rem This file lives in tools\, the project is the folder above.
cd /d "%~dp0.."
set "PROJECT=%CD%"

set "MCFG=Release"
if /i "%CS_MINT_CONFIG%"=="Debug" set "MCFG=Debug"
set "PBLIBNAME=libprotobuf-lite.lib"
if "%MCFG%"=="Debug" set "PBLIBNAME=libprotobuf-lited.lib"

rem --- the GC folder ---------------------------------------------------------
set "GC_ARG=%~1"
rem The GC folder is ..\csgo-project-gc, or ..\GC.
if "%GC_ARG%"=="" if exist "%PROJECT%\..\csgo-project-gc\mint_roll.h" set "GC_ARG=%PROJECT%\..\csgo-project-gc"
if "%GC_ARG%"=="" set "GC_ARG=%PROJECT%\..\GC"
for %%I in ("%GC_ARG%") do set "GC=%%~fI"
rem No trailing backslash: in quotes on a command line, \" reads as a quote.
if "%GC:~-1%"=="\" set "GC=%GC:~0,-1%"

echo.
echo  == Case-opening library (csgo_gc_mint) ======================
echo     GC folder : %GC%
echo     Project   : %PROJECT%
echo     Build     : %MCFG%
echo  =============================================================
echo.

if not exist "%GC%\mint_roll.h" goto no_gc
if not exist "%GC%\CMakeLists.txt" goto no_gc
goto have_gc
:no_gc
echo  [X] The GC folder was not found, or it has no mint_roll.h in it:
echo      %GC%
echo.
echo      Put the GC code at ...\GC, or run:
echo      tools\build_mint_lib.bat "C:\path\to\GC"
goto fail
:have_gc

rem --- cmake -----------------------------------------------------------------
rem The same search as build.bat. vswhere lives under "Program Files (x86)",
rem and that ")" would end a bracketed block early, so no brackets here.
set "CMAKE=cmake"
where cmake >nul 2>&1
if not errorlevel 1 goto have_cmake
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_cmake
set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH goto no_cmake
set "CMAKE=%VSPATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE%" goto no_cmake
goto have_cmake
:no_cmake
echo  [X] cmake is not on PATH, and no Visual Studio 2022 with the
echo      "Desktop development with C++" workload was found either.
goto fail
:have_cmake

rem --- protobuf: reuse an old download when there is one ---------------------
rem The GC pins protobuf 3.21. Its old 32-bit build folder already has that
rem source, so use it rather than downloading it again. The source is the same
rem for 32 and 64 bit; only the build is different, and that is done fresh.
set "PBSRC="
if exist "%GC%\build32\_deps\protobuf-src\CMakeLists.txt" set "PBSRC=%GC%\build32\_deps\protobuf-src"
if defined PBSRC goto pb_chosen
if exist "%GC%\build\_deps\protobuf-src\CMakeLists.txt" set "PBSRC=%GC%\build\_deps\protobuf-src"
if defined PBSRC goto pb_chosen
if exist "%GC%\..\build\_deps\protobuf-src\CMakeLists.txt" set "PBSRC=%GC%\..\build\_deps\protobuf-src"
if defined PBSRC goto pb_chosen
if exist "%GC%\..\build32\_deps\protobuf-src\CMakeLists.txt" set "PBSRC=%GC%\..\build32\_deps\protobuf-src"
:pb_chosen

set "PBFLAG="
if not defined PBSRC goto pb_download
for %%I in ("%PBSRC%") do set "PBSRC=%%~fI"
set PBFLAG="-DFETCHCONTENT_SOURCE_DIR_PROTOBUF:PATH=%PBSRC%"
set "PBINC=%PBSRC%\src"
echo  [i] protobuf: reusing %PBSRC%
goto pb_done
:pb_download
set "PBINC=%PROJECT%\build-mint\_deps\protobuf-src\src"
where git >nul 2>&1
if not errorlevel 1 goto pb_git_ok
echo  [X] protobuf has to be downloaded, and Git is not installed.
echo      Install Git for Windows, or put the GC's old build32 folder back
echo      inside the GC folder, then run this again.
goto fail
:pb_git_ok
echo  [i] protobuf: will be downloaded once ^(needs internet^)
:pb_done
echo.

rem --- a build folder made somewhere else is thrown away ---------------------
rem CMake remembers the full path it was made at. If this project or the GC
rem folder moved, start again rather than fail with a message about caches.
if not exist "build-mint\CMakeCache.txt" goto cache_ok
set "CS_ROOT=%PROJECT%\tools\gc_mint_root"
set "CS_ROOT=%CS_ROOT:\=/%"
set "CS_GCFWD=%GC:\=/%"
set "CS_CACHED="
for /f "usebackq tokens=1,* delims==" %%C in (`findstr /b /c:"CMAKE_HOME_DIRECTORY:INTERNAL=" "build-mint\CMakeCache.txt"`) do set "CS_CACHED=%%D"
if /i not "%CS_CACHED%"=="%CS_ROOT%" goto cache_bad
set "CS_CACHED="
for /f "usebackq tokens=1,* delims==" %%C in (`findstr /b /c:"CSGC_SOURCE_DIR:PATH=" "build-mint\CMakeCache.txt"`) do set "CS_CACHED=%%D"
if /i not "%CS_CACHED%"=="%CS_GCFWD%" goto cache_bad
goto cache_ok
:cache_bad
echo  [i] The old build-mint folder was made for a different place. Starting again.
rmdir /s /q "build-mint"
:cache_ok

rem --- 1. configure and build ------------------------------------------------
echo  [1/3] Setting up the build...
"%CMAKE%" -S "tools\gc_mint_root" -B "build-mint" -G "Visual Studio 17 2022" -A x64 "-DCSGC_SOURCE_DIR:PATH=%GC%" -Dprotobuf_MSVC_STATIC_RUNTIME=OFF %PBFLAG%
if errorlevel 1 goto cmake_failed
echo.
echo  [2/3] Building csgo_gc_mint ^(%MCFG%^)...
"%CMAKE%" --build "build-mint" --target csgo_gc_mint --config %MCFG%
if errorlevel 1 goto build_failed
echo.

set "MINTLIB=%PROJECT%\build-mint\csgo_gc\%MCFG%\csgo_gc_mint.lib"
set "PBLIB=%PROJECT%\build-mint\_deps\protobuf-build\%MCFG%\%PBLIBNAME%"
if not exist "%MINTLIB%" goto missing_out
if not exist "%PBLIB%" goto missing_out
if not exist "%PBINC%\google\protobuf\message_lite.h" goto missing_out

rem --- the C runtime check ---------------------------------------------------
rem The launcher uses the DLL runtime (/MD). A library built with the static
rem one (/MT) asks the linker for LIBCMT, and the launcher link then fails with
rem pages of "already defined in" errors. Catch that here, in one line.
findstr /m /c:"LIBCMT" "%MINTLIB%" >nul 2>&1
if not errorlevel 1 goto wrong_crt
findstr /m /c:"LIBCMT" "%PBLIB%" >nul 2>&1
if not errorlevel 1 goto wrong_crt

rem --- 2. the item lists -----------------------------------------------------
echo  [3/3] Copying the item lists and writing tools\mint_lib_flags.txt...
if not exist "assets\gc" mkdir "assets\gc"
if exist "%GC%\unusual_loot_lists.txt" copy /y "%GC%\unusual_loot_lists.txt" "assets\gc\unusual_loot_lists.txt" >nul
rem items_game.txt is the game's own item list. The GC folder does not carry
rem it, so the copy already in assets\gc is kept. It is only replaced when a
rem full GC layout with csgo\scripts\items next to the GC folder is present.
if exist "%GC%\..\csgo\scripts\items\items_game.txt" copy /y "%GC%\..\csgo\scripts\items\items_game.txt" "assets\gc\items_game.txt" >nul
rem Your own game folder can be named here, so the host always rolls from the
rem same item list players have:
if defined CS_GAME_FOLDER if exist "%CS_GAME_FOLDER%\csgo\scripts\items\items_game.txt" copy /y "%CS_GAME_FOLDER%\csgo\scripts\items\items_game.txt" "assets\gc\items_game.txt" >nul
if not exist "assets\gc\items_game.txt" echo  [!] assets\gc\items_game.txt is missing. The host needs it to know the items.
if not exist "assets\gc\unusual_loot_lists.txt" echo  [!] assets\gc\unusual_loot_lists.txt is missing.

rem --- 3. the flags build.bat reads ------------------------------------------
rem One line, no quotes lost: every path is in quotes because they have spaces.
> "tools\mint_lib_flags.txt" echo -DCS_CSGO_GC_DIR="%GC%" -DCS_GC_MINT_LIB="%MINTLIB%" -DCS_GC_PROTOBUF_INCLUDE_DIR="%PBINC%" -DCS_GC_PROTOBUF_LIB="%PBLIB%"
> "tools\mint_lib_cmake_args.txt" echo "%CMAKE%" -S "tools\gc_mint_root" -B "build-mint" -G "Visual Studio 17 2022" -A x64 "-DCSGC_SOURCE_DIR:PATH=%GC%" -Dprotobuf_MSVC_STATIC_RUNTIME=OFF %PBFLAG%

echo.
echo  =============================================================
echo   Case-opening library ready.
echo.
echo     %MINTLIB%
echo.
echo   tools\mint_lib_flags.txt now points at it. build.bat will build
echo   the host WITH minting.
echo  =============================================================
echo.
call :maybe_pause
exit /b 0

:cmake_failed
echo.
echo  [X] Setting up the build failed. See the messages above.
echo      If it says it could not download protobuf, this PC needs internet
echo      access and Git for the first run only.
goto fail

:build_failed
echo.
echo  [X] The library did not compile. See the first "error" line above.
goto fail

:missing_out
echo  [X] The build said it worked, but these were not all made:
echo      %MINTLIB%
echo      %PBLIB%
echo      %PBINC%\google\protobuf\message_lite.h
goto fail

:wrong_crt
echo  [X] The library was built with the static C runtime ^(/MT^), and the
echo      launcher needs the DLL one ^(/MD^). Delete the build-mint folder in
echo      the project and run this again.
goto fail

:fail
echo.
echo  The case-opening library was NOT built. tools\mint_lib_flags.txt was
echo  left as it was.
echo.
call :maybe_pause
exit /b 1

rem Pause only when double-clicked, never when build.bat calls this. Same rule
rem as build.bat: CS_NO_PAUSE wins, otherwise a quoted .bat path in the
rem command line means Explorer started it.
:maybe_pause
if defined CS_NO_PAUSE goto :eof
echo %cmdcmdline% | find ".bat""" >nul
if not errorlevel 1 pause
goto :eof
