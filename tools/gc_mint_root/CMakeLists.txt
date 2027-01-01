# ---------------------------------------------------------------------------
# Builds csgo_gc_mint, the case-opening library the admin launcher links.
#
# The GC folder (csgo-project\GC) is only the inner source
# folder of the GC project: it has no top-level CMake file and does not fetch
# protobuf itself. This file is that missing top level. It is used only by
# tools\build_mint_lib.bat, which passes CSGC_SOURCE_DIR (the GC folder) and,
# when an old download is lying around, FETCHCONTENT_SOURCE_DIR_PROTOBUF so
# nothing has to be downloaded.
#
# Everything here uses the DYNAMIC C runtime (/MD), because the launcher does.
# The GC's own top level uses the static one (/MT) for the game dll, and a
# library built that way cannot be linked into the launcher.
# ---------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.20)

project(csgo_gc_mint_root C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The GC folder sits next to the launcher folder, as ...\GC.
# Its old name, csgo_gc, is used only when GC is not there.
set(_cs_default_gc "${CMAKE_CURRENT_SOURCE_DIR}/../../../csgo-project-gc")
if (NOT EXISTS "${_cs_default_gc}/mint_roll.h" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../GC/mint_roll.h")
    set(_cs_default_gc "${CMAKE_CURRENT_SOURCE_DIR}/../../../GC")
endif()
set(CSGC_SOURCE_DIR "${_cs_default_gc}" CACHE PATH
    "The csgo_gc source folder (the one holding mint_roll.h)")
get_filename_component(CSGC_SOURCE_DIR "${CSGC_SOURCE_DIR}" ABSOLUTE)

if (NOT EXISTS "${CSGC_SOURCE_DIR}/mint_roll.h" OR NOT EXISTS "${CSGC_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "\nThe GC folder was not found at:\n    ${CSGC_SOURCE_DIR}\n"
        "It must contain mint_roll.h and CMakeLists.txt. Pass the right folder to "
        "tools\\build_mint_lib.bat, for example:\n"
        "    tools\\build_mint_lib.bat \"C:\\csgo-project\\GC\"\n")
endif()

if (CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(IS_32BIT ON)
endif()

# Only used by the game dll's copy step, which this build never runs, but the
# GC's CMake file expects it to be set.
if (CMAKE_SYSTEM_NAME STREQUAL "Windows")
    set(GC_LIB_DIR "x64")
else()
    set(GC_LIB_DIR "linux64")
endif()

if (MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
else()
    add_compile_options(-fpic -fvisibility=hidden)
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET FALSE)

# protobuf-lite 3.21, the same commit the GC project pins. Its generated files
# in GC\protobufs were made for this version, so it must not change.
set(protobuf_INSTALL OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_PROTOC_BINARIES OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(protobuf_WITH_ZLIB OFF CACHE BOOL "" FORCE)
set(protobuf_MSVC_STATIC_RUNTIME OFF CACHE BOOL "" FORCE)

FetchContent_Declare(protobuf
    GIT_REPOSITORY https://github.com/protocolbuffers/protobuf
    GIT_TAG 2798a968c330de223b711e4fe504800280f333fb
    GIT_SHALLOW TRUE)

FetchContent_MakeAvailable(protobuf)

# The steam headers, so the GC's CMake file finds the target it names. The
# mint library itself does not use them.
if (EXISTS "${CSGC_SOURCE_DIR}/steamworks/CMakeLists.txt")
    add_subdirectory("${CSGC_SOURCE_DIR}/steamworks" steamworks)
elseif (EXISTS "${CSGC_SOURCE_DIR}/../steamworks/CMakeLists.txt")
    add_subdirectory("${CSGC_SOURCE_DIR}/../steamworks" steamworks)
endif()

set(CSGC_BUILD_MINT_LIB ON CACHE BOOL "" FORCE)
add_subdirectory("${CSGC_SOURCE_DIR}" csgo_gc)

# Only the library is wanted here. The game dll also needs cryptopp and
# funchook, which this build does not fetch, so keep it out of "build all".
set_target_properties(csgo_gc PROPERTIES EXCLUDE_FROM_ALL TRUE)

message(STATUS "csgo_gc_mint: GC source  = ${CSGC_SOURCE_DIR}")
message(STATUS "csgo_gc_mint: protobuf   = ${protobuf_SOURCE_DIR}")
