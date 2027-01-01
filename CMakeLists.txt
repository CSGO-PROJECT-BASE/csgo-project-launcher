# Two programs from one set of sources:
#   the launcher  what players run. No database, no admin commands.
#   the host      the community host: the same sources with CS_ADMIN_BUILD=1,
#                 the MariaDB connector and the GC's mint library.
# See README.md for what each one needs.
cmake_minimum_required(VERSION 3.20)
set(CS_LAUNCHER_VERSION "" CACHE STRING "Launcher version for this build (build.bat sets it)")
set(_cs_version "${CS_LAUNCHER_VERSION}")
if(NOT _cs_version AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/version.txt")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/version.txt" _cs_version LIMIT_COUNT 1 REGEX "^[0-9]+\\.[0-9]+\\.[0-9]+")
    string(STRIP "${_cs_version}" _cs_version)
endif()
if(NOT _cs_version)
    set(_cs_version "0.0.0")
endif()
if(NOT _cs_version MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "The launcher version '${_cs_version}' is not in the form 0.0.0 (see version.txt).")
endif()
project(CsgoProjectLauncher VERSION ${_cs_version} LANGUAGES CXX RC)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/bigobj)
endif()

option(CS_LTCG "Release builds use whole program optimisation (LTCG)" ON)
if(MSVC AND CS_LTCG)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    message(STATUS "Release builds use whole program optimisation (LTCG)")
endif()
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp")
message(STATUS "Found sources: ${SOURCES}")

set(DISCORDPP_INCLUDE_DIR "" CACHE PATH "Folder containing the Discord Social SDK header discordpp.h")
set(CS_DISCORD_AVAILABLE FALSE)
if(DISCORDPP_INCLUDE_DIR AND EXISTS "${DISCORDPP_INCLUDE_DIR}/discordpp.h")
    set(CS_DISCORD_AVAILABLE TRUE)
endif()
if(NOT CS_DISCORD_AVAILABLE)
    list(FILTER SOURCES EXCLUDE REGEX "/discord\\.cpp$")
    if(EXISTS "${CMAKE_SOURCE_DIR}/src/discord.cpp")
        message(STATUS "discordpp.h not found - src/discord.cpp is excluded, which is the "
            "NORMAL case and costs nothing: Rich Presence does not use the Social SDK any "
            "more. src/discord_status.cpp talks to the Discord desktop client directly over "
            "its local pipe, needs no SDK, and is always built. The SDK is only wanted for "
            "voice, which that pipe cannot carry.")
    endif()
endif()

set(DISCORDPP_LIBRARY "" CACHE FILEPATH "Discord Social SDK import library (.lib), if the SDK drop ships one")

set(CS_LAUNCHER_TARGETS CsgoProjectLauncher CsgoProjectHost)

execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_VARIABLE CS_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
if(NOT CS_GIT_HASH)
    string(TIMESTAMP CS_BUILD_TIME "%Y%m%d")
    set(CS_GIT_HASH "built-${CS_BUILD_TIME}")
else()
endif()
execute_process(
    COMMAND git status --porcelain
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_VARIABLE CS_GIT_DIRTY
    ERROR_QUIET)
if(CS_GIT_DIRTY)
    set(CS_GIT_HASH "${CS_GIT_HASH}+")
endif()
message(STATUS "Build stamp: ${CS_GIT_HASH}")
message(STATUS "Launcher version: ${PROJECT_VERSION}")

foreach(CS_TARGET IN LISTS CS_LAUNCHER_TARGETS)
    add_executable(${CS_TARGET} WIN32 ${SOURCES})
    target_compile_definitions(${CS_TARGET} PRIVATE
        CS_BUILD_STAMP="${CS_GIT_HASH}"
        CS_VERSION="${PROJECT_VERSION}"
        CS_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
        CS_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        CS_VERSION_PATCH=${PROJECT_VERSION_PATCH})
    target_sources(${CS_TARGET} PRIVATE "${CMAKE_SOURCE_DIR}/src/launcher.rc")
    target_link_libraries(${CS_TARGET} PRIVATE
        ws2_32
        iphlpapi
        winhttp
        bcrypt
        winmm
        dwmapi
        shell32
    )
    target_include_directories(${CS_TARGET} PRIVATE "${CMAKE_SOURCE_DIR}/include")
    target_include_directories(${CS_TARGET} PRIVATE "${CMAKE_SOURCE_DIR}/third_party")
    target_include_directories(${CS_TARGET} PRIVATE "${CMAKE_SOURCE_DIR}/src")
    set_target_properties(${CS_TARGET} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/LAUNCHER HERE"
    )
    foreach(OUTPUTCONFIG IN ITEMS DEBUG RELEASE MINSIZEREL RELWITHDEBINFO)
        set_target_properties(${CS_TARGET} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY_${OUTPUTCONFIG} "${CMAKE_SOURCE_DIR}/LAUNCHER HERE"
        )
    endforeach()
    if(MINGW)
        target_link_options(${CS_TARGET} PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    if(MSVC)
        target_link_options(${CS_TARGET} PRIVATE
            "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
    else()
        target_compile_definitions(${CS_TARGET} PRIVATE CS_EMBED_ADMIN_MANIFEST=1)
    endif()
endforeach()

add_custom_target(CsgoProjectAssets
    COMMAND ${CMAKE_COMMAND}
        "-DCS_ASSETS_SRC=${CMAKE_SOURCE_DIR}/assets"
        "-DCS_ASSETS_DST=${CMAKE_SOURCE_DIR}/LAUNCHER HERE/assets"
        -P "${CMAKE_SOURCE_DIR}/tools/sync_assets.cmake"
    COMMENT "Making LAUNCHER HERE/assets match the assets folder"
    VERBATIM)
foreach(CS_TARGET IN LISTS CS_LAUNCHER_TARGETS)
    add_dependencies(${CS_TARGET} CsgoProjectAssets)
endforeach()

# System libraries the launcher and the host use.
foreach(CS_TARGET IN LISTS CS_LAUNCHER_TARGETS)
    target_link_libraries(${CS_TARGET} PRIVATE wintrust crypt32 psapi advapi32 wtsapi32
        d3d11 dxgi gdi32 user32 ole32 uuid windowscodecs)
endforeach()

option(CS_TRACY "Profiling build: Tracy zones in the launchers (never ship)" OFF)
if(CS_TRACY)
    include(FetchContent)
    set(TRACY_ENABLE ON CACHE BOOL "" FORCE)
    set(TRACY_STATIC ON CACHE BOOL "" FORCE)
    set(TRACY_ON_DEMAND ON CACHE BOOL "" FORCE)
    set(TRACY_NO_SAMPLING ON CACHE BOOL "" FORCE)
    set(TRACY_NO_SYSTEM_TRACING ON CACHE BOOL "" FORCE)
    set(TRACY_NO_CONTEXT_SWITCH ON CACHE BOOL "" FORCE)
    set(TRACY_NO_CRASH_HANDLER ON CACHE BOOL "" FORCE)
    set(TRACY_NO_FRAME_IMAGE ON CACHE BOOL "" FORCE)
    set(TRACY_NO_VSYNC_CAPTURE ON CACHE BOOL "" FORCE)
    set(TRACY_ONLY_LOCALHOST ON CACHE BOOL "" FORCE)
    set(TRACY_NO_BROADCAST ON CACHE BOOL "" FORCE)
    FetchContent_Declare(tracy
        GIT_REPOSITORY https://github.com/wolfpld/tracy.git
        GIT_TAG v0.11.1
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(tracy)
    foreach(CS_TARGET IN LISTS CS_LAUNCHER_TARGETS)
        target_link_libraries(${CS_TARGET} PRIVATE TracyClient)
        target_compile_definitions(${CS_TARGET} PRIVATE CS_TRACY=1)
        set_target_properties(${CS_TARGET} PROPERTIES OUTPUT_NAME "${CS_TARGET}-PROFILING")
    endforeach()
    message(STATUS "Launcher: PROFILING BUILD (Tracy) - do not ship")
endif()

target_compile_definitions(CsgoProjectLauncher PRIVATE HAVE_MARIADB=0)

target_compile_definitions(CsgoProjectHost PRIVATE CS_ADMIN_BUILD=1)
target_sources(CsgoProjectHost PRIVATE "${CMAKE_SOURCE_DIR}/src/match_drops.rc")
set_source_files_properties("${CMAKE_SOURCE_DIR}/src/match_drops.rc" PROPERTIES OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/host_data/match_drops/price_sheet.tsv;${CMAKE_SOURCE_DIR}/host_data/match_drops/drop_exclusions.cfg;${CMAKE_SOURCE_DIR}/host_data/match_drops/skin_collections.tsv;${CMAKE_SOURCE_DIR}/host_data/match_drops/drop_collections.cfg;${CMAKE_SOURCE_DIR}/host_data/match_drops/ghosthunt_skins.txt")
target_include_directories(CsgoProjectHost PRIVATE "${CMAKE_SOURCE_DIR}/src")
set_target_properties(CsgoProjectHost PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/HOST PROGRAM BUILT HERE")
foreach(OUTPUTCONFIG IN ITEMS DEBUG RELEASE MINSIZEREL RELWITHDEBINFO)
    set_target_properties(CsgoProjectHost PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY_${OUTPUTCONFIG} "${CMAKE_SOURCE_DIR}/HOST PROGRAM BUILT HERE")
endforeach()
set(MARIADB_VENDORED "${CMAKE_SOURCE_DIR}/third_party/mariadb-connector")
set(MARIADB_SRC "${CMAKE_SOURCE_DIR}/build-vs22/_deps/mariadbconnector-src")
set(MARIADB_BUILD "${CMAKE_SOURCE_DIR}/build-vs22/_deps/mariadbconnector-build")
set(MARIADB_AVAILABLE FALSE)
set(MARIADB_INCLUDE_DIRS "")
set(MARIADB_CLIENT_LIB "")
if(EXISTS "${MARIADB_VENDORED}/include/mysql.h" AND EXISTS "${MARIADB_VENDORED}/lib/mariadbclient.lib")
    set(MARIADB_AVAILABLE TRUE)
    set(MARIADB_INCLUDE_DIRS "${MARIADB_VENDORED}/include")
    set(MARIADB_CLIENT_LIB "${MARIADB_VENDORED}/lib/mariadbclient.lib")
    set(MARIADB_WHERE "third_party/mariadb-connector (vendored)")
elseif(EXISTS "${MARIADB_SRC}/include/mysql.h" AND EXISTS "${MARIADB_BUILD}/libmariadb/Release/mariadbclient.lib")
    set(MARIADB_AVAILABLE TRUE)
    set(MARIADB_INCLUDE_DIRS "${MARIADB_SRC}/include" "${MARIADB_BUILD}/include")
    set(MARIADB_CLIENT_LIB "${MARIADB_BUILD}/libmariadb/Release/mariadbclient.lib")
    set(MARIADB_WHERE "build-vs22/_deps (FetchContent tree)")
endif()
if(MARIADB_AVAILABLE)
    target_include_directories(CsgoProjectHost PRIVATE ${MARIADB_INCLUDE_DIRS})
    target_link_libraries(CsgoProjectHost PRIVATE
        "${MARIADB_CLIENT_LIB}"
        shlwapi
        crypt32
        secur32
    )
    target_compile_definitions(CsgoProjectHost PRIVATE HAVE_MARIADB=1)
    message(STATUS "MariaDB connector: ${MARIADB_WHERE}")
else()
    message(WARNING "MariaDB connector NOT found (looked in third_party/mariadb-connector and build-vs22/_deps) - "
        "building the HOST with the DATABASE STUB. It cannot host the community database. See third_party/mariadb-connector/README.md to restore it.")
    target_compile_definitions(CsgoProjectHost PRIVATE HAVE_MARIADB=0)
endif()

set(CS_CSGO_GC_DIR "" CACHE PATH "Path to the csgo_gc source tree (for the host mint library)")
set(CS_GC_MINT_LIB "" CACHE FILEPATH "Prebuilt csgo_gc_mint static library")
set(CS_GC_PROTOBUF_INCLUDE_DIR "" CACHE PATH "protobuf-lite include directory")
set(CS_GC_PROTOBUF_LIB "" CACHE FILEPATH "protobuf-lite library")

set(CS_HAVE_GC_MINT FALSE)
if(CS_CSGO_GC_DIR AND EXISTS "${CS_CSGO_GC_DIR}/mint_roll.h" AND CS_GC_MINT_LIB
   AND EXISTS "${CS_GC_MINT_LIB}")
    set(CS_HAVE_GC_MINT TRUE)
endif()

if(CS_CSGO_GC_DIR AND NOT CS_HAVE_GC_MINT)
    set(_cs_missing "")
    if(NOT EXISTS "${CS_CSGO_GC_DIR}/mint_roll.h")
        string(APPEND _cs_missing "\n      ${CS_CSGO_GC_DIR}/mint_roll.h")
    endif()
    if(NOT CS_GC_MINT_LIB OR NOT EXISTS "${CS_GC_MINT_LIB}")
        string(APPEND _cs_missing "\n      ${CS_GC_MINT_LIB}")
    endif()
    message(FATAL_ERROR
        "\nThe case-opening library was asked for (tools\\mint_lib_flags.txt) but these files are "
        "not on this PC:${_cs_missing}\n\n"
        "A host built now would refuse every case opening, trade-up, store purchase and gift, "
        "so the build has stopped.\n\n"
        "  To fix it: put the GC code (the GC folder with mint_roll.h in it) next to this "
        "project, as ...\\GC, and run build.bat again. build.bat "
        "builds the library from it and rewrites tools\\mint_lib_flags.txt with this PC's paths. "
        "(tools\\build_mint_lib.bat does the same on its own, and takes another GC folder as its "
        "first argument.)\n\n"
        "  To build without case opening on purpose (a player launcher only): run build.bat nomint.\n")
endif()

if(CS_HAVE_GC_MINT)
    message(STATUS "csgo_gc mint library found - the admin build can host minting")
    target_compile_definitions(CsgoProjectHost PRIVATE CS_HAVE_GC_MINT=1)
    target_include_directories(CsgoProjectHost PRIVATE "${CS_CSGO_GC_DIR}")
    if(CS_GC_PROTOBUF_INCLUDE_DIR)
        target_include_directories(CsgoProjectHost PRIVATE "${CS_GC_PROTOBUF_INCLUDE_DIR}")
    endif()
    target_link_libraries(CsgoProjectHost PRIVATE "${CS_GC_MINT_LIB}")
    if(CS_GC_PROTOBUF_LIB)
        target_link_libraries(CsgoProjectHost PRIVATE "${CS_GC_PROTOBUF_LIB}")
    endif()
else()
    message(WARNING
        "csgo_gc's mint library was NOT found, so CsgoProjectHost is being built "
        "WITHOUT the ability to mint items. It can still host everything else -- matchmaking, "
        "trading, the shop, bans, season rewards -- but unboxing, trade-up contracts, store "
        "purchases and gifts will be REFUSED for every player on this host, with an explanation. "
        "That is deliberate: minting requires the host and there is no client-side fallback, so a "
        "host that cannot mint says so rather than letting the game do it.\n"
        "\n"
        "  TO ENABLE IT, put the GC code at ...\\GC and run build.bat, "
        "or run this once:\n"
        "\n"
        "      tools\\build_mint_lib.bat\n"
        "\n"
        "  It builds csgo_gc_mint from the GC tree with the DYNAMIC CRT this launcher uses (the "
        "GC's own build/ is /MT and stays that way -- mixing the two gives the process two heaps), "
        "copies items_game.txt and unusual_loot_lists.txt into assets/gc, and prints the four -D "
        "flags. See docs/MINT_INTEGRITY.md, section \"If the library is missing\".")
endif()

target_compile_definitions(CsgoProjectLauncher PRIVATE CS_HAVE_GC_MINT=0)

set(CS_WEBVIEW2_VERSION "1.0.2792.45" CACHE STRING "Microsoft.Web.WebView2 NuGet package version")
option(CS_FETCH_WEBVIEW2 "Download the WebView2 SDK on configure when it is missing" ON)
set(CS_WEBVIEW2_ROOT "${CMAKE_SOURCE_DIR}/build-vs22/_deps/webview2")
set(CS_WEBVIEW2_INCLUDE_DIR "${CS_WEBVIEW2_ROOT}/build/native/include")

if(NOT EXISTS "${CS_WEBVIEW2_INCLUDE_DIR}/WebView2.h" AND CS_FETCH_WEBVIEW2 AND WIN32)
    set(CS_WEBVIEW2_NUPKG "${CMAKE_BINARY_DIR}/webview2-${CS_WEBVIEW2_VERSION}.zip")
    message(STATUS "Fetching WebView2 SDK ${CS_WEBVIEW2_VERSION} from nuget.org ...")
    file(DOWNLOAD
        "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${CS_WEBVIEW2_VERSION}"
        "${CS_WEBVIEW2_NUPKG}"
        STATUS CS_WEBVIEW2_DOWNLOAD_STATUS
        TLS_VERIFY ON)
    list(GET CS_WEBVIEW2_DOWNLOAD_STATUS 0 CS_WEBVIEW2_DOWNLOAD_CODE)
    if(CS_WEBVIEW2_DOWNLOAD_CODE EQUAL 0)
        file(MAKE_DIRECTORY "${CS_WEBVIEW2_ROOT}")
        file(ARCHIVE_EXTRACT INPUT "${CS_WEBVIEW2_NUPKG}" DESTINATION "${CS_WEBVIEW2_ROOT}")
        message(STATUS "WebView2 SDK unpacked into ${CS_WEBVIEW2_ROOT}")
    else()
        list(GET CS_WEBVIEW2_DOWNLOAD_STATUS 1 CS_WEBVIEW2_DOWNLOAD_MESSAGE)
        message(STATUS "WebView2 SDK download failed (${CS_WEBVIEW2_DOWNLOAD_MESSAGE}) - continuing without it.")
    endif()
    file(REMOVE "${CS_WEBVIEW2_NUPKG}")
endif()

if(CMAKE_GENERATOR_PLATFORM)
    string(TOLOWER "${CMAKE_GENERATOR_PLATFORM}" CS_WEBVIEW2_ARCH)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(CS_WEBVIEW2_ARCH "x64")
else()
    set(CS_WEBVIEW2_ARCH "x86")
endif()
if(CS_WEBVIEW2_ARCH STREQUAL "win32")
    set(CS_WEBVIEW2_ARCH "x86")
endif()
set(CS_WEBVIEW2_LIB "${CS_WEBVIEW2_ROOT}/build/native/${CS_WEBVIEW2_ARCH}/WebView2LoaderStatic.lib")

set(CS_WEBVIEW2_AVAILABLE FALSE)
if(MSVC AND EXISTS "${CS_WEBVIEW2_INCLUDE_DIR}/WebView2.h" AND EXISTS "${CS_WEBVIEW2_LIB}")
    set(CS_WEBVIEW2_AVAILABLE TRUE)
endif()

if(CS_WEBVIEW2_AVAILABLE)
    message(STATUS "WebView2 SDK found (${CS_WEBVIEW2_ARCH}) - building the web front end behind --ui web")
    foreach(CS_TARGET IN LISTS CS_LAUNCHER_TARGETS)
        target_compile_definitions(${CS_TARGET} PRIVATE CS_HAVE_WEBVIEW2=1)
        target_include_directories(${CS_TARGET} PRIVATE "${CS_WEBVIEW2_INCLUDE_DIR}")
        target_link_libraries(${CS_TARGET} PRIVATE
            "${CS_WEBVIEW2_LIB}"
            version
            shlwapi
        )
    endforeach()
else()
    message(STATUS "WebView2 SDK NOT available - building WITHOUT the web front end. "
        "The GDI client (the default) is unaffected; --ui web will explain and fall back. "
        "Re-run cmake with network access, or unpack the Microsoft.Web.WebView2 nupkg into "
        "build-vs22/_deps/webview2, to enable it.")
endif()

if(CS_WEBVIEW2_AVAILABLE AND NOT EXISTS "${CMAKE_SOURCE_DIR}/assets/ui/index.html")
    message(STATUS "assets/ui/index.html is missing - run: cd ui && npm install && npm run build "
        "(only needed for --ui web)")
elseif(CS_WEBVIEW2_AVAILABLE)
    file(GLOB_RECURSE CS_UI_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/ui/src/*"
        "${CMAKE_SOURCE_DIR}/ui/index.html"
        "${CMAKE_SOURCE_DIR}/ui/host.html"
        "${CMAKE_SOURCE_DIR}/ui/vite.config.ts"
        "${CMAKE_SOURCE_DIR}/ui/package.json")
    file(TIMESTAMP "${CMAKE_SOURCE_DIR}/assets/ui/index.html" CS_UI_BUILT_AT "%s" UTC)
    if(NOT CS_UI_BUILT_AT)
        message(WARNING
            "assets/ui has never been built, and it is the launcher's only interface: "
            "the exe will refuse to start. Run: npm --prefix ui install && npm --prefix ui run build")
        set(CS_UI_BUILT_AT 0)
    endif()
    set(CS_UI_STALE "")
    foreach(CS_UI_SOURCE IN LISTS CS_UI_SOURCES)
        file(TIMESTAMP "${CS_UI_SOURCE}" CS_UI_SOURCE_AT "%s" UTC)
        if(CS_UI_SOURCE_AT GREATER CS_UI_BUILT_AT)
            list(APPEND CS_UI_STALE "${CS_UI_SOURCE}")
        endif()
    endforeach()
    if(CS_UI_STALE)
        list(LENGTH CS_UI_STALE CS_UI_STALE_COUNT)
        message(WARNING
            "The web UI bundle in assets/ui is OLDER than ${CS_UI_STALE_COUNT} file(s) in ui/. "
            "--ui web will run the previous build and your recent front-end changes will be "
            "silently absent. Run: npm --prefix ui run build")
    endif()

    if(NOT EXISTS "${CMAKE_SOURCE_DIR}/assets/ui/host.html")
        message(WARNING
            "assets/ui/host.html is missing, so --host-ui (the community host window) will "
            "refuse to start. The ordinary launcher is unaffected. This is what an old bundle "
            "looks like: rebuild it with npm --prefix ui run build")
    endif()
endif()

if(CS_DISCORD_AVAILABLE)
    message(STATUS "Discord Social SDK found - building src/discord.cpp with Rich Presence enabled")
    foreach(CS_TARGET IN LISTS CS_LAUNCHER_TARGETS)
        target_include_directories(${CS_TARGET} PRIVATE "${DISCORDPP_INCLUDE_DIR}")
        target_compile_definitions(${CS_TARGET} PRIVATE CS_HAVE_DISCORD=1)
        if(DISCORDPP_LIBRARY)
            target_link_libraries(${CS_TARGET} PRIVATE "${DISCORDPP_LIBRARY}")
        endif()
    endforeach()
else()
    message(STATUS "Discord Rich Presence: ON, via the Discord desktop client's local pipe "
        "(src/discord_status.cpp). No SDK needed.")
endif()

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/tools/generate_bridge_types.py")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/generate_bridge_types.py" --check
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RESULT_VARIABLE CS_BRIDGE_TYPES_RESULT
        OUTPUT_VARIABLE CS_BRIDGE_TYPES_OUTPUT
        ERROR_VARIABLE CS_BRIDGE_TYPES_OUTPUT)
    string(STRIP "${CS_BRIDGE_TYPES_OUTPUT}" CS_BRIDGE_TYPES_OUTPUT)
    if(CS_BRIDGE_TYPES_RESULT EQUAL 0)
        message(STATUS "Bridge types are up to date")
    else()
        message(WARNING "Bridge TypeScript types are out of date or inconsistent:\n"
            "  ${CS_BRIDGE_TYPES_OUTPUT}\n"
            "  Run: python tools/generate_bridge_types.py")
    endif()
endif()

if(Python3_Interpreter_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/tools/generate_i18n_ts.py")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/generate_i18n_ts.py" --check
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RESULT_VARIABLE CS_I18N_TS_RESULT
        OUTPUT_VARIABLE CS_I18N_TS_OUTPUT
        ERROR_VARIABLE CS_I18N_TS_OUTPUT)
    string(STRIP "${CS_I18N_TS_OUTPUT}" CS_I18N_TS_OUTPUT)
    if(CS_I18N_TS_RESULT EQUAL 0)
        message(STATUS "Translation catalog is up to date")
    else()
        message(WARNING "The web translation catalog is out of date:\n"
            "  ${CS_I18N_TS_OUTPUT}\n"
            "  Run: python tools/generate_i18n_ts.py")
    endif()
endif()

option(BUILD_BRIDGE_TESTS "Build the JSON and bridge dispatcher unit tests" OFF)
if(BUILD_BRIDGE_TESTS)
    add_executable(TextEncodingTests
        "${CMAKE_SOURCE_DIR}/tools/text_encoding_tests.cpp"
    )
    target_include_directories(TextEncodingTests PRIVATE "${CMAKE_SOURCE_DIR}/include")

    add_executable(JsonTests
        "${CMAKE_SOURCE_DIR}/tools/json_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/json.cpp"
    )
    target_include_directories(JsonTests PRIVATE "${CMAKE_SOURCE_DIR}/include")

    add_executable(ClientSessionTests
        "${CMAKE_SOURCE_DIR}/tools/client_session_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/backend_rejection.cpp"
    )
    target_include_directories(ClientSessionTests PRIVATE "${CMAKE_SOURCE_DIR}/include")

    add_executable(MatchmakingProtocolTests
        "${CMAKE_SOURCE_DIR}/tools/matchmaking_protocol_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/matchmaking_protocol.cpp"
    )
    target_include_directories(MatchmakingProtocolTests PRIVATE "${CMAKE_SOURCE_DIR}/include")

    add_executable(MatchHistoryTests
        "${CMAKE_SOURCE_DIR}/tools/match_history_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/match_history.cpp"
    )
    target_include_directories(MatchHistoryTests PRIVATE "${CMAKE_SOURCE_DIR}/include")

    add_executable(LeaderboardTests
        "${CMAKE_SOURCE_DIR}/tools/leaderboard_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/leaderboard.cpp"
        "${CMAKE_SOURCE_DIR}/src/match_history.cpp"
    )
    target_include_directories(LeaderboardTests PRIVATE "${CMAKE_SOURCE_DIR}/include")

    add_executable(InventoryPricingTests
        "${CMAKE_SOURCE_DIR}/tools/inventory_pricing_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/inventory_pricing.cpp"
    )
    target_include_directories(InventoryPricingTests PRIVATE
        "${CMAKE_SOURCE_DIR}/include" "${CMAKE_SOURCE_DIR}/src")
    target_compile_definitions(InventoryPricingTests PRIVATE CS_BUILD_STAMP="${CS_GIT_HASH}")

    add_executable(InventoryGrantsTests
        "${CMAKE_SOURCE_DIR}/tools/inventory_grants_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/inventory_grants.cpp"
        "${CMAKE_SOURCE_DIR}/src/inventory_pricing.cpp"
    )
    target_include_directories(InventoryGrantsTests PRIVATE
        "${CMAKE_SOURCE_DIR}/include" "${CMAKE_SOURCE_DIR}/src")
    target_compile_definitions(InventoryGrantsTests PRIVATE CS_BUILD_STAMP="${CS_GIT_HASH}")

    add_executable(SteamAvatarTests
        "${CMAKE_SOURCE_DIR}/tools/steam_avatar_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/steam_avatars.cpp"
    )
    target_include_directories(SteamAvatarTests PRIVATE "${CMAKE_SOURCE_DIR}/include")

    add_executable(SeasonRewardsTests
        "${CMAKE_SOURCE_DIR}/tools/season_rewards_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/season_rewards.cpp"
        "${CMAKE_SOURCE_DIR}/src/json.cpp"
    )
    target_include_directories(SeasonRewardsTests PRIVATE "${CMAKE_SOURCE_DIR}/include")

    add_executable(BridgeTests
        "${CMAKE_SOURCE_DIR}/tools/bridge_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/bridge_dispatcher.cpp"
        "${CMAKE_SOURCE_DIR}/src/json.cpp"
    )
    target_include_directories(BridgeTests PRIVATE "${CMAKE_SOURCE_DIR}/include")
    find_package(Threads REQUIRED)
    target_link_libraries(BridgeTests PRIVATE Threads::Threads)
endif()

option(BUILD_ELO_TESTS "Build the Elo calculator unit tests" OFF)
if(BUILD_ELO_TESTS)
    add_executable(EloCalculatorTests
        "${CMAKE_SOURCE_DIR}/tools/elo_calculator_tests.cpp"
        "${CMAKE_SOURCE_DIR}/src/elo_calculator.cpp"
    )
    target_include_directories(EloCalculatorTests PRIVATE "${CMAKE_SOURCE_DIR}/include")
endif()

if(WIN32)
    find_program(SIGNTOOL_EXECUTABLE signtool.exe)
    set(CODE_SIGN_CERT_PFX "$ENV{CODE_SIGN_CERT_PFX}")
    set(CODE_SIGN_PASSWORD "$ENV{CODE_SIGN_PASSWORD}")
    set(CODE_SIGN_TIMESTAMP_URL "http://timestamp.digicert.com" CACHE STRING "Timestamp server for code signing")
    set(CS_SIGNABLE_TARGETS ${CS_LAUNCHER_TARGETS})

    if(SIGNTOOL_EXECUTABLE AND CODE_SIGN_CERT_PFX)
        foreach(CS_TARGET IN LISTS CS_SIGNABLE_TARGETS)
            if(CODE_SIGN_PASSWORD)
                add_custom_command(TARGET ${CS_TARGET} POST_BUILD
                    COMMAND "${SIGNTOOL_EXECUTABLE}" sign /fd SHA256 /td SHA256 /tr "${CODE_SIGN_TIMESTAMP_URL}" /f "${CODE_SIGN_CERT_PFX}" /p "${CODE_SIGN_PASSWORD}" "$<TARGET_FILE:${CS_TARGET}>"
                    COMMENT "Signing ${CS_TARGET}"
                )
            else()
                add_custom_command(TARGET ${CS_TARGET} POST_BUILD
                    COMMAND "${SIGNTOOL_EXECUTABLE}" sign /fd SHA256 /td SHA256 /tr "${CODE_SIGN_TIMESTAMP_URL}" /f "${CODE_SIGN_CERT_PFX}" "$<TARGET_FILE:${CS_TARGET}>"
                    COMMENT "Signing ${CS_TARGET}"
                )
            endif()
        endforeach()
    elseif(SIGNTOOL_EXECUTABLE AND NOT CODE_SIGN_CERT_PFX)
        message(WARNING "CODE_SIGN_CERT_PFX environment variable is not set, skipping code signing.")
    elseif(NOT SIGNTOOL_EXECUTABLE AND CODE_SIGN_CERT_PFX)
        message(WARNING "signtool.exe not found, skipping code signing. Install Windows SDK or set PATH to signtool.")
    endif()
endif()

if(WIN32)
    add_executable(CsgoProjectLink WIN32 "${CMAKE_SOURCE_DIR}/tools/link_helper/csgo_project_link.cpp")
    target_include_directories(CsgoProjectLink PRIVATE "${CMAKE_SOURCE_DIR}/include")
    target_link_libraries(CsgoProjectLink PRIVATE shell32)
    set_target_properties(CsgoProjectLink PROPERTIES
        OUTPUT_NAME "CSGO Project Link"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/LAUNCHER HERE")
    foreach(OUTPUTCONFIG IN ITEMS DEBUG RELEASE MINSIZEREL RELWITHDEBINFO)
        set_target_properties(CsgoProjectLink PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY_${OUTPUTCONFIG} "${CMAKE_SOURCE_DIR}/LAUNCHER HERE")
    endforeach()
    foreach(CS_TARGET IN LISTS CS_LAUNCHER_TARGETS)
        add_dependencies(${CS_TARGET} CsgoProjectLink)
    endforeach()
endif()
