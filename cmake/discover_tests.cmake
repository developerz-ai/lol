# lol_discover_tests(<target> TIMEOUT <s> [TEST_PREFIX <p>]): one ctest entry per Catch2 case, its
# tags as labels, the long cases first. ctest starts the case with the highest COST first, and
# without one a runner starts them in list order, so a long case that comes last runs alone at the
# end. The cost comes from the case's own tag: no list of names to keep. Each call discovers one
# group (its spec is part of the generated file's name), and together they hold every case once.
#
# ctest runs that discovery whenever the binary is newer than its result, so after every link, and
# Catch2's script takes a millisecond a case: 3.5 s for lol_tests. cmake/same_tests.cmake goes first
# and keeps the result while the binary lists the same cases with the same tags.
include(Catch)

function(lol_discover_tests target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "TIMEOUT;TEST_PREFIX" "")
  set(prefix)
  if(arg_TEST_PREFIX)
    set(prefix TEST_PREFIX ${arg_TEST_PREFIX})
  endif()
  set(keep ${CMAKE_CURRENT_BINARY_DIR}/${target}_same_tests.cmake)
  file(GENERATE OUTPUT ${keep} CONTENT "set(exe [==[$<TARGET_FILE:${target}>]==])
set(made_by_catch [==[${CMAKE_CURRENT_BINARY_DIR}/${target}-]==])
include([==[${PROJECT_SOURCE_DIR}/cmake/same_tests.cmake]==])
")
  set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${keep})
  set(macos_path)
  if(APPLE) # what the tests' shell commands take from GNU's tools and macOS does not have
    set(macos_path ENVIRONMENT_MODIFICATION
      PATH=path_list_prepend:${PROJECT_SOURCE_DIR}/tests/support/macos-bin)
  endif()
  foreach(group IN ITEMS "[soak]=1000" "[slow]~[soak]=100" "~[slow]~[soak]=0")
    string(REGEX MATCH "^(.*)=([0-9]+)$" _ "${group}")
    catch_discover_tests(${target} DISCOVERY_MODE PRE_TEST ADD_TAGS_AS_LABELS ${prefix}
      TEST_SPEC "${CMAKE_MATCH_1}"
      PROPERTIES TIMEOUT ${arg_TIMEOUT} COST ${CMAKE_MATCH_2} ${macos_path})
  endforeach()
endfunction()
