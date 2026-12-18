cmake_minimum_required(VERSION 3.21)
project(SkyrimQueryEngine VERSION 0.98.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# skqe.exe links the CRT statically so it stands alone. A Qt panel DLL (panels/) must
# share the host's dynamic CRT (/MD), so it builds the library with SKQE_DYNAMIC_CRT.
option(SKQE_DYNAMIC_CRT "Link the dynamic CRT (/MD), for the Qt panels" OFF)
if(SKQE_DYNAMIC_CRT)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
else()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# bsa-reader (GPL-3.0, github.com/cecell/bsa-reader): strings packed in BSAs,
# compressed ones too. Pinned to the commit of tag v0.1.1; library changes go
# to that repo, then bump this pin. Fetched before the project-wide flags so
# it builds with its own.
include(FetchContent)
set(SKQE_BSA_READER_TAG 88e40b4022050d0ea7d850a7804c56dcca58b77f)  # v0.1.1 (also skqe corpus add-files' extractor version)
FetchContent_Declare(bsa_reader
    GIT_REPOSITORY https://github.com/cecell/bsa-reader.git
    GIT_TAG ${SKQE_BSA_READER_TAG})
FetchContent_MakeAvailable(bsa_reader)
# beth-asset-metadata (GPL-3.0, github.com/cecell/beth-asset-metadata): DDS,
# TGA, NIF (header and texture paths), WAV / XWM / FUZ header facts for
# build-assets. Pinned to the commit of tag v0.5.0; changes go to that repo,
# then bump this pin.
set(SKQE_ASSET_METADATA_REPO "https://github.com/cecell/beth-asset-metadata.git" CACHE STRING "beth-asset-metadata: the git repository to fetch")
# v0.5.0 (f83147b): read_hkx project / character / behaviour-reference / sequence names, read_nif_body sky shader,
# NiSourceTexture and extra data names, a 32-bit hkx test, and the POSIX read_prefix allocation fix. A local checkout can be
# tried without editing this file: -DSKQE_ASSET_METADATA_REPO=C:/projects/beth-asset-metadata -DSKQE_ASSET_METADATA_TAG=<commit>
set(SKQE_ASSET_METADATA_TAG f83147becad3c47bba2e79ec4bf6cbdace6781d2 CACHE STRING "beth-asset-metadata: the commit")  # v0.5.0
FetchContent_Declare(asset_metadata
    GIT_REPOSITORY ${SKQE_ASSET_METADATA_REPO}
    GIT_TAG ${SKQE_ASSET_METADATA_TAG})
FetchContent_MakeAvailable(asset_metadata)
# skqe-papyrus-tools (GPL-3.0-only, github.com/cecell/skqe-papyrus-tools): the compiled-script reader (papyrus::pex::read) and
# find_form_refs, which build-assets uses for pex_form_refs and pex_lookups. Only its library is built (its pex command line tool
# needs skqe itself, which this project is). Pinned to a commit of its main (v0.97, release workflow tweaks); changes go to that
# repo, then bump this pin. A local checkout can be tried without editing this file:
# -DSKQE_PAPYRUS_REPO=C:/projects/skqe-papyrus-decompiler -DSKQE_PAPYRUS_TAG=<commit>
set(SKQE_PAPYRUS_REPO "https://github.com/cecell/skqe-papyrus-tools.git" CACHE STRING "skqe-papyrus-tools: the git repository to fetch")
set(SKQE_PAPYRUS_TAG 4a0aa2016516e39a6f87ad47475cef0d98785c09 CACHE STRING "skqe-papyrus-tools: the commit")
set(SKQE_PAPYRUS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(SKQE_PAPYRUS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(skqe_papyrus
    GIT_REPOSITORY ${SKQE_PAPYRUS_REPO}
    GIT_TAG ${SKQE_PAPYRUS_TAG})
FetchContent_MakeAvailable(skqe_papyrus)

# mimalloc (MIT, github.com/microsoft/mimalloc): the executables' operator new / delete, so the worker threads of a scan (skqe-w profile,
# skqe bash-tags) do not queue on the process heap's lock. Pinned to the commit of tag v2.2.4; built static, for the static CRT (/MT), with
# no malloc override (only C++ allocations go through it: src/alloc_override.cpp), so the exes still import no CRT DLL.
#   SKQE_MIMALLOC=AUTO (default) use it when it can be fetched; otherwise say so in a warning and build without it
#   SKQE_MIMALLOC=ON            it must work: an unreachable source (or a failed fetch) stops the configure
#   SKQE_MIMALLOC=OFF           the system allocator (the results are the same, only slower with many threads)
# The status line "mimalloc: ON" / "mimalloc: OFF (why)" says what this configure did.
# A build directory configured before this was a three-way option holds SKQE_MIMALLOC as a BOOL: ON there was the old default, so it becomes AUTO
# (an explicit OFF stays OFF).
get_property(skqe_mi_type CACHE SKQE_MIMALLOC PROPERTY TYPE)
if(skqe_mi_type STREQUAL "BOOL" AND SKQE_MIMALLOC)
    message(STATUS "SKQE_MIMALLOC: the cached BOOL ON becomes AUTO")
    set(SKQE_MIMALLOC "AUTO" CACHE STRING "mimalloc for operator new / delete in the executables: AUTO, ON or OFF" FORCE)
endif()
set(SKQE_MIMALLOC "AUTO" CACHE STRING "mimalloc for operator new / delete in the executables: AUTO, ON or OFF")
set_property(CACHE SKQE_MIMALLOC PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${SKQE_MIMALLOC}" SKQE_MIMALLOC_MODE)
if(SKQE_MIMALLOC_MODE MATCHES "^(ON|TRUE|YES|Y|1)$")
    set(SKQE_MIMALLOC_MODE ON)
elseif(NOT SKQE_MIMALLOC_MODE STREQUAL "AUTO")
    set(SKQE_MIMALLOC_MODE OFF)
endif()
set(SKQE_MIMALLOC_ON OFF)
set(SKQE_MIMALLOC_WHY "turned off (SKQE_MIMALLOC=OFF)")
if(NOT SKQE_MIMALLOC_MODE STREQUAL "OFF")
    set(SKQE_MIMALLOC_URL https://github.com/microsoft/mimalloc.git)
    set(SKQE_MIMALLOC_COMMIT fbd8b99c2b828428947d70fdc046bb55609be93e)  # v2.2.4
    set(SKQE_MIMALLOC_WHY "")
    if(NOT EXISTS "${FETCHCONTENT_BASE_DIR}/mimalloc-src/CMakeLists.txt" AND NOT FETCHCONTENT_FULLY_DISCONNECTED AND NOT FETCHCONTENT_SOURCE_DIR_MIMALLOC)
        find_program(SKQE_MIMALLOC_GIT git)
        if(SKQE_MIMALLOC_GIT)
            execute_process(COMMAND ${SKQE_MIMALLOC_GIT} ls-remote ${SKQE_MIMALLOC_URL} HEAD TIMEOUT 30
                RESULT_VARIABLE skqe_mi_rc OUTPUT_QUIET ERROR_QUIET)
            if(NOT skqe_mi_rc EQUAL 0)
                set(SKQE_MIMALLOC_WHY "${SKQE_MIMALLOC_URL} cannot be reached")
            endif()
        else()
            set(SKQE_MIMALLOC_WHY "git not found")
        endif()
    endif()
    if(SKQE_MIMALLOC_WHY)
        if(SKQE_MIMALLOC_MODE STREQUAL "ON")
            message(FATAL_ERROR "SKQE_MIMALLOC=ON but mimalloc cannot be fetched: ${SKQE_MIMALLOC_WHY}")
        endif()
        message(WARNING "mimalloc not used: ${SKQE_MIMALLOC_WHY} (SKQE_MIMALLOC=OFF silences this)")
    else()
        set(MI_BUILD_STATIC ON CACHE BOOL "" FORCE)
        set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
        set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
        set(MI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(MI_OVERRIDE OFF CACHE BOOL "" FORCE)
        set(MI_INSTALL_TOPLEVEL OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(mimalloc GIT_REPOSITORY ${SKQE_MIMALLOC_URL} GIT_TAG ${SKQE_MIMALLOC_COMMIT})
        FetchContent_MakeAvailable(mimalloc)
        if(TARGET mimalloc-static)
            set(SKQE_MIMALLOC_ON ON)
        elseif(SKQE_MIMALLOC_MODE STREQUAL "ON")
            message(FATAL_ERROR "SKQE_MIMALLOC=ON but the mimalloc-static target was not created")
        else()
            set(SKQE_MIMALLOC_WHY "the mimalloc-static target was not created")
            message(WARNING "mimalloc not used: ${SKQE_MIMALLOC_WHY}")
        endif()
    endif()
endif()
if(SKQE_MIMALLOC_ON)
    message(STATUS "mimalloc: ON")
else()
    message(STATUS "mimalloc: OFF (${SKQE_MIMALLOC_WHY})")
endif()
# Gives an executable mimalloc's operator new / delete (one translation unit, linked before the CRT's).
function(skqe_use_allocator target)
    if(SKQE_MIMALLOC_ON)
        target_sources(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/alloc_override.cpp)
        target_link_libraries(${target} PRIVATE mimalloc-static)
        target_compile_definitions(${target} PRIVATE SKQE_MIMALLOC)
    endif()
endfunction()

if(MSVC)
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    add_compile_options(/utf-8 "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/EHsc>")
else()
    # GCC 13+ and Clang (Linux). Sources are UTF-8.
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra>")
endif()
# Linux release builds: libstdc++ and libgcc linked in, so the binary needs only the system's glibc (and runs on
# systems with an older libstdc++).
option(SKQE_STATIC_LIBSTDCXX "Link libstdc++ and libgcc statically (GCC / Clang)" OFF)
if(SKQE_STATIC_LIBSTDCXX AND NOT MSVC)
    add_link_options(-static-libstdc++ -static-libgcc)
endif()
# Threads for every target (std::thread); on Windows this adds nothing.
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
link_libraries(Threads::Threads)

# SQLite (public domain amalgamation, third_party/sqlite, 3.54.1). THREADSAFE=2
# (multi-thread): a connection is used by one thread at a time, and threads
# may each have their own (db compare, assets compare, a UI hosting the
# watcher). THREADSAFE=0 made any two threads using SQLite at once unsafe.
add_library(sqlite3 STATIC third_party/sqlite/sqlite3.c)
target_include_directories(sqlite3 PUBLIC third_party/sqlite)
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=2 SQLITE_DQS=0 SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_OMIT_LOAD_EXTENSION SQLITE_ENABLE_FTS5 SQLITE_ENABLE_MATH_FUNCTIONS SQLITE_OMIT_DEPRECATED)
if(MSVC)
    target_compile_options(sqlite3 PRIVATE /W0)
else()
    target_compile_options(sqlite3 PRIVATE -w)
endif()

# The library: pattern engine (decodes subrecords from data/patterns.json),
# zlib inflate, localized strings, the plugin / record / field objects, and
# the database builders (build-db, build-assets).
add_library(skqe STATIC
    src/platform/platform_common.cpp
    src/platform/platform_win.cpp
    src/platform/platform_posix.cpp
    src/pattern_value.cpp
    src/pattern_engine.cpp
    src/inflate.cpp
    src/strings.cpp
    src/plugin.cpp
    src/db_schema.cpp
    src/db_build.cpp
    src/db_compare.cpp
    src/db_watch.cpp
    src/settings.cpp
    src/snapshot.cpp
    src/side_files.cpp
    src/itm.cpp
    src/asset_readers.cpp
    src/asset_build.cpp
    src/asset_compare.cpp
    src/staging_find.cpp
    src/asset_search.cpp
    src/check_tiers.cpp
    src/asset_check.cpp
    src/asset_loaded.cpp
    src/data_files.cpp
    src/record_diff.cpp
    src/bash_tags.cpp
    src/profile.cpp
    src/patch_decisions.cpp
    src/bash_tags_run.cpp
    src/invalid_refs.cpp
    src/plugin_skip.cpp
    src/master_cache.cpp
    src/bashed_patch.cpp
    src/dbq.cpp
    src/corpus.cpp
    src/dump_strings.cpp
    src/corpus_pg_common.cpp
    src/corpus_assets_common.cpp)
target_include_directories(skqe PUBLIC src)
# macOS: folder watching uses FSEvents (CoreServices); the Trash is NSFileManager's (Foundation, called through the Objective-C
# runtime, libobjc); iconv is its own library there.
if(APPLE)
    # Foundation is reached only through objc_getClass (no symbol of it is referenced): -needed_framework keeps it linked even
    # with -dead_strip_dylibs, else the Trash would fail at run time with "no NSFileManager".
    target_link_libraries(skqe PUBLIC "-framework CoreServices" "-Wl,-needed_framework,Foundation" objc iconv)
endif()
# The reader pins name skqe corpus add-files' extractor version.
set_source_files_properties(src/corpus_assets_common.cpp PROPERTIES COMPILE_DEFINITIONS
    "SKQE_BAM_COMMIT=\"${SKQE_ASSET_METADATA_TAG}\";SKQE_BSA_READER_COMMIT=\"${SKQE_BSA_READER_TAG}\"")

# The data files built into the exe, so a release works on its own. Off for local
# builds: skqe then reads them from SKQE_DATA or next to the exe, and editing one
# needs no build. A file found on disk always wins over the built-in copy (see
# src/data_files.h); a file not built in is read from disk only.
option(SKQE_EMBED_DATA "Build skqe's data files into the library" OFF)
# Which files under data/ to build in (names, ';'-separated). The default is every file skqe reads;
# a project that links the library and needs fewer can set a shorter list before adding skqe, e.g.
# set(SKQE_EMBED_DATA_FILES patterns.json CACHE STRING "" FORCE).
set(SKQE_EMBED_DATA_FILES_DEFAULT
    patterns.json ut_reference.sql search_filters.txt dbq_families.json bash_tags.csv
    bash_tags_analyzer.csv bash_tags_wb315.csv bethesda_plugins.txt wrye_bash_sse_tags.txt corpus_pg_schema.sql
    localized_fields.csv)
set(SKQE_EMBED_DATA_FILES "${SKQE_EMBED_DATA_FILES_DEFAULT}" CACHE STRING
    "With SKQE_EMBED_DATA=ON: the data/ files built in (names, ';'-separated)")
if(SKQE_EMBED_DATA)
    set(SKQE_DATA_FILES "")
    foreach(name IN LISTS SKQE_EMBED_DATA_FILES)
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/${name}" OR IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data/${name}")
            message(FATAL_ERROR "SKQE_EMBED_DATA_FILES: no file data/${name}")
        endif()
        list(APPEND SKQE_DATA_FILES "${CMAKE_CURRENT_SOURCE_DIR}/data/${name}")
    endforeach()
    if(NOT SKQE_DATA_FILES)
        message(FATAL_ERROR "SKQE_EMBED_DATA=ON with an empty SKQE_EMBED_DATA_FILES")
    endif()
    message(STATUS "skqe: building in ${SKQE_EMBED_DATA_FILES}")
    # The list goes to the script joined with '|': a ';' on a POSIX shell's command line would end the command.
    string(REPLACE ";" "|" skqe_data_files_joined "${SKQE_DATA_FILES}")
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/embedded_data.cpp
        COMMAND ${CMAKE_COMMAND} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/embedded_data.cpp
                "-DFILES=${skqe_data_files_joined}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_data.cmake
        DEPENDS ${SKQE_DATA_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_data.cmake
        COMMENT "Building the data files into skqe"
        VERBATIM)
    target_sources(skqe PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/embedded_data.cpp)
else()
    target_sources(skqe PRIVATE src/embedded_data_stub.cpp)
endif()
target_link_libraries(skqe PUBLIC sqlite3 PRIVATE bsa::reader asset::metadata skqe::papyrus)

# PostgreSQL (libpq) for skqe corpus add / pg-schema (src/corpus_pg.h):
#   SKQE_PG=AUTO (default) built when find_package(PostgreSQL) finds libpq; otherwise skqe builds and works as before
#                          and those two commands say Postgres support is not built
#   SKQE_PG=ON             libpq must be found
#   SKQE_PG=OFF            never
# Ubuntu: apt install libpq-dev. Windows: vcpkg's libpq with skqe's static CRT, built with the 14.44 toolset by the
# overlay triplet cmake/triplets/x64-windows-static-v143.cmake:
#   vcpkg install libpq:x64-windows-static-v143 --overlay-triplets=cmake/triplets
#   cmake ... -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows-static-v143
set(SKQE_PG "AUTO" CACHE STRING "PostgreSQL support (skqe corpus add): AUTO, ON or OFF")
set_property(CACHE SKQE_PG PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${SKQE_PG}" SKQE_PG_MODE)
set(SKQE_PG_ON OFF)
if(NOT SKQE_PG_MODE MATCHES "^(OFF|FALSE|NO|N|0)$")
    find_package(PostgreSQL QUIET)
    if(PostgreSQL_FOUND AND TARGET PostgreSQL::PostgreSQL)
        set(SKQE_PG_ON ON)
    elseif(SKQE_PG_MODE MATCHES "^(ON|TRUE|YES|Y|1)$")
        message(FATAL_ERROR "SKQE_PG=ON but libpq was not found (libpq-dev on Ubuntu; vcpkg libpq on Windows)")
    endif()
endif()
if(SKQE_PG_ON)
    message(STATUS "PostgreSQL support (SKQE_PG): ON, libpq ${PostgreSQL_VERSION_STRING}")
    target_sources(skqe PRIVATE src/corpus_pg.cpp src/corpus_assets_pg.cpp)
    target_link_libraries(skqe PRIVATE PostgreSQL::PostgreSQL)
    target_compile_definitions(skqe PUBLIC SKQE_PG)
    if(WIN32)
        target_link_libraries(skqe PRIVATE ws2_32 crypt32)  # a static libpq / OpenSSL
    endif()
else()
    message(STATUS "PostgreSQL support (SKQE_PG): OFF")
    target_sources(skqe PRIVATE src/corpus_pg_stub.cpp src/corpus_assets_pg_stub.cpp)
endif()
if(WIN32)
    # The Windows side of src/platform: CNG (SHA-256), the shell (known folders, the Recycle Bin), COM, the registry.
    target_link_libraries(skqe PRIVATE bcrypt shell32 ole32 advapi32)
endif()
target_compile_definitions(skqe PRIVATE SKQE_VERSION="${PROJECT_VERSION}")

# The terminal look shared by skqe dbq and skqe-w's edit menu (src/console.h):
# no database, no plugin writer.
add_library(skqe_console STATIC src/console.cpp)
target_include_directories(skqe_console PUBLIC src)

add_executable(skqe_cli tools/skqe.cpp tools/dbq_cli.cpp tools/corpus_cli.cpp)
if(WIN32)
    target_sources(skqe_cli PRIVATE res/skqe.rc)  # the icon
endif()
add_executable(lstring_audit tools/lstring_audit.cpp)
target_link_libraries(lstring_audit PRIVATE skqe)
skqe_use_allocator(lstring_audit)
set_target_properties(skqe_cli PROPERTIES OUTPUT_NAME skqe)
target_link_libraries(skqe_cli PRIVATE skqe skqe_console)
skqe_use_allocator(skqe_cli)
target_compile_definitions(skqe_cli PRIVATE SKQE_VERSION="${PROJECT_VERSION}")
# The commit this build comes from, for the stats file (skqe build-db --diagnostic). Read when CMake configures, and again
# when the branch's HEAD or the checked-out ref moves.
find_program(SKQE_GIT_EXE git)
set(SKQE_GIT_COMMIT "unknown")
if(SKQE_GIT_EXE)
    execute_process(COMMAND ${SKQE_GIT_EXE} rev-parse --short=10 HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        OUTPUT_VARIABLE skqe_git_out RESULT_VARIABLE skqe_git_rc OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(skqe_git_rc EQUAL 0 AND skqe_git_out)
        set(SKQE_GIT_COMMIT "${skqe_git_out}")
        foreach(skqe_ref HEAD)
            execute_process(COMMAND ${SKQE_GIT_EXE} rev-parse --git-path ${skqe_ref} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                OUTPUT_VARIABLE skqe_git_path OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(skqe_git_path)
                get_filename_component(skqe_git_path "${skqe_git_path}" ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${skqe_git_path})
            endif()
        endforeach()
        execute_process(COMMAND ${SKQE_GIT_EXE} symbolic-ref -q HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            OUTPUT_VARIABLE skqe_git_symref OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(skqe_git_symref)
            execute_process(COMMAND ${SKQE_GIT_EXE} rev-parse --git-path ${skqe_git_symref} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                OUTPUT_VARIABLE skqe_git_refpath OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            get_filename_component(skqe_git_refpath "${skqe_git_refpath}" ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
            if(EXISTS "${skqe_git_refpath}")
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${skqe_git_refpath})
            endif()
        endif()
    endif()
endif()
target_compile_definitions(skqe_cli PRIVATE SKQE_GIT_COMMIT="${SKQE_GIT_COMMIT}")
# skqe.exe looks for patterns.json next to itself. Copied whenever the catalog
# changes, not only when skqe.exe relinks.
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/patterns.json
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/patterns.json
            ${CMAKE_CURRENT_BINARY_DIR}/patterns.json
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/patterns.json)
# The localized-field list (data/localized_fields.csv) goes next to it too: the dump-strings tests read it
# beside the patterns.json they are given.
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/localized_fields.csv
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/localized_fields.csv
            ${CMAKE_CURRENT_BINARY_DIR}/localized_fields.csv
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/localized_fields.csv)
add_custom_target(skqe_patterns ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/patterns.json
    ${CMAKE_CURRENT_BINARY_DIR}/localized_fields.csv)
# skqe search's rules, next to the exe.
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/search_filters.txt
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/search_filters.txt ${CMAKE_CURRENT_BINARY_DIR}/search_filters.txt
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/search_filters.txt)
add_custom_target(skqe_search_filters ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/search_filters.txt)
# skqe dbq's question families, next to the exe.
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/dbq_families.json
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/dbq_families.json ${CMAKE_CURRENT_BINARY_DIR}/dbq_families.json
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/dbq_families.json)
add_custom_target(skqe_dbq_families ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/dbq_families.json)
# skqe bash-tags' tag tables (and skqe-w profile's), and the PostgreSQL schema skqe corpus pg-schema runs, next to the exes.
foreach(f bash_tags.csv bash_tags_analyzer.csv bash_tags_wb315.csv bethesda_plugins.txt wrye_bash_sse_tags.txt corpus_pg_schema.sql
    localized_fields.csv)
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${f}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/${f} ${CMAKE_CURRENT_BINARY_DIR}/${f}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/${f})
    list(APPEND SKQE_BASH_TAG_DATA ${CMAKE_CURRENT_BINARY_DIR}/${f})
endforeach()
add_custom_target(skqe_bash_tags ALL DEPENDS ${SKQE_BASH_TAG_DATA})
# The lookup tables build-db loads (ut_*), next to the exe.
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/ut_reference.sql
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/ut_reference.sql ${CMAKE_CURRENT_BINARY_DIR}/ut_reference.sql
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/ut_reference.sql)
add_custom_target(skqe_ut_reference ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/ut_reference.sql)

# Unit tests: hand-built valid and damaged plugins / strings files.
enable_testing()
add_executable(skqe_tests tests/test_skqe.cpp)
target_link_libraries(skqe_tests PRIVATE skqe skqe::papyrus)  # (the pex fixtures are written with its writer)
skqe_use_allocator(skqe_tests)
add_dependencies(skqe_tests skqe_cli)  # the snapshot tests run skqe.exe
add_test(NAME unit COMMAND skqe_tests ${CMAKE_CURRENT_SOURCE_DIR}/data/patterns.json)

# The plugin writer: an editable model over a plugin's bytes, field edits, and
# skqe-w.exe. A separate library and exe, so skqe.exe stays read-only and
# whoever links `skqe` gets neither it nor zlib. Built when this is the top-level
# project, or on request (-DSKQE_EDIT=ON).
# Format strings are checked (a %ls given a narrow path is silent output loss on Linux): a warning, as every build shows it.
if(NOT MSVC)
    add_compile_options(-Wformat)
endif()
# (on by default for Windows, Linux and macOS, the systems the platform layer is written for)
if(PROJECT_IS_TOP_LEVEL AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE))
    set(SKQE_EDIT_DEFAULT ON)
else()
    set(SKQE_EDIT_DEFAULT OFF)
endif()
option(SKQE_EDIT "Build the plugin writer" ${SKQE_EDIT_DEFAULT})
if(SKQE_EDIT)
    # zlib for deflate (skqe's own inflate covers reading). Only the sources
    # deflate needs, pinned to v1.3.1.
    FetchContent_Declare(zlib_src
        GIT_REPOSITORY https://github.com/madler/zlib.git
        GIT_TAG 51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf  # v1.3.1
        SOURCE_SUBDIR do-not-configure)
    FetchContent_MakeAvailable(zlib_src)
    add_library(skqe_zlib STATIC
        ${zlib_src_SOURCE_DIR}/adler32.c ${zlib_src_SOURCE_DIR}/compress.c ${zlib_src_SOURCE_DIR}/crc32.c
        ${zlib_src_SOURCE_DIR}/deflate.c ${zlib_src_SOURCE_DIR}/trees.c ${zlib_src_SOURCE_DIR}/zutil.c)
    target_include_directories(skqe_zlib PUBLIC ${zlib_src_SOURCE_DIR})
    target_compile_definitions(skqe_zlib PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    if(MSVC)
        target_compile_options(skqe_zlib PRIVATE /W0)
    else()
        target_compile_options(skqe_zlib PRIVATE -w)
    endif()


    # The NIF library (nif-ffi, a Rust static library with a C ABI): facts from
    # meshes (bounds, textures, strings, ...) and byte-exact string replacement.
    # Built from a checkout of the public repository SKQE_NIF_FFI_REPO (crates/nif-ffi), pinned by one commit
    # (SKQE_NIF_FFI_COMMIT; the workflows read the pin from this file, so it lives in one place).
    #   SKQE_NIF=AUTO  (default) build it when the checkout, cargo and the toolchain work; otherwise warn and
    #                  build without it (the NIF calls then report "NIF support not built")
    #   SKQE_NIF=ON    it must work: any problem stops the configure
    #   SKQE_NIF=OFF   skip it (an empty SKQE_NIF_FFI_DIR does too)
    # Checked at configure time: the checkout is at the pinned commit and has no changed tracked file, and a probe
    # build of the crate succeeds (cargo --locked --offline, after one `cargo fetch --locked` that gets the crates
    # the Cargo.lock names unless they are already in cargo's cache). The checkout is only built in, never changed;
    # its rust-toolchain.toml picks the Rust version (1.92.0), which rustup installs when it is missing.
    #   git clone <SKQE_NIF_FFI_REPO> <SKQE_NIF_FFI_DIR> && git -C <SKQE_NIF_FFI_DIR> checkout <commit>
    # Default checkout: Windows C:/projects/nif-rs-<short>; elsewhere $HOME/build/nif-rs-<short>.
    # Windows: target x86_64-pc-windows-msvc built for the static CRT (like this project, /MT): the exe imports no
    # CRT DLL (a test checks). Linux: target x86_64- or aarch64-unknown-linux-gnu without crt-static (glibc stays dynamic).
    # macOS: aarch64-apple-darwin.
    set(SKQE_NIF_FFI_REPO "https://github.com/cecell/nif-rs" CACHE STRING "Repository holding the nif-ffi crate")
    set(SKQE_NIF_FFI_COMMIT 3581248c7fb994d00cfff0f1453f3a6db9336c4d)  # nif-rs v1.5.0 (nif-ffi 1.5.0): the one place the pin lives
    string(SUBSTRING ${SKQE_NIF_FFI_COMMIT} 0 7 SKQE_NIF_FFI_SHORT)
    set(SKQE_NIF "AUTO" CACHE STRING "NIF library: AUTO, ON or OFF")
    set_property(CACHE SKQE_NIF PROPERTY STRINGS AUTO ON OFF)
    if(WIN32)
        set(SKQE_NIF_FFI_DIR_DEFAULT "C:/projects/nif-rs-${SKQE_NIF_FFI_SHORT}")
        set(SKQE_NIF_TARGET x86_64-pc-windows-msvc)
        set(SKQE_NIF_LIBNAME nif_ffi.lib)
        set(SKQE_NIF_RUSTFLAGS "-C target-feature=+crt-static")
        # What `cargo rustc ... -- --print native-static-libs` prints for this crate (Rust 1.92.0): system libraries
        # only (kernel32.lib ntdll.lib userenv.lib ws2_32.lib dbghelp.lib, and /defaultlib:libcmt, which the exe's
        # own static CRT already is).
        set(SKQE_NIF_NATIVE_LIBS kernel32 ntdll userenv ws2_32 dbghelp)
    elseif(APPLE)
        # macOS: Apple silicon only (aarch64-apple-darwin); an Intel Mac build would need x86_64-apple-darwin here.
        set(SKQE_NIF_FFI_DIR_DEFAULT "$ENV{HOME}/build/nif-rs-${SKQE_NIF_FFI_SHORT}")
        # The architecture built for: CMAKE_OSX_ARCHITECTURES when set (one only: a universal build would need both Rust targets
        # and a lipo of the two libraries), else the host's processor.
        set(SKQE_NIF_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
        if(CMAKE_OSX_ARCHITECTURES)
            list(LENGTH CMAKE_OSX_ARCHITECTURES SKQE_NIF_NARCH)
            if(SKQE_NIF_NARCH GREATER 1)
                message(FATAL_ERROR "NIF: CMAKE_OSX_ARCHITECTURES names ${SKQE_NIF_NARCH} architectures; nif-ffi is built for one (a universal build is not supported)")
            endif()
            set(SKQE_NIF_ARCH "${CMAKE_OSX_ARCHITECTURES}")
        endif()
        if(SKQE_NIF_ARCH MATCHES "^(arm64|aarch64)$")
            set(SKQE_NIF_TARGET aarch64-apple-darwin)
        elseif(SKQE_NIF_ARCH STREQUAL "x86_64")
            set(SKQE_NIF_TARGET x86_64-apple-darwin)
        else()
            message(FATAL_ERROR "NIF: no Rust target for the macOS architecture '${SKQE_NIF_ARCH}'")
        endif()
        set(SKQE_NIF_LIBNAME libnif_ffi.a)
        set(SKQE_NIF_RUSTFLAGS "")
        # The print on macOS (Rust 1.92.0): -lSystem -lc -lm, all three libSystem, which clang links into every
        # program already: no framework and nothing else to add.
        set(SKQE_NIF_NATIVE_LIBS "")
    else()
        set(SKQE_NIF_FFI_DIR_DEFAULT "$ENV{HOME}/build/nif-rs-${SKQE_NIF_FFI_SHORT}")
        # Linux on x86-64 or ARM64 (aarch64): the target follows the processor the build is for.
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
            set(SKQE_NIF_TARGET aarch64-unknown-linux-gnu)
        else()
            set(SKQE_NIF_TARGET x86_64-unknown-linux-gnu)
        endif()
        set(SKQE_NIF_LIBNAME libnif_ffi.a)
        set(SKQE_NIF_RUSTFLAGS "")
        # The same print on Linux (x86-64 and aarch64 alike): -lgcc_s -lutil -lrt -lpthread -lm -ldl -lc. They are listed
        # here, not detected: the set only changes with the Rust version or the crate's dependencies, and the pin fixes both
        # (a change that needs another library shows as an undefined symbol at link time). -lc is the compiler's own.
        set(SKQE_NIF_NATIVE_LIBS gcc_s util rt pthread m dl)
    endif()
    set(SKQE_NIF_FFI_DIR "${SKQE_NIF_FFI_DIR_DEFAULT}" CACHE PATH
        "Checkout of the nif-rs repository at SKQE_NIF_FFI_COMMIT; empty turns NIF off")
    set(SKQE_NIF_FFI_CRATE "${SKQE_NIF_FFI_DIR}/crates/nif-ffi")
    set(SKQE_NIF_ON OFF)
    set(SKQE_NIF_WHY "")
    if(SKQE_NIF STREQUAL "OFF" OR NOT SKQE_NIF_FFI_DIR)
        set(SKQE_NIF_WHY "turned off (SKQE_NIF=OFF or no SKQE_NIF_FFI_DIR)")
    elseif(SKQE_FUZZ)
        set(SKQE_NIF_WHY "turned off in a fuzz build")
    else()
        find_program(SKQE_CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{HOME}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
        find_program(SKQE_GIT git)
        if(NOT EXISTS "${SKQE_NIF_FFI_CRATE}/include/nif_api.h")
            set(SKQE_NIF_WHY "no nif-rs checkout at ${SKQE_NIF_FFI_DIR} (git clone ${SKQE_NIF_FFI_REPO} there and check out ${SKQE_NIF_FFI_COMMIT})")
        elseif(NOT SKQE_CARGO)
            set(SKQE_NIF_WHY "cargo not found")
        elseif(NOT SKQE_GIT)
            set(SKQE_NIF_WHY "git not found (needed to check the checkout)")
        endif()
        if(NOT SKQE_NIF_WHY)
            execute_process(COMMAND ${SKQE_GIT} -C ${SKQE_NIF_FFI_DIR} rev-parse HEAD
                OUTPUT_VARIABLE SKQE_NIF_HEAD OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc ERROR_QUIET)
            if(NOT rc EQUAL 0 OR NOT SKQE_NIF_HEAD STREQUAL SKQE_NIF_FFI_COMMIT)
                set(SKQE_NIF_WHY "the checkout is at '${SKQE_NIF_HEAD}', not the pinned ${SKQE_NIF_FFI_COMMIT}")
            endif()
        endif()
        if(NOT SKQE_NIF_WHY)
            execute_process(COMMAND ${SKQE_GIT} -C ${SKQE_NIF_FFI_DIR} status --porcelain --untracked-files=no
                OUTPUT_VARIABLE SKQE_NIF_DIRTY OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc ERROR_QUIET)
            if(NOT rc EQUAL 0 OR SKQE_NIF_DIRTY)
                set(SKQE_NIF_WHY "the checkout has changed files")
            endif()
        endif()
        set(SKQE_NIF_LIB ${CMAKE_CURRENT_BINARY_DIR}/nif-ffi-target/${SKQE_NIF_TARGET}/release/${SKQE_NIF_LIBNAME})
        set(SKQE_NIF_ENV CARGO_TARGET_DIR=${CMAKE_CURRENT_BINARY_DIR}/nif-ffi-target CARGO_PROFILE_RELEASE_DEBUG=0)
        if(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
            # The Rust library built for the same oldest macOS as the rest (Rust's own default is lower).
            list(APPEND SKQE_NIF_ENV MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET})
        endif()
        if(SKQE_NIF_RUSTFLAGS)
            list(APPEND SKQE_NIF_ENV "RUSTFLAGS=${SKQE_NIF_RUSTFLAGS}")
        endif()
        set(SKQE_NIF_CARGO_CMD ${CMAKE_COMMAND} -E env ${SKQE_NIF_ENV}
            ${SKQE_CARGO} build --release --locked --offline -p nif-ffi --target ${SKQE_NIF_TARGET})
        if(NOT SKQE_NIF_WHY)
            # Get the crates the Cargo.lock names (a no-op when they are in cargo's cache), so the builds below can
            # run --offline. This is the only step that may use the network.
            execute_process(COMMAND ${SKQE_CARGO} fetch --locked --target ${SKQE_NIF_TARGET}
                WORKING_DIRECTORY ${SKQE_NIF_FFI_DIR}
                RESULT_VARIABLE rc OUTPUT_VARIABLE fetch_out ERROR_VARIABLE fetch_out)
            if(NOT rc EQUAL 0)
                string(SUBSTRING "${fetch_out}" 0 1500 fetch_head)
                set(SKQE_NIF_WHY "cargo fetch --locked failed (exit ${rc}): ${fetch_head}")
            endif()
        endif()
        if(NOT SKQE_NIF_WHY)
            # The probe is the build itself (cargo has nothing to do on the next run).
            execute_process(COMMAND ${SKQE_NIF_CARGO_CMD} WORKING_DIRECTORY ${SKQE_NIF_FFI_DIR}
                RESULT_VARIABLE rc OUTPUT_VARIABLE probe_out ERROR_VARIABLE probe_out)
            if(NOT rc EQUAL 0 OR NOT EXISTS "${SKQE_NIF_LIB}")
                string(SUBSTRING "${probe_out}" 0 1500 probe_head)
                set(SKQE_NIF_WHY "the probe build of nif-ffi failed (cargo exit ${rc}): ${probe_head}")
            endif()
        endif()
    endif()
    if(NOT SKQE_NIF_WHY)
        set(SKQE_NIF_ON ON)
        # cargo decides what is out of date (a no-op run is a fraction of a second), so the target runs every build.
        add_custom_target(nif_ffi_build
            COMMAND ${SKQE_NIF_CARGO_CMD}
            WORKING_DIRECTORY ${SKQE_NIF_FFI_DIR}
            BYPRODUCTS ${SKQE_NIF_LIB}
            COMMENT "Building nif-ffi (Rust)" VERBATIM)
        add_library(nif_ffi STATIC IMPORTED)
        set_target_properties(nif_ffi PROPERTIES IMPORTED_LOCATION ${SKQE_NIF_LIB})
        add_dependencies(nif_ffi nif_ffi_build)
        message(STATUS "NIF support: nif-ffi ${SKQE_NIF_FFI_COMMIT} from ${SKQE_NIF_FFI_DIR}")
    elseif(SKQE_NIF STREQUAL "ON")
        message(FATAL_ERROR "SKQE_NIF=ON but NIF support cannot be built: ${SKQE_NIF_WHY}")
    elseif(SKQE_NIF STREQUAL "AUTO" AND SKQE_NIF_FFI_DIR AND NOT SKQE_FUZZ)
        message(WARNING "NIF support not built: ${SKQE_NIF_WHY}")
    else()
        message(STATUS "NIF support: not built (${SKQE_NIF_WHY})")
    endif()

    add_library(skqe_edit STATIC
        src/edit/record_body.cpp
        src/edit/document.cpp
        src/edit/roundtrip.cpp
        src/edit/rebuild.cpp
        src/edit/formid_map.cpp
        src/edit/eslmap.cpp
        src/edit/eslify.cpp
        src/edit/esmify.cpp
        src/edit/esmify_verify.cpp
        src/edit/check.cpp
        src/edit/cycles.cpp
        src/edit/counts.cpp
        src/edit/crash_rules.cpp
        src/edit/validation.cpp
        src/edit/persistence.cpp
        src/edit/ops.cpp
        src/edit/journal.cpp
        src/edit/journal_log.cpp
        src/edit/field_model.cpp
        src/edit/vmad.cpp
        src/edit/seq.cpp
        src/edit/strings_json.cpp
        src/edit/upgrade_le.cpp
        src/edit/nav_geometry.cpp
        src/edit/nav_finalize.cpp
        src/edit/nav_doormarker.cpp
        src/edit/nav_finalize_view.cpp
        src/edit/nav_ops.cpp
        src/edit/nav_nvpp.cpp
        src/edit/nav_prims.cpp
        src/edit/nav_integrity.cpp
        src/edit/nav_overlap.cpp
        src/edit/nav_scan.cpp
        src/edit/nav_report.cpp
        src/nif/nif_lib.cpp
        src/nif/nif_source.cpp)
    target_link_libraries(skqe_edit PUBLIC skqe PRIVATE skqe_zlib bsa::reader)
    if(MSVC)
        target_compile_options(skqe_edit PRIVATE /bigobj)
    endif()  # ops.cpp is one translation unit with every op
    if(SKQE_NIF_ON)
        # nif_ffi and the system libraries a Rust static library needs (SKQE_NIF_NATIVE_LIBS).
        target_include_directories(skqe_edit PRIVATE ${SKQE_NIF_FFI_CRATE}/include)
        target_compile_definitions(skqe_edit PRIVATE SKQE_NIF_FFI SKQE_NIF_FFI_COMMIT="${SKQE_NIF_FFI_COMMIT}")
        target_link_libraries(skqe_edit PUBLIC nif_ffi ${SKQE_NIF_NATIVE_LIBS})
    endif()

    add_executable(skqe-w tools/skqeedit.cpp tools/edit_menu.cpp)
    target_link_libraries(skqe-w PRIVATE skqe_edit skqe_console)
    skqe_use_allocator(skqe-w)
    target_compile_definitions(skqe-w PRIVATE SKQE_VERSION="${PROJECT_VERSION}" SKQE_GIT_COMMIT="${SKQE_GIT_COMMIT}")
    add_dependencies(skqe-w skqe_patterns)
    add_dependencies(skqe_tests skqe-w)  # the check-assets database mode tests run skqe-w.exe
    # skqe-w.exe also reads these next to itself.
    foreach(f field_order.csv catalog_open.csv validation_rules.csv persistence_reasons.csv)
        add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${f}
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/${f} ${CMAKE_CURRENT_BINARY_DIR}/${f}
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/${f})
        list(APPEND SKQE_EDIT_DATA ${CMAKE_CURRENT_BINARY_DIR}/${f})
    endforeach()
    add_custom_target(skqe_edit_data ALL DEPENDS ${SKQE_EDIT_DATA})

    add_executable(skqeedit_tests tests/test_edit.cpp)
    if(MSVC)
        target_compile_options(skqeedit_tests PRIVATE /bigobj)
    endif()  # one translation unit holds every test
    target_link_libraries(skqeedit_tests PRIVATE skqe_edit asset::metadata bsa::reader skqe::papyrus)  # (the check-assets pex fixtures are written with its writer)
    skqe_use_allocator(skqeedit_tests)
    if(SKQE_NIF_ON)
        target_include_directories(skqeedit_tests PRIVATE ${SKQE_NIF_FFI_CRATE}/include)
        target_compile_definitions(skqeedit_tests PRIVATE SKQE_NIF_FFI)  # the tests call two exports the wrapper does not carry
    endif()
    if(SKQE_NIF STREQUAL "ON")
        target_compile_definitions(skqeedit_tests PRIVATE SKQE_NIF_REQUIRED)  # NIF was asked for: the NIF tests fail, not skip, without it
    endif()
    add_test(NAME edit COMMAND skqeedit_tests ${CMAKE_CURRENT_SOURCE_DIR}/data)
endif()

# Fuzzing (separate build dir): cmake -B build-fuzz -DSKQE_FUZZ=ON ...
# The library gets coverage + AddressSanitizer instrumentation; skqe_fuzz links
# libFuzzer's main. Needs MSVC's clang_rt.asan_dynamic DLL on PATH (vcvars).
option(SKQE_FUZZ "Build the libFuzzer target skqe_fuzz" OFF)
if(SKQE_FUZZ AND NOT MSVC)
    message(FATAL_ERROR "SKQE_FUZZ: the fuzz build uses MSVC's AddressSanitizer and libFuzzer flags (Windows only for now)")
endif()
if(SKQE_FUZZ)
    # Everything linked into skqe_fuzz must agree on ASan (container
    # annotations). Coverage-instrumented code needs libFuzzer's runtime, so
    # in a fuzz build only skqe_fuzz links: build that target alone.
    foreach(t skqe skqe_edit bsa_reader asset_metadata skqe_papyrus)
        target_compile_options(${t} PRIVATE /Zi /bigobj /fsanitize=address /fsanitize-coverage=inline-8bit-counters
            /fsanitize-coverage=edge /fsanitize-coverage=trace-cmp)
    endforeach()
    add_executable(skqe_fuzz tests/fuzz_plugin.cpp)
    target_compile_options(skqe_fuzz PRIVATE /Zi /fsanitize=address /fsanitize=fuzzer)
    target_link_libraries(skqe_fuzz PRIVATE skqe skqe_edit)
    target_link_options(skqe_fuzz PRIVATE /INCREMENTAL:NO /DEBUG)
    add_custom_command(TARGET skqe_fuzz POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/patterns.json
                $<TARGET_FILE_DIR:skqe_fuzz>/patterns.json
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/validation_rules.csv
                $<TARGET_FILE_DIR:skqe_fuzz>/validation_rules.csv
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/field_order.csv
                $<TARGET_FILE_DIR:skqe_fuzz>/field_order.csv
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/data/persistence_reasons.csv
                $<TARGET_FILE_DIR:skqe_fuzz>/persistence_reasons.csv)
endif()
