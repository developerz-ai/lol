# LOL_TEST_PART=<k>/<n> in the environment (CI's gcc-14 legs and macOS, .github/workflows/ci.yml):
# keeps of LOL_TEST_SOURCES the k-th of n parts, and sets LOL_TEST_PART_E2E, ON in the last part alone.
# Unset it is 1/1, everything. Why: with no cache GCC compiles lol in 17 minutes, tests/*_test.cpp in
# 26 and tests/e2e in 4; two machines share the tests. A file's part follows from its name alone, so
# a new file or a longer one sends no other to the machine whose ccache does not have it. Of the
# digits of the name's MD5 the one at 19 halves the time best on both: some 510 and 470 s of work with
# GCC, 295 and 295 on macOS (seven runs of 2026-12-29). Another digit moves half of the files to the
# other machine, which then compiles them once.
set(lol_part $ENV{LOL_TEST_PART})
if(NOT lol_part)
  set(lol_part 1/1)
endif()
if(NOT lol_part MATCHES "^([1-9])/([1-9])$" OR CMAKE_MATCH_1 GREATER CMAKE_MATCH_2)
  message(FATAL_ERROR "LOL_TEST_PART=${lol_part}: want <k>/<n>, 1 <= k <= n <= 9")
endif()
set(lol_part_k ${CMAKE_MATCH_1})
set(lol_part_n ${CMAKE_MATCH_2})
set(lol_part_files)
foreach(file IN LISTS LOL_TEST_SOURCES)
  get_filename_component(name ${file} NAME)
  string(MD5 digest ${name})
  string(SUBSTRING ${digest} 19 1 digit)
  math(EXPR k "0x${digit} % ${lol_part_n} + 1")
  # process_setup_test.cpp is no test: it sets every test process up, so it is in every part.
  if(k EQUAL lol_part_k OR name STREQUAL "process_setup_test.cpp")
    list(APPEND lol_part_files ${file})
  endif()
endforeach()
set(LOL_TEST_SOURCES ${lol_part_files})
set(LOL_TEST_PART_E2E OFF)
if(lol_part_k EQUAL lol_part_n)
  set(LOL_TEST_PART_E2E ON)
endif()
