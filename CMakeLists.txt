cmake_minimum_required(VERSION 3.28)

project(lol VERSION 0.1.0 DESCRIPTION "the coding agent CLI for busy devs" LANGUAGES CXX)

# M0: no external dependencies yet. M1 adds the vcpkg manifest (vcpkg.json) and the
# stack in docs/idea/12-architecture.md; docs/research/cpp-stack.md has the full CMake for it.

option(LOL_BUILD_TESTS "Build unit tests" ON)
option(LOL_WERROR "Treat warnings as errors (CI)" OFF)
set(LOL_SANITIZE "" CACHE STRING "Sanitizers, e.g. address,undefined or thread")
set(LOL_VERSION_STRING "${PROJECT_VERSION}-dev" CACHE STRING "Version baked into the binary (CI passes the tag)")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++20 modules: skip CMake's module scan (needs clang-scan-deps, slows every build).
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not allowed; use a preset: cmake --preset debug")
endif()

add_library(lol_options INTERFACE)
target_compile_options(lol_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Woverloaded-virtual
  -Wnull-dereference -Wimplicit-fallthrough -fno-omit-frame-pointer
  $<$<CXX_COMPILER_ID:GNU>:-Wduplicated-cond -Wlogical-op -Wuseless-cast>
  $<$<BOOL:${LOL_WERROR}>:-Werror>)
target_compile_definitions(lol_options INTERFACE
  $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
if(LOL_SANITIZE)
  target_compile_options(lol_options INTERFACE -fsanitize=${LOL_SANITIZE} -fno-sanitize-recover=all)
  target_link_options(lol_options INTERFACE -fsanitize=${LOL_SANITIZE})
endif()

configure_file(cmake/version.hpp.in ${CMAKE_BINARY_DIR}/generated/lol/version.hpp @ONLY)

add_library(lol_core STATIC src/lol/cli.cpp)
target_include_directories(lol_core PUBLIC src ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(lol_core PUBLIC lol_options)

add_executable(lol src/main.cpp)
target_link_libraries(lol PRIVATE lol_core)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_options(lol PRIVATE -static-libstdc++ -static-libgcc)
endif()

include(GNUInstallDirs)
install(TARGETS lol RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(LOL_BUILD_TESTS)
  enable_testing()
  add_executable(lol_tests tests/cli_test.cpp)
  target_link_libraries(lol_tests PRIVATE lol_core)
  add_test(NAME cli COMMAND lol_tests)
  add_test(NAME version_flag COMMAND lol -v)
  set_tests_properties(version_flag PROPERTIES PASS_REGULAR_EXPRESSION "^lol ${LOL_VERSION_STRING}")
  add_test(NAME unknown_flag_fails COMMAND lol --nope)
  set_tests_properties(unknown_flag_fails PROPERTIES WILL_FAIL TRUE)
endif()
