cmake_minimum_required(VERSION 3.16)
project(termchat VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------------------------------------------------------- libsodium
set(SODIUM_ROOT "" CACHE PATH "libsodium folder (include/ and lib/)")
if(WIN32 AND NOT SODIUM_ROOT)
  set(SODIUM_ROOT "${CMAKE_SOURCE_DIR}/third_party/libsodium-win64")
endif()
find_path(SODIUM_INCLUDE_DIR sodium.h HINTS "${SODIUM_ROOT}/include")
if(WIN32)
  find_library(SODIUM_LIBRARY NAMES libsodium.a sodium HINTS "${SODIUM_ROOT}/lib" NO_DEFAULT_PATH)
else()
  find_library(SODIUM_LIBRARY NAMES sodium HINTS "${SODIUM_ROOT}/lib")
endif()
if(NOT SODIUM_INCLUDE_DIR OR NOT SODIUM_LIBRARY)
  message(FATAL_ERROR "libsodium not found. Set -DSODIUM_ROOT=<dir>.")
endif()

# ---------------------------------------------------------------- sqlite (amalgamation)
add_library(tc_sqlite STATIC third_party/sqlite/sqlite3.c)
target_include_directories(tc_sqlite PUBLIC third_party/sqlite)
target_compile_definitions(tc_sqlite PRIVATE
  SQLITE_THREADSAFE=0 SQLITE_OMIT_LOAD_EXTENSION SQLITE_DEFAULT_MEMSTATUS=0
  SQLITE_DQS=0 SQLITE_SECURE_DELETE)
if(NOT MSVC)
  target_compile_options(tc_sqlite PRIVATE -w)
endif()

# ---------------------------------------------------------------- libtermchat
add_library(termchat STATIC
  core/util.c core/sock.c core/store.c core/proto.c core/tor.c core/api.c)
target_include_directories(termchat PUBLIC include PRIVATE core ${SODIUM_INCLUDE_DIR})
target_link_libraries(termchat PUBLIC tc_sqlite ${SODIUM_LIBRARY})
target_compile_definitions(termchat PUBLIC SODIUM_STATIC)
# compat.c goes straight into every executable (libsodium.a comes later on the link line)
target_sources(termchat INTERFACE ${CMAKE_SOURCE_DIR}/core/compat.c)
if(WIN32)
  target_link_libraries(termchat PUBLIC ws2_32)
endif()
if(NOT MSVC)
  target_compile_options(termchat PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# ---------------------------------------------------------------- terminal UI
add_executable(termchat_ui
  ui/terminal/main.c ui/terminal/term.c ui/terminal/theme.c
  ui/terminal/view.c ui/terminal/commands.c ui/terminal/i18n.c)
set_target_properties(termchat_ui PROPERTIES OUTPUT_NAME termchat)
target_include_directories(termchat_ui PRIVATE ui/terminal)
target_link_libraries(termchat_ui PRIVATE termchat)
if(NOT MSVC)
  target_compile_options(termchat_ui PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
if(WIN32 AND NOT MSVC)
  target_link_options(termchat_ui PRIVATE -static)
endif()
# termchat.exe goes to the project root, next to themes/ and tools/tor/:
# so copying the folder is enough to take it to another computer.
if(WIN32)   # on Linux the binary stays in the build folder (use cmake --install)
  set_target_properties(termchat_ui PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}")
endif()

# ---------------------------------------------------------------- tests
enable_testing()
foreach(t test_store test_proto test_e2e tor_smoke)
  add_executable(${t} tests/${t}.c)
  target_include_directories(${t} PRIVATE core ${SODIUM_INCLUDE_DIR})
  target_link_libraries(${t} PRIVATE termchat)
  if(NOT MSVC)
    target_compile_options(${t} PRIVATE -Wno-unused-function -Wno-missing-field-initializers)
  endif()
  if(WIN32 AND NOT MSVC)
    target_link_options(${t} PRIVATE -static)
  endif()
  if(NOT t STREQUAL "tor_smoke")   # the Tor test needs internet: run it by hand
    add_test(NAME ${t} COMMAND ${t})
  endif()
endforeach()

# ---------------------------------------------------------------- install (Linux)
# cmake --install build --prefix /usr/local  ->  bin/termchat and share/termchat/themes/
if(NOT WIN32)
  include(GNUInstallDirs)
  install(TARGETS termchat_ui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(DIRECTORY themes/ DESTINATION ${CMAKE_INSTALL_DATADIR}/termchat/themes FILES_MATCHING PATTERN "*.ini")
endif()

# ---------------------------------------------------------------- termchatd (Linux/macOS)
# Background core for UIs in another process (e.g. the Lobby). Protocol in docs/DAEMON.md.
if(NOT WIN32)
  add_executable(termchatd daemon/termchatd.c)
  target_include_directories(termchatd PRIVATE core ${SODIUM_INCLUDE_DIR})
  target_link_libraries(termchatd PRIVATE termchat)
  target_compile_options(termchatd PRIVATE -Wall -Wextra -Wno-unused-parameter)
  install(TARGETS termchatd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES daemon/termchatd.service DESTINATION lib/systemd/user)

  add_executable(test_daemon tests/test_daemon.c)
  target_include_directories(test_daemon PRIVATE core)
  target_compile_options(test_daemon PRIVATE -Wno-unused-function)
  add_test(NAME test_daemon COMMAND test_daemon $<TARGET_FILE:termchatd>)
endif()
