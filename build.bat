@echo off
rem ===========================================================================
rem  CS:GO Project - builds the launcher and the host. Just double-click it.
rem
rem      build.bat              rebuild (Release)
rem      build.bat debug        rebuild (Debug)
rem      build.bat clean        start again from nothing first
rem      build.bat nomint       without the case-opening library from the GC
rem
rem  Options can be used together, for example: build.bat clean nomint
rem
rem  It needs Visual Studio 2022 with "Desktop development with C++" and
rem  Node.js. Python is only used for a small check and may be missing.
rem  README.md says what else has to be in place.
rem ===========================================================================
setlocal

rem Run from the repository root regardless of where this was invoked.
cd /d "%~dp0"

set "CONFIG=Release"
set "DO_CLEAN=0"
set "DO_MINT=1"

rem --- arguments ------------------------------------------------------------
rem Each test is a parenthesised BLOCK. `if cond a & b` would run b
rem unconditionally -- cmd splits on & before the if ever sees it.
:parse_args
if "%~1"=="" goto args_done
if /i "%~1"=="release" (
    set "CONFIG=Release"
    shift
    goto parse_args
)
if /i "%~1"=="debug" (
    set "CONFIG=Debug"
    shift
    goto parse_args
)
if /i "%~1"=="clean" (
    set "DO_CLEAN=1"
    shift
    goto parse_args
)
if /i "%~1"=="nomint" (
    set "DO_MINT=0"
    shift
    goto parse_args
)
echo.
echo   Unknown option: %~1
echo   Usage: build.bat [release^|debug] [clean] [nomint]
echo.
exit /b 2
:args_done

echo.
echo  == CS:GO Project =========================================
echo     Configuration : %CONFIG%
echo     Repository    : %CD%
echo  =============================================================
echo.

rem --- npm ------------------------------------------------------------------
rem npm is npm.cmd, so every call below uses `call`. Without it cmd hands over
rem control and never returns, and everything after that line silently does
rem not run.
where npm >nul 2>&1
if errorlevel 1 (
    echo  [X] npm was not found on PATH.
    echo      Install Node.js 18 or newer from https://nodejs.org, then open a
    echo      NEW terminal so the updated PATH is picked up.
    goto fail
)

rem --- cmake ----------------------------------------------------------------
rem Resolved at top level. vswhere lives under "Program Files (x86)", and that
rem literal ")" would close a parenthesised block early if this ran inside one.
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
echo  [i] Using CMake from Visual Studio:
echo      %CMAKE%
echo.
goto have_cmake

:no_cmake
echo  [X] cmake is not on PATH, and no Visual Studio 2022 with the
echo      "Desktop development with C++" workload was found either.
echo      Install that workload, or put CMake 3.20+ on PATH.
goto fail

:have_cmake

rem --- clean ----------------------------------------------------------------
if "%DO_CLEAN%"=="1" (
    echo  [1/4] Cleaning...
    if exist "build-vs22" rmdir /s /q "build-vs22"
    if exist "ui\node_modules" rmdir /s /q "ui\node_modules"
    if exist "assets\ui" rmdir /s /q "assets\ui"
    echo        done.
    echo.
)

rem --- 1. interface dependencies -------------------------------------------
rem Installs when ui\node_modules is missing OR when ui\package.json has changed
rem since the last install. The second half is what a new package (three.js for
rem the 3D item preview, 4 Oct 2026) needs: node_modules already existed, so the
rem old "skip if the folder is there" rule never installed it and the build
rem failed on a missing import. The copy of package.json kept inside
rem node_modules is the record of what was last installed.
set "DEPS_STAMP=ui\node_modules\.cs_installed_package.json"
if not exist "ui\node_modules" (
    echo  [1/4] Installing interface dependencies ^(first run, takes a minute^)...
    goto deps_install
)
if not exist "%DEPS_STAMP%" goto deps_changed
fc /b "ui\package.json" "%DEPS_STAMP%" >nul 2>&1
if errorlevel 1 goto deps_changed
echo  [1/4] Interface dependencies already installed and up to date.
goto deps_done
:deps_changed
echo  [1/4] ui\package.json changed since the last install - updating dependencies...
:deps_install
call npm --prefix ui install
if errorlevel 1 (
    echo.
    echo  [X] npm install failed. See the output above.
    goto fail
)
copy /y "ui\package.json" "%DEPS_STAMP%" >nul
:deps_done
echo.

rem --- is the launcher's sticker code still the game's? (19 Dec 2026) -------
rem The launcher draws stickers with a copy of the game's own code. This only
rem warns, it never stops the build, and it is skipped without Python or the GC
rem folder. To refresh the copy:
rem   python tools\extract_sticker_modeller.py ..\GC src\sticker_modeller_core.inc
where python >nul 2>&1
if errorlevel 1 goto stickers_checked
set "GCFOR=..\csgo-project-gc"
if not exist "%GCFOR%\tools\join_parts.py" set "GCFOR=..\GC"
if not exist "%GCFOR%\tools\join_parts.py" goto stickers_checked
call python tools\extract_sticker_modeller.py --check "%GCFOR%" src\sticker_modeller_core.inc
if errorlevel 1 echo  [^!] Warning only: refresh the sticker code before the next release.
echo.
:stickers_checked

rem --- 2. the interface -----------------------------------------------------
echo  [2/4] Building the interface...
call npm --prefix ui run build
if errorlevel 1 (
    echo.
    echo  [X] The interface build failed. See the output above.
    echo      The launcher has NOT been rebuilt, on purpose: an exe built now
    echo      would ship the PREVIOUS interface with nothing to say so.
    goto fail
)
rem vite can exit 0 having written nothing if outDir points elsewhere.
if not exist "assets\ui\index.html" (
    echo.
    echo  [X] npm reported success but assets\ui\index.html does not exist.
    echo      Check "outDir" in ui\vite.config.ts - it must be ../assets/ui
    goto fail
)
rem The community host's page comes out of the SAME build, from the second
rem entry in ui\vite.config.ts. If it is missing, the launcher is fine and
rem --host-ui is broken - which would only be discovered on the host machine,
rem by the one person who cannot afford to discover it there.
if not exist "assets\ui\host.html" (
    echo.
    echo  [X] The interface built, but assets\ui\host.html is missing, so the
    echo      community host window ^(--host-ui^) would refuse to start.
    echo      Check "rollupOptions.input" in ui\vite.config.ts - it must list
    echo      both index.html and host.html.
    goto fail
)
echo.

rem --- 3. configure ---------------------------------------------------------
rem
rem A CMake cache remembers the ABSOLUTE PATH it was created at, so copying or
rem renaming this folder leaves build-vs22 pointing at the old one and CMake
rem refuses to configure:
rem
rem   The current CMakeCache.txt directory ...\current launcher stuff\build-vs22
rem   is different than the directory ...\csgo-project-Release-Day040926
rem
rem which is four lines of CMake talking about itself, in the middle of a
rem build, about a folder nobody asked it to care about. The answer is always
rem the same -- delete the cache -- so it is done here rather than printed as
rem homework. `build.bat clean` also fixes it, but that throws away
rem ui\node_modules and assets\ui too, which is several minutes of npm to
rem repair a problem that is one folder wide.
rem
rem Compared with /i because the cache writes the drive letter in lower case
rem and %%CD%% gives it in upper, and with forward slashes because the cache
rem stores the path that way.
if not exist "build-vs22\CMakeCache.txt" goto cache_ok
set "CS_HERE=%CD:\=/%"
set "CS_CACHED="
for /f "usebackq tokens=1,* delims==" %%C in (`findstr /b /c:"CMAKE_HOME_DIRECTORY:INTERNAL=" "build-vs22\CMakeCache.txt"`) do set "CS_CACHED=%%D"
if not defined CS_CACHED goto cache_ok
if /i "%CS_CACHED%"=="%CS_HERE%" goto cache_ok
echo  Build cache belongs to another folder, so it is being discarded:
echo      cache was made in: %CS_CACHED%
echo      building in:       %CS_HERE%
rmdir /s /q "build-vs22"
:cache_ok

rem --- the version ------------------------------------------------------------
rem version.txt holds the newest build's version. The very first build is 0.0.0.
rem After that a Release build is the next one: the last part goes up by one,
rem and a part that would reach 10 goes back to 0 and carries one to the part
rem before it (0.0.9 to 0.1.0, 0.9.9 to 1.0.0).
set "CS_OLDVER="
if exist "version.txt" set /p CS_OLDVER=<"version.txt"
if not defined CS_OLDVER goto first_version
set "CS_OLDVER=%CS_OLDVER: =%"
set "VMAJ="
set "VMIN="
set "VPAT="
for /f "tokens=1-3 delims=." %%a in ("%CS_OLDVER%") do (
    set "VMAJ=%%a"
    set "VMIN=%%b"
    set "VPAT=%%c"
)
rem Checked by turning each part into a number and back: anything that is not
rem exactly three plain numbers comes back different.
set "NMAJ=x"
set "NMIN=x"
set "NPAT=x"
set /a NMAJ=VMAJ >nul 2>&1
set /a NMIN=VMIN >nul 2>&1
set /a NPAT=VPAT >nul 2>&1
if not "%NMAJ%.%NMIN%.%NPAT%"=="%CS_OLDVER%" (
    echo  [X] version.txt should hold a version like 0.0.1, but it says: %CS_OLDVER%
    goto fail
)
set /a VPAT+=1
if %VPAT% GTR 9 (
    set /a VPAT=0
    set /a VMIN+=1
)
if %VMIN% GTR 9 (
    set /a VMIN=0
    set /a VMAJ+=1
)
set "CS_NEWVER=%VMAJ%.%VMIN%.%VPAT%"
goto version_done
:first_version
set "CS_OLDVER=0.0.0"
set "CS_NEWVER=0.0.0"
:version_done
rem A Debug build is not a release: it keeps the current number.
if /i "%CONFIG%"=="Debug" set "CS_NEWVER=%CS_OLDVER%"
echo  Launcher version for this build: %CS_NEWVER%
echo.

echo  [3/4] Configuring the C++ build...

rem --- the mint library -----------------------------------------------------
rem
rem The community host MINTS every item: unbox, both trade-up contracts, store
rem purchases and gifts. It does that with csgo_gc's own roll, compiled from the
rem GC tree into a static library (tools\build_mint_lib.bat builds it and writes
rem the four paths below).
rem
rem Why they are read from a FILE rather than left to the CMake cache: they ARE
rem cache variables, so a configure that sets them keeps them -- until
rem `build.bat clean` deletes build-vs22 and the cache with it. The next build
rem would then succeed, look identical, and produce a host that
rem refuses every unbox on the server. Reading them back every time is what
rem stops that being something anyone has to remember.
rem A goto rather than `if exist ... set /p ...<file` on one line: cmd sets up
rem redirection before it runs the command, and the one-liner form is exactly
rem the kind of parsing trap the comments at the top of this file exist about.
rem
rem Built here, before the flags are read, whenever the GC code is next to this
rem project. If the build of the library fails, the whole build stops: a host
rem without it refuses every case opening, which must never ship by accident.
rem `build.bat nomint` skips it on purpose.
if not exist "build-vs22" mkdir "build-vs22"
set "MINTFLAGS="
set "CLEARMINT="
if "%DO_MINT%"=="0" set "CLEARMINT=-DCS_CSGO_GC_DIR= -DCS_GC_MINT_LIB= -DCS_GC_PROTOBUF_INCLUDE_DIR= -DCS_GC_PROTOBUF_LIB="
if "%DO_MINT%"=="0" goto mint_flags_done
rem The GC code is looked for next to this folder, as csgo-project-gc or GC.
set "GCDIR="
if exist "..\csgo-project-gc\mint_roll.h" set "GCDIR=..\csgo-project-gc"
if not defined GCDIR if exist "..\GC\mint_roll.h" set "GCDIR=..\GC"
if not defined GCDIR goto mint_read_flags
echo        building the case-opening library from %GCDIR% ...
set "CS_NO_PAUSE_SAVED=%CS_NO_PAUSE%"
set "CS_NO_PAUSE=1"
set "CS_MINT_CONFIG=%CONFIG%"
call "tools\build_mint_lib.bat" "%GCDIR%"
set "CS_MINT_RESULT=%ERRORLEVEL%"
set "CS_NO_PAUSE=%CS_NO_PAUSE_SAVED%"
if "%CS_MINT_RESULT%"=="0" goto mint_read_flags
echo.
echo  [X] The case-opening library did not build ^(see above^), so the
echo      launcher was not built either. To build only the player launcher
echo      without it, run: build.bat nomint
goto fail
:mint_read_flags
if not exist "tools\mint_lib_flags.txt" goto mint_flags_done
set /p MINTFLAGS=<"tools\mint_lib_flags.txt"
:mint_flags_done
if defined MINTFLAGS (
    echo        minting: enabled ^(tools\mint_lib_flags.txt^)
) else (
    echo        minting: NOT configured. The host will refuse every
    echo                 unbox, contract, store purchase and gift.
    echo                 Put the GC code at ..\csgo-project-gc, or run
    echo                 tools\build_mint_lib.bat, to enable it.
)

"%CMAKE%" -S . -B build-vs22 -G "Visual Studio 17 2022" -A x64 %MINTFLAGS% %CLEARMINT% -DCS_LAUNCHER_VERSION=%CS_NEWVER%
if errorlevel 1 (
    echo.
    echo  [X] CMake configuration failed. See the output above.
    echo      If it says the case-opening library is not on this PC, follow
    echo      the steps it gives ^(tools\build_mint_lib.bat^).
    echo      If it could not fetch the WebView2 SDK, this machine needs
    echo      internet access - for the first configure only.
    goto fail
)
echo.

rem --- 4. build -------------------------------------------------------------
echo  [4/4] Building the launcher ^(%CONFIG%^)...
"%CMAKE%" --build build-vs22 --config %CONFIG%
if errorlevel 1 (
    echo.
    echo  [X] The C++ build failed. See the output above.
    goto fail
)
echo.

rem --- did it actually produce a launcher that can start? -------------------
if not exist "LAUNCHER HERE\CsgoProjectLauncher.exe" (
    echo  [X] The build reported success but the exe is missing.
    goto fail
)
if not exist "LAUNCHER HERE\assets\ui\index.html" (
    echo  [X] The launcher was built, but its interface files were not copied
    echo      next to it, so it will refuse to start. Try: build.bat clean
    goto fail
)

rem --- the host launcher folder --------------------------------------------
rem
rem "HOST LAUNCHER HERE" is a complete, self-contained community host: the
rem host program, CsgoProjectHost.exe, the assets, and the database
rem config. The launcher reads its own file name at startup, so that folder is
rem double-clickable with no flag and no shortcut.
rem
rem Assembled here rather than by CMake so the ordinary build is not slowed by
rem a second copy of the assets tree on every compile - the script copies only
rem what changed.
rem
rem Failing to assemble it does NOT fail the build: the player launcher is
rem finished and correct at this point, and a broken host folder should not
rem take it down with it.
rem A build with no case-opening library never replaces the host. The host
rem it would produce refuses every case opening, trade-up, store purchase and
rem gift, which is exactly what went live on 22 September 2026.
if not defined MINTFLAGS goto host_skipped
echo  Assembling the host launcher folder...
call "tools\make_host_folder.bat"
if errorlevel 1 (
    echo.
    echo  [!] The host launcher folder could not be assembled. The player
    echo      launcher above is fine and unaffected; only the host folder
    echo      is missing or out of date. See the message above.
    echo.
)
goto host_done
:host_skipped
echo.
echo  [!] HOST LAUNCHER HERE was NOT updated: this build has no case-opening
echo      library, so its host would refuse every case opening, trade-up,
echo      store purchase and gift. The player launcher is fine to ship.
echo      To build the host: put the GC code at ..\csgo-project-gc, then build.bat.
echo.
:host_done

:summary
if /i "%CONFIG%"=="Debug" goto release_done
> "version.txt" echo %CS_NEWVER%
:release_done
echo.
echo  =============================================================
echo   Build complete.  Version %CS_NEWVER%
echo.
echo     LAUNCHER HERE\CsgoProjectLauncher.exe
if exist "HOST LAUNCHER HERE\CsgoProjectHost.exe" (
    echo.
    echo   For the machine that hosts the community, copy this whole folder
    echo   to it and double-click the exe inside:
    echo.
    echo     HOST LAUNCHER HERE\CsgoProjectHost.exe
)
if not defined MINTFLAGS (
    echo.
    echo   NOTE: built WITHOUT the mint library, so the host
    echo         will refuse every unbox, contract, store purchase
    echo         and gift. Put the GC code at ..\csgo-project-gc and build again.
)
echo  =============================================================
echo.
call :maybe_pause
exit /b 0

:fail
echo.
echo  BUILD FAILED - the launcher was not updated.
echo.
call :maybe_pause
exit /b 1

rem Pause only when double-clicked from Explorer, so the window does not vanish
rem before anyone can read the error - but never from a prompt or a script,
rem where a batch file waiting for a keypress is a batch file that hangs.
rem
rem Two checks now, in order of how much they can be trusted:
rem   2. Whether the script path in the command line is QUOTED. Explorer
rem      quotes it; a prompt or a script generally does not. A heuristic, and
rem      it only decides when nobody has said either way.
rem
rem The heuristic FAILS TOWARDS NOT PAUSING on purpose. If `find` cannot parse
rem its own argument it returns a non-zero errorlevel, `if not errorlevel 1` is
rem false, and nothing pauses. A window that closes too fast is an annoyance; a
rem build that hangs forever waiting for a keypress is a broken setup.
:maybe_pause
if defined CS_NO_PAUSE goto :eof
echo %cmdcmdline% | find ".bat""" >nul
if not errorlevel 1 pause
goto :eof
