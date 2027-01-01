# synp's C++ library, for a host to add with add_subdirectory(<synp>/cpp):
#
#   synp              the format: meta.json, .synp files and folders, packs, the user's state, tags, keys (C++17, the
#                     standard library only)
#   synp_catalog      the catalog, catalog.sqlite: built (catalog.h) and asked (query.h); needs SQLite with FTS5
#   synp_library      the library (library.h): packs found, the catalog kept current, the user's state, writes,
#                     history, trash and the journal, answered on a thread of its own; needs synp_catalog
#   synp_cli          the command line, synp(.exe): one request, or `synp serve` (cli/synp.cpp)
#   synp_conformance  the conformance runner (test/conformance.cpp), and the test "synp" that runs it on the folder
#                     this cpp/ is in; synp_library_conformance runs conformance/library in the program
#                     ("library") and through synp serve ("library-serve")
#
# Options, set before add_subdirectory or with -D:
#   SYNP_CATALOG        build synp_catalog (ON)
#   SYNP_SQLITE_TARGET  the host's SQLite target, built with SQLITE_ENABLE_FTS5 and with its progress handler (no
#                       SQLITE_OMIT_PROGRESS_CALLBACK: a library that closes stops its look by it); it may be defined
#                       after this directory is added. Empty: synp_sqlite3, built from third_party/sqlite, SQLite
#                       3.53.4 as released, so a build needs no network
#   SYNP_TESTS          build synp_conformance and its test (ON when this is the top project)
#
#   cmake -B build -S cpp && cmake --build build --config Release && ctest --test-dir build -C Release
cmake_minimum_required(VERSION 3.21)
project(synp_cpp LANGUAGES C CXX)

option(SYNP_CATALOG "Build synp_catalog, the catalog and its queries (needs SQLite)" ON)
set(SYNP_SQLITE_TARGET "" CACHE STRING "The host's SQLite target, with FTS5; empty for synp's own copy, third_party/sqlite")
option(SYNP_TESTS "Build the conformance runner" ${PROJECT_IS_TOP_LEVEL})

set(SYNP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")

function(synp_flags target)
  target_compile_features(${target} PUBLIC cxx_std_17)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W3 /utf-8)
  else()
    target_compile_options(${target} PRIVATE -Wall)
  endif()
  set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
endfunction()

add_library(synp STATIC src/json.cpp src/zip.cpp src/synp.cpp src/riff.cpp)
add_library(synp::synp ALIAS synp)
target_include_directories(synp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
synp_flags(synp)

if(SYNP_CATALOG)
  if(SYNP_SQLITE_TARGET)
    set(_synp_sqlite ${SYNP_SQLITE_TARGET})
  else()
    # SQLite's amalgamation, public domain, kept in third_party/sqlite so that a build needs no network; with its
    # full-text search.
    add_library(synp_sqlite3 STATIC third_party/sqlite/sqlite3.c)
    target_include_directories(synp_sqlite3 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite")
    target_compile_definitions(synp_sqlite3 PRIVATE SQLITE_ENABLE_FTS5 SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0 SQLITE_THREADSAFE=1)
    set_target_properties(synp_sqlite3 PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(UNIX)
      find_package(Threads REQUIRED)
      target_link_libraries(synp_sqlite3 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
    endif()
    set(_synp_sqlite synp_sqlite3)
  endif()

  # The catalog runs synp's own SQL, sql/schema.sql and the named statements of sql/catalog.sql, built into
  # synp_sql.h, which is made again when either file changes.
  file(READ "${SYNP_ROOT}/sql/schema.sql" SYNP_SCHEMA_SQL)
  file(READ "${SYNP_ROOT}/sql/catalog.sql" SYNP_CATALOG_SQL)
  configure_file(src/synp_sql.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/synp_sql.h" @ONLY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SYNP_ROOT}/sql/schema.sql" "${SYNP_ROOT}/sql/catalog.sql")

  add_library(synp_catalog STATIC src/catalog.cpp src/query.cpp)
  add_library(synp::catalog ALIAS synp_catalog)
  target_include_directories(synp_catalog PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
  target_link_libraries(synp_catalog PUBLIC synp ${_synp_sqlite})
  synp_flags(synp_catalog)

  add_library(synp_library STATIC src/library.cpp src/library_catalog.cpp src/library_files.cpp src/library_look.cpp src/library_reads.cpp
              src/library_writes.cpp src/library_manage.cpp src/library_analyse.cpp src/character.cpp)
  add_library(synp::library ALIAS synp_library)
  target_link_libraries(synp_library PUBLIC synp_catalog)
  if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(synp_library PUBLIC Threads::Threads)
  endif()
  synp_flags(synp_library)

  add_executable(synp_cli cli/synp.cpp)
  set_target_properties(synp_cli PROPERTIES OUTPUT_NAME synp)
  target_link_libraries(synp_cli PRIVATE synp_library)
  synp_flags(synp_cli)
endif()

if(SYNP_TESTS)
  add_executable(synp_conformance test/conformance.cpp)
  target_link_libraries(synp_conformance PRIVATE synp)
  synp_flags(synp_conformance)
  if(SYNP_CATALOG)
    target_link_libraries(synp_conformance PRIVATE synp_catalog)
    target_compile_definitions(synp_conformance PRIVATE SYNP_CONFORMANCE_CATALOG)
  endif()
  enable_testing()
  add_test(NAME synp COMMAND synp_conformance "${SYNP_ROOT}")
  if(SYNP_CATALOG)
    add_executable(synp_library_conformance test/library_conformance.cpp)
    target_link_libraries(synp_library_conformance PRIVATE synp_library)
    synp_flags(synp_library_conformance)
    add_test(NAME library COMMAND synp_library_conformance "${SYNP_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/library-cases")
    add_test(NAME library-serve COMMAND synp_library_conformance "${SYNP_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/library-serve-cases"
             --serve $<TARGET_FILE:synp_cli>)
    # Closing a library that is looking through its sources (library.md, section 13): told by the clock, on reads made
    # slow and on a pack of 100,000 items.
    add_executable(synp_library_close test/library_close.cpp)
    target_link_libraries(synp_library_close PRIVATE synp_library)
    synp_flags(synp_library_close)
    add_test(NAME library-close COMMAND synp_library_close "${CMAKE_CURRENT_BINARY_DIR}/library-close")
    # A library beside other programs (library.md, 2.2 and 5): files they hold open, and what another process writes.
    add_executable(synp_library_shared test/library_shared.cpp)
    target_link_libraries(synp_library_shared PRIVATE synp_library)
    synp_flags(synp_library_shared)
    add_test(NAME library-shared COMMAND synp_library_shared "${CMAKE_CURRENT_BINARY_DIR}/library-shared" $<TARGET_FILE:synp_cli>
             "${SYNP_ROOT}/conformance/library/strings.synpack")
    # What stands in a library's way (library.md, 2.2 and 5): locks held, a damaged catalog, a write that fails half way.
    add_executable(synp_library_stuck test/library_stuck.cpp)
    target_link_libraries(synp_library_stuck PRIVATE synp_library)
    synp_flags(synp_library_stuck)
    add_test(NAME library-stuck COMMAND synp_library_stuck "${CMAKE_CURRENT_BINARY_DIR}/library-stuck")
    # The analysers (library.md, 11.2) in a program: beside other requests, a library closed under them, and character.h.
    add_executable(synp_library_analyse test/library_analyse.cpp)
    target_link_libraries(synp_library_analyse PRIVATE synp_library)
    synp_flags(synp_library_analyse)
    add_test(NAME library-analyse COMMAND synp_library_analyse "${CMAKE_CURRENT_BINARY_DIR}/library-analyse")
    # A catalog kept current against one made afresh of the same files (library.md, section 5), after random writes.
    add_executable(synp_library_same test/library_same.cpp)
    target_link_libraries(synp_library_same PRIVATE synp_library)
    synp_flags(synp_library_same)
    add_test(NAME library-same COMMAND synp_library_same "${CMAKE_CURRENT_BINARY_DIR}/library-same")
    # What writes cost in packs of several sizes: numbers to read, no test.
    add_executable(synp_library_speed test/library_speed.cpp)
    target_link_libraries(synp_library_speed PRIVATE synp_library)
    synp_flags(synp_library_speed)
  endif()
endif()
