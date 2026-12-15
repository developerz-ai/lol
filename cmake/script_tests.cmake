# Tests of the bin/ scripts: every tests/scripts/*_test.sh is one ctest entry, label `scripts`.
# A script test is plain bash against fakes (a fake gh, throwaway git repos); it never touches the
# network or the real $HOME. Exit 77 means a tool it needs is missing: ctest reports it skipped.
file(GLOB LOL_SCRIPT_TESTS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tests/scripts/*_test.sh)
foreach(script IN LISTS LOL_SCRIPT_TESTS)
  get_filename_component(name ${script} NAME_WE)
  add_test(NAME scripts_${name} COMMAND bash ${script})
  set_tests_properties(scripts_${name} PROPERTIES
    LABELS scripts SKIP_RETURN_CODE 77 TIMEOUT 120
    ENVIRONMENT "LOL_SOURCE_DIR=${CMAKE_SOURCE_DIR}")
endforeach()
