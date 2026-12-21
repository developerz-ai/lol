# Fuzz targets (tests/fuzz/*.cpp, each an LLVMFuzzerTestOneInput). Every build replays each
# target's seed corpus (tests/fuzz/corpus/<name>/) once as a ctest entry labelled fuzz, through
# tests/fuzz/replay_main.cpp; with LOL_FUZZ=ON (Clang only) they are libFuzzer binaries instead,
# and the nightly fuzzes: lol_fuzz_<name> -max_total_time=300 tests/fuzz/corpus/<name>.
if(LOL_FUZZ AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "LOL_FUZZ needs Clang (libFuzzer): configure with CXX=clang++-19")
endif()
# libFuzzer steers by coverage: the code under test (lol_core, through lol_options) is instrumented
# too, not only the target's own file.
if(LOL_FUZZ)
  target_compile_options(lol_options INTERFACE -fsanitize=fuzzer-no-link)
endif()
file(GLOB LOL_FUZZ_TARGETS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tests/fuzz/*.cpp)
list(REMOVE_ITEM LOL_FUZZ_TARGETS ${CMAKE_SOURCE_DIR}/tests/fuzz/replay_main.cpp)
foreach(src IN LISTS LOL_FUZZ_TARGETS)
  get_filename_component(name ${src} NAME_WE)
  if(LOL_FUZZ)
    add_executable(lol_fuzz_${name} ${src})
    target_compile_options(lol_fuzz_${name} PRIVATE -fsanitize=fuzzer)
    target_link_options(lol_fuzz_${name} PRIVATE -fsanitize=fuzzer)
    set(lol_replay_args -runs=0) # replay the corpus, no fuzzing
  else()
    add_executable(lol_fuzz_${name} ${src} ${CMAKE_SOURCE_DIR}/tests/fuzz/replay_main.cpp)
    set(lol_replay_args)
  endif()
  target_include_directories(lol_fuzz_${name} PRIVATE ${CMAKE_SOURCE_DIR}/tests)
  target_link_libraries(lol_fuzz_${name} PRIVATE lol_core)
  add_test(NAME fuzz_corpus_${name}
    COMMAND lol_fuzz_${name} ${lol_replay_args} ${CMAKE_SOURCE_DIR}/tests/fuzz/corpus/${name})
  set_tests_properties(fuzz_corpus_${name} PROPERTIES LABELS fuzz TIMEOUT 120)
endforeach()
