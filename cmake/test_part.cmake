# LOL_TEST_PART=<k>/<n> in the environment (CI's gcc-14 and clang-19 legs and macOS,
# .github/workflows/ci.yml): keeps of LOL_TEST_SOURCES the k-th of n parts, and sets
# LOL_TEST_PART_E2E, ON in the last part alone. Unset it is 1/1, everything. Why: the unit tests are
# the longest step of a run, and with no cache GCC takes some 20 minutes to compile them: two machines
# share them. A file's part follows from its name alone, so a new file or a longer one sends no other
# to the machine whose ccache does not have it. Of the digits of the name's MD5 the last one halves
# the tests' time best, by what each case took in runs of 2026-12-28 and 29: 356 and 348 s of work on
# macOS (four runs in CI), 50.5 and 49.5 % with GCC's ASan (three local ones). The one at 19, picked
# when it halved them too, had come to 305 and 399 s on macOS. Another digit moves half of the files to
# the other machine, which then compiles them once. Two parts more are macOS's at night: `unit`, every
# file without the end-to-end suite, and `e2e`, that suite without a file.
set(lol_part $ENV{LOL_TEST_PART})
if(NOT lol_part)
  set(lol_part 1/1)
endif()
set(lol_part_files)
set(LOL_TEST_PART_E2E ON)
if(lol_part STREQUAL "unit")
  set(lol_part 1/1)
  set(LOL_TEST_PART_E2E OFF)
elseif(lol_part STREQUAL "e2e")
  set(lol_part 0/1)
elseif(NOT lol_part MATCHES "^([1-9])/([1-9])$" OR CMAKE_MATCH_1 GREATER CMAKE_MATCH_2)
  message(FATAL_ERROR "LOL_TEST_PART=${lol_part}: want <k>/<n>, 1 <= k <= n <= 9, unit or e2e")
elseif(CMAKE_MATCH_1 LESS CMAKE_MATCH_2)
  set(LOL_TEST_PART_E2E OFF)
endif()
string(REGEX MATCH "^(.)/(.)$" _ ${lol_part})
set(lol_part_k ${CMAKE_MATCH_1})
set(lol_part_n ${CMAKE_MATCH_2})
foreach(file IN LISTS LOL_TEST_SOURCES)
  get_filename_component(name ${file} NAME)
  string(MD5 digest ${name})
  string(SUBSTRING ${digest} 31 1 digit)
  math(EXPR k "0x${digit} % ${lol_part_n} + 1")
  # process_setup_test.cpp is no test: it sets every test process up, so it is in every part.
  if(k EQUAL lol_part_k OR name STREQUAL "process_setup_test.cpp")
    list(APPEND lol_part_files ${file})
  endif()
endforeach()
set(LOL_TEST_SOURCES ${lol_part_files})

# TSan runs the cases tagged [concurrency] or [e2e] alone (TSAN_LABELS in scripts/check.ts), so its
# build takes only the files that hold one, a quarter of them: the others took up to 276 s of its CI
# leg, and not one of their cases ran. The tag in the file decides, not a list, and a file that was
# edited is read again before the next build. scripts/ci-parity.test.ts holds that the tags are the
# stage's and that none is in a header, where nobody would look for it here.
if(LOL_SANITIZE MATCHES "thread")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${LOL_TEST_SOURCES})
  foreach(file IN LISTS LOL_TEST_SOURCES)
    file(READ ${file} text)
    if(NOT text MATCHES "\\[(concurrency|e2e)\\]" AND NOT file MATCHES "/process_setup_test\\.cpp$")
      list(REMOVE_ITEM LOL_TEST_SOURCES ${file})
    endif()
  endforeach()
endif()
