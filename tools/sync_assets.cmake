# ---------------------------------------------------------------------------
# CS:GO Project - make "LAUNCHER HERE/assets" match "assets" (7 Oct 2026).
#
# CMakeLists.txt runs this every time a launcher is built:
#
#     cmake -DCS_ASSETS_SRC=<project>/assets
#           -DCS_ASSETS_DST=<project>/LAUNCHER HERE/assets
#           -P tools/sync_assets.cmake
#
# WHY. The build used to copy the assets folder over the built one and never
# take anything away. A file removed from assets stayed in "LAUNCHER HERE"
# for ever, and every build of the interface leaves files with new names, so
# about 1,470 old interface files had piled up there and were being
# published with the launcher.
#
# WHAT IT DOES, in this order:
#   1. Copies every file from the source folder that is new or different
#      (a file with the same date and time is left alone, so the 228 MB
#      video tool is not copied again on every build).
#   2. Removes from the built folder everything the source folder does not
#      have.
# Backup files (any name containing ".bak_") are never copied, and any that
# are already in the built folder are removed.
#
# NOTHING THE LAUNCHER WRITES WHILE RUNNING LIVES IN THIS FOLDER. Its
# settings, logs, saved state and browser data all sit beside the exe, not
# under assets, so nothing of a player's or the owner's is removed here. If
# that ever changes, this script must be told about it first.
#
# It refuses to run unless both folders are called "assets" and are different
# folders, so a wrong path can never make it empty some other folder.
# ---------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.21)

if(NOT CS_ASSETS_SRC OR NOT CS_ASSETS_DST)
    message(FATAL_ERROR "sync_assets.cmake needs -DCS_ASSETS_SRC=... and -DCS_ASSETS_DST=...")
endif()
get_filename_component(SRC "${CS_ASSETS_SRC}" ABSOLUTE)
get_filename_component(DST "${CS_ASSETS_DST}" ABSOLUTE)
get_filename_component(SRC_NAME "${SRC}" NAME)
get_filename_component(DST_NAME "${DST}" NAME)
get_filename_component(DST_PARENT "${DST}" DIRECTORY)

if(NOT SRC_NAME STREQUAL "assets" OR NOT DST_NAME STREQUAL "assets")
    message(FATAL_ERROR "sync_assets.cmake only works on folders called 'assets' (got '${SRC}' and '${DST}').")
endif()
if(NOT IS_DIRECTORY "${SRC}")
    message(FATAL_ERROR "The assets folder is missing: ${SRC}")
endif()
string(TOLOWER "${SRC}" SRC_LOWER)
string(TOLOWER "${DST}" DST_LOWER)
if(SRC_LOWER STREQUAL DST_LOWER)
    message(FATAL_ERROR "sync_assets.cmake was given the same folder twice: ${SRC}")
endif()
# The interface is the one thing the launcher cannot start without. If the
# source has none, stop before touching the built copy: better yesterday's
# interface than none.
if(NOT EXISTS "${SRC}/ui/index.html")
    message(FATAL_ERROR "assets/ui/index.html is missing, so the built assets folder was left as it is.")
endif()

# --- 1. copy what is new or different -------------------------------------
file(MAKE_DIRECTORY "${DST_PARENT}")
file(COPY "${SRC}" DESTINATION "${DST_PARENT}"
     PATTERN "*.bak_*" EXCLUDE)

# The copy above leaves a file alone when the built one has the same date and
# time. A file with the same date and time but a different SIZE is not the
# same file, so those are copied here regardless.
file(GLOB_RECURSE WANTED LIST_DIRECTORIES false RELATIVE "${SRC}" "${SRC}/*")
foreach(REL IN LISTS WANTED)
    if(REL MATCHES "\\.bak_" OR NOT EXISTS "${DST}/${REL}" OR IS_DIRECTORY "${DST}/${REL}")
        continue()
    endif()
    file(SIZE "${SRC}/${REL}" SRC_SIZE)
    file(SIZE "${DST}/${REL}" DST_SIZE)
    if(NOT SRC_SIZE EQUAL DST_SIZE)
        file(COPY_FILE "${SRC}/${REL}" "${DST}/${REL}")
    endif()
endforeach()

# --- 2. remove what the source does not have ------------------------------
file(GLOB_RECURSE BUILT LIST_DIRECTORIES true RELATIVE "${DST}" "${DST}/*")
# Longest paths first, so a folder's contents are dealt with before the folder.
list(SORT BUILT)
list(REVERSE BUILT)
set(REMOVED 0)
foreach(REL IN LISTS BUILT)
    if(REL STREQUAL "")
        continue()
    endif()
    set(REMOVE FALSE)
    if(REL MATCHES "\\.bak_")
        set(REMOVE TRUE)
    elseif(NOT EXISTS "${SRC}/${REL}")
        set(REMOVE TRUE)
    endif()
    if(REMOVE AND EXISTS "${DST}/${REL}")
        file(REMOVE_RECURSE "${DST}/${REL}")
        math(EXPR REMOVED "${REMOVED} + 1")
    endif()
endforeach()

if(REMOVED GREATER 0)
    message(STATUS "Assets: removed ${REMOVED} old file(s) or folder(s) that are no longer in the assets folder.")
endif()
