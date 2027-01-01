cmake_minimum_required(VERSION 3.28)

include(cmake/macos.cmake) # before project(): the deployment target
include(cmake/vcpkg_installed.cmake) # before project(): the triplets and the packages' tree

# The version is the last release tag's, so a dev build says what it was built after
# (`<tag>-dev`); a release passes its own with -DLOL_VERSION_STRING. 0.0.0 without tags (a shallow
# CI checkout, a source archive). The "version-semver" in vcpkg.json is not read by anything.
execute_process(
  COMMAND git describe --tags --abbrev=0 --match "v[0-9]*.[0-9]*.[0-9]*"
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  OUTPUT_VARIABLE lol_last_tag OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET
  RESULT_VARIABLE lol_describe)
if(lol_describe EQUAL 0 AND lol_last_tag MATCHES "^v(([0-9]+\\.[0-9]+\\.[0-9]+).*)$")
  set(lol_tag_version "${CMAKE_MATCH_1}")
  set(lol_project_version "${CMAKE_MATCH_2}")
else()
  set(lol_tag_version "0.0.0")
  set(lol_project_version "0.0.0")
endif()

project(lol VERSION ${lol_project_version} DESCRIPTION "the coding agent CLI for busy devs" LANGUAGES CXX)

# Sources and tests are globbed: a slice adds src/lol/<module>/*.cpp or tests/<name>_test.cpp and
# never edits this file. Dependencies come only from the vcpkg manifest (vcpkg.json).

# ---- options ----------------------------------------------------------------
option(LOL_BUILD_TESTS "Build unit tests" ON)
option(LOL_WERROR "Treat warnings as errors (CI)" OFF)
option(LOL_USE_MOLD "Link with mold, else lld, when installed (Linux dev builds)" OFF)
option(LOL_SPLIT_DWARF "Debug info in .dwo files beside the objects (Debug)" OFF)
option(LOL_FULLY_STATIC "Fully static binary (musl/Alpine only)" OFF)
option(LOL_FUZZ "libFuzzer targets in tests/fuzz (Clang only); off: each replays its corpus once" OFF)
option(LOL_PCH "Precompile heavy third-party headers (cmake/pch.cmake; measured, off by default)" OFF)
set(LOL_SANITIZE "" CACHE STRING "Sanitizers, e.g. address,undefined or thread")
set(LOL_VERSION_STRING "" CACHE STRING "Version baked into the binary; empty = <last tag>-dev (CI passes the tag)")
if(LOL_VERSION_STRING STREQUAL "")
  # Not cached: a reconfigure after fetching a newer tag picks it up.
  set(LOL_VERSION_STRING "${lol_tag_version}-dev")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++20 modules: skip CMake's module scan (needs clang-scan-deps, slows every build).
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not allowed; use a preset: cmake --preset debug")
endif()

# ---- dependencies (all from the vcpkg manifest) -------------------------------
find_package(Boost 1.92 CONFIG REQUIRED
  COMPONENTS asio beast json regex container describe url)
find_package(OpenSSL REQUIRED)
find_package(SQLiteCpp CONFIG REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)
find_package(md4c CONFIG REQUIRED)
find_package(hwy CONFIG REQUIRED)

# isocline is not in the vcpkg registry: vcpkg-ports/isocline is an overlay port pinned by SHA512.
find_package(isocline CONFIG REQUIRED)

# ---- shared compile settings ----------------------------------------------------
add_library(lol_options INTERFACE)
target_compile_options(lol_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Woverloaded-virtual
  -Wnull-dereference -Wdouble-promotion -Wimplicit-fallthrough -fno-omit-frame-pointer
  $<$<CXX_COMPILER_ID:GNU>:-Wduplicated-cond -Wlogical-op -Wuseless-cast>
  $<$<BOOL:${LOL_WERROR}>:-Werror>)
target_compile_definitions(lol_options INTERFACE
  BOOST_ASIO_NO_DEPRECATED
  BOOST_ASIO_SEPARATE_COMPILATION # Asio/Beast implementation compiled once, in src/boost_impl.cpp
  BOOST_BEAST_SEPARATE_COMPILATION
  BOOST_BEAST_USE_STD_STRING_VIEW
  # libstdc++'s bounds and precondition checks (an empty optional, a span index, front() of an
  # empty vector): on in Debug, and in every sanitizer build below.
  $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)

if(LOL_SANITIZE)
  target_compile_options(lol_options INTERFACE -fsanitize=${LOL_SANITIZE} -fno-sanitize-recover=all)
  target_link_options(lol_options INTERFACE -fsanitize=${LOL_SANITIZE})
  # The sanitizer legs are the gate's only C++ builds: libstdc++'s assertions run there too
  # (canary_assertions_fail proves it).
  target_compile_definitions(lol_options INTERFACE _GLIBCXX_ASSERTIONS)
  # GCC + TSan only: -Wnull-dereference fires in shared_ptr::get inlined from
  # asio::operator==(strand, strand) (a pointer Asio has checked). GCC 16 adds two: -Warray-bounds
  # takes resize(min(size, 3)) for one that grows, and a shared_ptr's object for another type's;
  # -Wdangling-pointer a temporary of a `?:` for one used after its line. The GCC ASan build compiles
  # the same sources at the same -O2 with all three as errors, so lol's own code stays covered.
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND LOL_SANITIZE MATCHES "thread")
    target_compile_options(lol_options INTERFACE
      -Wno-null-dereference -Wno-array-bounds -Wno-dangling-pointer)
    # Ubuntu's GCC fortifies by default, and siglongjmp is then __longjmp_chk, which TSan does not
    # know: after the jump out of the SIGBUS handler (tools/fs.cpp) it takes the thread for one that
    # is still in it, and every allocation for a call that is not allowed there.
    target_compile_options(lol_options INTERFACE -U_FORTIFY_SOURCE)
  endif()
  # ASan's and UBSan's tables of every global and check are full of pointers. In a program that loads
  # anywhere each is written at every start (276 MB of lol_tests), and every fork copies the page
  # tables of what was written: at a fixed address the tests take 191 s instead of 272.
  if(LOL_SANITIZE MATCHES "address" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(lol_options INTERFACE
      $<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-no-pie>)
  endif()
  if(LOL_SANITIZE MATCHES "thread")
    # Once per executable: in an object library too, its symbol would be there twice.
    target_sources(lol_options INTERFACE
      $<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:${CMAKE_SOURCE_DIR}/tests/canary/tsan_suppressions.cpp>)
  endif()
endif()
# GCC only, every build: GCC bug 109224 (still in 14 and 16) inlines Asio's awaitable-frame
# operator new down to aligned_alloc in a coroutine's ramp at -O2, then reports the frame's own
# operator delete as a mismatch. Which coroutine trips it depends on inlining, so no per-file or
# per-function scope holds; this is the one place it is silenced. Clang keeps the warning.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_compile_options(lol_options INTERFACE -Wno-mismatched-new-delete)
endif()
# From 15 on GCC keeps the temporaries of `for (x : f(g()))` until the loop ends (P2718). The oldest
# compiler lol is built with, CI's GCC 14, does not: a loop that needs it reads freed memory there,
# and no test on a newer GCC would say so.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 15)
  target_compile_options(lol_options INTERFACE -fno-range-for-ext-temps)
endif()

# macOS: LLVM's own libc++, linked in. Apple's has no std::jthread, and what it has depends on the
# macOS the user runs. `lol` then needs nothing but the system's libSystem and
# libiconv, which is part of the libc elsewhere (otool -L).
if(APPLE)
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "lol on macOS is built with Homebrew's LLVM, not ${CMAKE_CXX_COMPILER_ID}: "
                        "brew install llvm, then CC=$(brew --prefix llvm)/bin/clang CXX=$(brew --prefix llvm)/bin/clang++")
  endif()
  get_filename_component(lol_llvm ${CMAKE_CXX_COMPILER} REALPATH)
  get_filename_component(lol_llvm ${lol_llvm}/../.. ABSOLUTE)
  find_library(LOL_LIBCXX libc++.a PATHS ${lol_llvm}/lib/c++ NO_DEFAULT_PATH REQUIRED)
  find_library(LOL_LIBCXXABI libc++abi.a PATHS ${lol_llvm}/lib/c++ NO_DEFAULT_PATH REQUIRED)
  # No symbol is exported: a system library's own `operator new` would else be ours, which it calls
  # before our libc++ has set itself up (that aborts), and the two would share their weak symbols.
  target_link_options(lol_options INTERFACE -nostdlib++ -Wl,-no_exported_symbols)
  target_link_libraries(lol_options INTERFACE ${LOL_LIBCXX} ${LOL_LIBCXXABI} iconv)
  # POSIX's names for the times in `struct stat`, which Apple calls otherwise.
  target_compile_definitions(lol_options INTERFACE
    st_atim=st_atimespec st_mtim=st_mtimespec st_ctim=st_ctimespec
    _LIBCPP_DISABLE_AVAILABILITY) # it is linked in: what the user's macOS has does not matter
  target_compile_options(lol_options INTERFACE -Wno-c2y-extensions) # Catch2's __COUNTER__
endif()

include(cmake/speed.cmake) # ccache across worktrees, mold or lld, split DWARF

if(CMAKE_BUILD_TYPE STREQUAL "Release")
  target_compile_options(lol_options INTERFACE -ffunction-sections -fdata-sections)
endif()

# ---- generated sources ------------------------------------------------------------
configure_file(cmake/version.hpp.in ${CMAKE_BINARY_DIR}/generated/lol/version.hpp @ONLY)
include(cmake/embed.cmake)
lol_embed(lol_embedded_sources
  ROOT ${CMAKE_SOURCE_DIR}
  RECURSE prompts/*.md
  GLOBS skills/*/SKILL.md
  OUTPUT_DIR ${CMAKE_BINARY_DIR}/generated/lol)

# ---- core library (everything testable lives here) ----------------------------------
file(GLOB_RECURSE LOL_CORE_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/lol/*.cpp)

# The byte-crunching code bench/kernels.cpp times and what that code calls: an object library that
# lol_core and the bench share, so a release bench compiles these files and not all of lol_core.
# Whole modules where the dependency rule (docs/idea/12-architecture.md § Modules) keeps them this
# low, so a file added or split there needs no edit; single files of the bigger ones.
# `undefined symbol` when lol_bench_kernels links: add the file that defines it.
file(GLOB LOL_KERNEL_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_SOURCE_DIR}/src/lol/simd/*.cpp ${CMAKE_SOURCE_DIR}/src/lol/proc/*.cpp
  ${CMAKE_SOURCE_DIR}/src/lol/os/*.cpp
  ${CMAKE_SOURCE_DIR}/src/lol/config/*.cpp ${CMAKE_SOURCE_DIR}/src/lol/guards/*.cpp)
foreach(name IN ITEMS net/sse tools/fs tools/output tools/state tools/walk tools/workers ui/style
        ui/text)
  list(APPEND LOL_KERNEL_SOURCES ${CMAKE_SOURCE_DIR}/src/lol/${name}.cpp)
endforeach()
list(REMOVE_ITEM LOL_CORE_SOURCES ${LOL_KERNEL_SOURCES})
add_library(lol_kernels OBJECT src/boost_impl.cpp ${LOL_KERNEL_SOURCES})
target_include_directories(lol_kernels PUBLIC src ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(lol_kernels
  PUBLIC lol_options
         Boost::asio Boost::beast Boost::json Boost::regex
         Boost::container Boost::describe Boost::url
         OpenSSL::SSL OpenSSL::Crypto
         SQLiteCpp tomlplusplus::tomlplusplus md4c::md4c hwy::hwy
         isocline::isocline)

add_library(lol_core STATIC ${LOL_CORE_SOURCES} ${lol_embedded_sources})
target_link_libraries(lol_core PUBLIC lol_kernels) # its objects go into the archive, its usage to all
# What waits for a person, the disk, a server or gh is compiled for size in a release: 1.84 MiB less,
# for 0.8 % more instructions in a run of one answer. The rest keeps -O2: a turn, a streamed chunk, the
# screen and what reads files of any size run there. GCC only: with Clang (macOS) it is not measured.
set(LOL_COLD "/src/lol/(cli\\.cpp|app/|store/|update/|tools/(forge|mcp)/)")
if(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(LOL_COLD_SOURCES ${LOL_CORE_SOURCES})
  list(FILTER LOL_COLD_SOURCES INCLUDE REGEX "${LOL_COLD}")
  set_source_files_properties(${LOL_COLD_SOURCES} PROPERTIES COMPILE_OPTIONS -Os)
endif()
# The generated headers with no compile (bin/check's tidy stage builds embedded.hpp alone). Ninja
# makes a custom command wait for what every target that uses it depends on: with lol_core as the
# only one, that is each lol_kernels object.
add_custom_target(lol_embedded DEPENDS ${lol_embedded_sources})

# ---- executable ---------------------------------------------------------------------
add_executable(lol src/main.cpp)
target_link_libraries(lol PRIVATE lol_core)
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
  target_sources(lol PRIVATE src/aes_gcm.cpp) # leaves OpenSSL's AVX-512 AES-GCM out, 0.66 MiB
endif()
if(LOL_FULLY_STATIC)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "LOL_FULLY_STATIC is Linux/musl only")
  endif()
  # A static PIE carries ~1 MB of relative relocations; RELR packs them (musl >= 1.2.4 applies it).
  target_link_options(lol PRIVATE -static -Wl,-z,pack-relative-relocs)
  # musl gives a thread 128 KiB of stack, too little for a page of deeply nested HTML; it takes this
  # size (8 MiB at most, glibc's default) as the default of every thread. Mapped, not touched: no RSS.
  target_link_options(lol PRIVATE -Wl,-z,stack-size=8388608)
  # Alpine's crtbeginS.o registers .eh_frame with the unwinder at start: a walk over all of it before
  # main(), and a sort of it at the first throw, 16 M instructions. The unwinder needs neither, it
  # finds the linker's sorted table (PT_GNU_EH_FRAME) by itself. The calls are weak: wrapped and with
  # no definition of the wrapper, they are null and crtbeginS.o skips them. GNU ld only, lld refuses.
  target_link_options(lol PRIVATE
    -Wl,--wrap=__register_frame_info -Wl,--wrap=__deregister_frame_info)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_options(lol PRIVATE -static-libstdc++ -static-libgcc)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Release")
  if(APPLE)
    target_link_options(lol PRIVATE -Wl,-dead_strip)
  else()
    target_link_options(lol PRIVATE -Wl,--gc-sections -Wl,-O1 -Wl,--as-needed)
  endif()
endif()
if(LOL_COLD_SOURCES)
  # The -O2 objects come first on the link line, before the archive that has them all: of a template's
  # copies (std::string::push_back) the linker keeps the first, and GCC inlines no -Os copy into -O2
  # code. With app's copies first, one answer took 6 % more instructions and six subagents 7 %, not 1 %.
  target_link_libraries(lol PRIVATE
    $<FILTER:$<TARGET_OBJECTS:lol_kernels>$<SEMICOLON>$<TARGET_OBJECTS:lol_core>,EXCLUDE,${LOL_COLD}>)
endif()

# Kernel throughput bench (bench/kernels.cpp): run by bench/run.sh and CI (release); built in every
# preset so its own self-test runs under the sanitizers too.
add_executable(lol_bench_kernels bench/kernels.cpp)
target_link_libraries(lol_bench_kernels PRIVATE lol_kernels)

# Here only for its compile database entry, so clang-tidy checks it: no build makes this target.
# bench/lib.sh compiles the harness on its own, in seconds and without vcpkg.
add_executable(lol_bench_harness EXCLUDE_FROM_ALL bench/harness.cpp)

include(GNUInstallDirs)
install(TARGETS lol RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# ---- tests --------------------------------------------------------------------------
# Every tests/*_test.cpp goes into one Catch2 binary; each TEST_CASE is its own ctest entry.
# Catch2 tags become ctest labels: tag a test [slow] or [e2e] and the inner loop skips it with
# `ctest -LE "slow|e2e"`; the slow ones start first (cmake/discover_tests.cmake).
if(LOL_BUILD_TESTS)
  enable_testing()
  if(APPLE)
    set_property(SOURCE src/lol/os/process_macos.cpp APPEND PROPERTY
      COMPILE_DEFINITIONS LOL_TEST_THREAD_FAULT)
  endif()
  find_package(Catch2 3 CONFIG REQUIRED)
  include(cmake/discover_tests.cmake)
  file(GLOB LOL_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tests/*_test.cpp)
  include(cmake/test_part.cmake) # some of CI's legs and TSan build a part of them
  add_executable(lol_tests ${LOL_TEST_SOURCES})
  target_include_directories(lol_tests PRIVATE tests)
  target_link_libraries(lol_tests PRIVATE lol_core Catch2::Catch2WithMain)
  target_compile_definitions(lol_tests PRIVATE LOL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  if(LOL_SANITIZE)
    # Clang compiles a test file 2.5 times as fast at -O0 (guards_test.cpp: 21 s instead of 54), and
    # the tests run no slower. GCC twice as fast at -Og (43 s to 22): at -O0 it compiles no faster
    # than that and the tests ran 258 s instead of 182. lol's own code keeps -O2 with both.
    set(LOL_TEST_OPTIMIZE $<$<CXX_COMPILER_ID:Clang>:-O0>$<$<CXX_COMPILER_ID:GNU>:-Og>)
    target_compile_options(lol_tests PRIVATE ${LOL_TEST_OPTIMIZE})
  endif()
  lol_discover_tests(lol_tests TIMEOUT 120)

  include(cmake/fuzz.cmake) # tests/fuzz: each target's seed corpus replayed, label fuzz

  # bin/fuzz-guards builds it: what the guard on the user's work says to a command.
  add_executable(lol_guard_probe EXCLUDE_FROM_ALL tests/probe/guards.cpp)
  target_link_libraries(lol_guard_probe PRIVATE lol_core)

  # embed.cmake refuses a file that would break out of its raw string literal.
  add_test(NAME embed_rejects_delimiter
    COMMAND ${CMAKE_COMMAND} -DLOL_EMBED_ROOT=${CMAKE_SOURCE_DIR}/tests/fixtures/embed
            -DLOL_EMBED_FILES=delimiter.md -DLOL_EMBED_OUT=${CMAKE_BINARY_DIR}/embed_reject
            -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake)
  set_tests_properties(embed_rejects_delimiter PROPERTIES
    PASS_REGULAR_EXPRESSION "contains the raw-string delimiter" LABELS embed)

  # Canaries: each sanitizer must report a planted bug, so a silently disabled sanitizer is red.
  if(LOL_SANITIZE MATCHES "address")
    add_executable(lol_canary_leak tests/canary/leak.cpp)
    target_link_libraries(lol_canary_leak PRIVATE lol_options)
    add_test(NAME canary_leak_fails COMMAND lol_canary_leak)
    set_tests_properties(canary_leak_fails PROPERTIES LABELS canary
      ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1:abort_on_error=0"
      PASS_REGULAR_EXPRESSION "LeakSanitizer: detected memory leaks")
    add_executable(lol_canary_overflow tests/canary/overflow.cpp)
    target_link_libraries(lol_canary_overflow PRIVATE lol_options)
    add_test(NAME canary_overflow_fails COMMAND lol_canary_overflow)
    set_tests_properties(canary_overflow_fails PROPERTIES LABELS canary
      ENVIRONMENT "ASAN_OPTIONS=abort_on_error=0"
      PASS_REGULAR_EXPRESSION "AddressSanitizer: heap-buffer-overflow")
  endif()
  if(LOL_SANITIZE MATCHES "address")
    # GCC's compile-time mismatch check is off (bug 109224): ASan still catches one at runtime.
    add_executable(lol_canary_mismatch tests/canary/mismatch.cpp)
    target_link_libraries(lol_canary_mismatch PRIVATE lol_options)
    target_compile_options(lol_canary_mismatch PRIVATE
      $<$<CXX_COMPILER_ID:Clang>:-Wno-mismatched-new-delete>) # planted on purpose
    add_test(NAME canary_mismatch_fails COMMAND lol_canary_mismatch)
    set_tests_properties(canary_mismatch_fails PROPERTIES LABELS canary
      ENVIRONMENT "ASAN_OPTIONS=alloc_dealloc_mismatch=1:abort_on_error=0"
      PASS_REGULAR_EXPRESSION "alloc-dealloc-mismatch")
  endif()
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # ...and Clang refuses one at compile time with lol's own flags.
    add_executable(lol_canary_mismatch_static EXCLUDE_FROM_ALL tests/canary/mismatch_static.cpp)
    target_link_libraries(lol_canary_mismatch_static PRIVATE lol_options)
    target_compile_options(lol_canary_mismatch_static PRIVATE -Werror) # also with LOL_WERROR=OFF
    add_test(NAME canary_mismatch_refused_by_clang
      COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target lol_canary_mismatch_static)
    set_tests_properties(canary_mismatch_refused_by_clang PROPERTIES LABELS canary
      PASS_REGULAR_EXPRESSION "error: .*Wmismatched-new-delete")
  endif()
  if(LOL_SANITIZE)
    # The sanitizer legs are the gate's only C++ builds: libstdc++'s assertions must be on there.
    add_executable(lol_canary_assertions tests/canary/assertions.cpp)
    target_link_libraries(lol_canary_assertions PRIVATE lol_options)
    add_test(NAME canary_assertions_fail COMMAND lol_canary_assertions)
    set_tests_properties(canary_assertions_fail PROPERTIES LABELS canary
      PASS_REGULAR_EXPRESSION "Assertion '.*' failed")
  endif()
  if(LOL_SANITIZE MATCHES "undefined")
    add_executable(lol_canary_ub tests/canary/ub.cpp)
    target_link_libraries(lol_canary_ub PRIVATE lol_options)
    add_test(NAME canary_ub_fails COMMAND lol_canary_ub)
    set_tests_properties(canary_ub_fails PROPERTIES LABELS canary
      ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:abort_on_error=0"
      PASS_REGULAR_EXPRESSION "runtime error: signed integer overflow")
  endif()
  if(LOL_SANITIZE MATCHES "thread")
    find_package(Threads REQUIRED)
    add_executable(lol_canary_race tests/canary/race.cpp)
    target_link_libraries(lol_canary_race PRIVATE lol_options Threads::Threads)
    add_test(NAME canary_race_fails COMMAND lol_canary_race)
    set_tests_properties(canary_race_fails PROPERTIES LABELS "canary;concurrency"
      ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:abort_on_error=0"
      PASS_REGULAR_EXPRESSION "ThreadSanitizer: data race")
  endif()

  # The kernel bench's --summary: appended whole, or exit 1 with the reason (bench/kernels_selftest).
  add_test(NAME bench_kernels_summary
    COMMAND ${CMAKE_SOURCE_DIR}/bench/kernels_selftest $<TARGET_FILE:lol_bench_kernels>
            ${CMAKE_SOURCE_DIR}/bench/kernels.json ${CMAKE_BINARY_DIR}/tmp)
  # Slow: 20 s in a debug build, where every kernel runs unoptimised.
  set_tests_properties(bench_kernels_summary PROPERTIES LABELS "bench;slow" COST 100)

  # The binary itself, end to end.
  add_test(NAME version_flag COMMAND lol -v)
  set_tests_properties(version_flag PROPERTIES PASS_REGULAR_EXPRESSION "^lol ${LOL_VERSION_STRING}")
  add_test(NAME unknown_flag_fails COMMAND lol --nope)
  set_tests_properties(unknown_flag_fails PROPERTIES WILL_FAIL TRUE)

  # The real binary against a recorded provider, fixture repos in temp dirs: label e2e.
  if(LOL_TEST_PART_E2E)
    add_subdirectory(tests/e2e)
  endif()
endif()

# ---- precompiled headers (cmake/pch.cmake) -----------------------------------------------
include(cmake/pch.cmake)
