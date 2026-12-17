# End-to-end tests: the real `lol` binary against a recorded provider on 127.0.0.1, fixture
# repos in temp dirs. Every test is tagged [e2e] (ctest label e2e); skip them in the inner loop
# with `ctest -LE "slow|e2e"`.

add_executable(lol_e2e_fake_mcp fake_mcp_server.cpp)
target_link_libraries(lol_e2e_fake_mcp PRIVATE lol_options)

file(GLOB LOL_E2E_SUPPORT CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/support/*.cpp)
file(GLOB LOL_E2E_TESTS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp)
add_executable(lol_e2e_tests ${LOL_E2E_SUPPORT} ${LOL_E2E_TESTS})
target_include_directories(lol_e2e_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# lol_options for warnings and sanitizers; Boost.JSON (header use only, implementation from
# lol_core) to read the --json stream.
target_link_libraries(lol_e2e_tests PRIVATE lol_core Catch2::Catch2WithMain util)
target_compile_definitions(lol_e2e_tests PRIVATE
  LOL_E2E_BINARY="$<TARGET_FILE:lol>"
  LOL_E2E_FAKE_MCP="$<TARGET_FILE:lol_e2e_fake_mcp>"
  LOL_E2E_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_dependencies(lol_e2e_tests lol lol_e2e_fake_mcp)
catch_discover_tests(lol_e2e_tests DISCOVERY_MODE PRE_TEST ADD_TAGS_AS_LABELS
  TEST_PREFIX "e2e/" PROPERTIES TIMEOUT 300)

# The judge suite's dry run (evals/judge.py): this lol, a scripted judge, no model. An oracle
# judge must pass every case and a contrarian none, so the suite's fixture, scripted agents and
# scoring still work against the binary of this commit. The paid run is the owner's call.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME e2e/evals_judge_dry_run
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/evals/judge.py --dry-run
          --lol $<TARGET_FILE:lol>)
set_tests_properties(e2e/evals_judge_dry_run PROPERTIES LABELS "e2e;slow;evals" TIMEOUT 600)
