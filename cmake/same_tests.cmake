# Read by ctest before Catch2's discovery scripts (cmake/discover_tests.cmake). When `exe` was linked
# again but lists the cases and tags it listed before, the files Catch2 made from that list
# (`made_by_catch`*_tests.cmake) are as good as new: touched, they are not made again.
set(listed ${made_by_catch}listed.sha256)
if(NOT EXISTS "${exe}" OR (EXISTS "${listed}" AND NOT "${exe}" IS_NEWER_THAN "${listed}"))
  return()
endif()
execute_process( # the seed is in the output
  COMMAND "${exe}" --list-tests --reporter json::verbosity=normal --order lex --rng-seed 1
  OUTPUT_VARIABLE now RESULT_VARIABLE result ERROR_QUIET)
if(NOT result EQUAL 0)
  return() # Catch2's script runs it too, and says why it is red
endif()
string(REGEX REPLACE "\"line\" *: *[0-9]+" "" now "${now}") # an edit above a case moves it
string(SHA256 now "${now}")
set(before)
if(EXISTS "${listed}")
  file(READ "${listed}" before)
endif()
if(now STREQUAL before)
  file(GLOB made "${made_by_catch}*_tests.cmake")
  foreach(file IN LISTS made)
    # Not one older than the script that makes it: a configure changed its timeout or cost.
    string(REGEX REPLACE "_tests.cmake$" "_include.cmake" maker "${file}")
    if(NOT "${maker}" IS_NEWER_THAN "${file}")
      file(TOUCH "${file}")
    endif()
  endforeach()
endif()
file(WRITE "${listed}" "${now}")
