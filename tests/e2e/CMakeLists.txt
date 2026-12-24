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
if(LOL_SANITIZE)
  target_compile_options(lol_e2e_tests PRIVATE ${LOL_TEST_OPTIMIZE})
endif()
target_compile_definitions(lol_e2e_tests PRIVATE
  LOL_E2E_BINARY="$<TARGET_FILE:lol>"
  LOL_E2E_FAKE_MCP="$<TARGET_FILE:lol_e2e_fake_mcp>"
  LOL_E2E_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
  LOL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
add_dependencies(lol_e2e_tests lol lol_e2e_fake_mcp)

# The fixture repos, with their commit: made here once, copied by each test.
set(LOL_E2E_REPOS ${CMAKE_CURRENT_BINARY_DIR}/repos)
file(GLOB_RECURSE LOL_E2E_REPO_FILES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/busy/* ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/calc/*)
# The list is an input of its own, written only when it changes: a deletion makes no file newer.
file(GENERATE OUTPUT ${LOL_E2E_REPOS}.list CONTENT "${LOL_E2E_REPO_FILES}")
add_custom_command(OUTPUT ${LOL_E2E_REPOS}/made
  COMMAND ${CMAKE_COMMAND} -DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/fixtures "-DNAMES=busy|calc"
          -DOUT=${LOL_E2E_REPOS} -P ${CMAKE_CURRENT_SOURCE_DIR}/fixture_repos.cmake
  DEPENDS ${LOL_E2E_REPO_FILES} ${LOL_E2E_REPOS}.list
          ${CMAKE_CURRENT_SOURCE_DIR}/fixture_repos.cmake
  COMMENT "Fixture repos of the end-to-end tests" VERBATIM)
add_custom_target(lol_e2e_repos DEPENDS ${LOL_E2E_REPOS}/made)
add_dependencies(lol_e2e_tests lol_e2e_repos)
target_compile_definitions(lol_e2e_tests PRIVATE LOL_E2E_REPOS="${LOL_E2E_REPOS}")

# One test case per replay (replay_test.cpp registers these names), so they run side by side.
file(GLOB LOL_E2E_REPLAYS CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/replays
  ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/replays/*.json)
list(JOIN LOL_E2E_REPLAYS "," LOL_E2E_REPLAYS)
set_source_files_properties(replay_test.cpp PROPERTIES
  COMPILE_DEFINITIONS "LOL_E2E_REPLAYS=\"${LOL_E2E_REPLAYS}\"")

lol_discover_tests(lol_e2e_tests TEST_PREFIX "e2e/" TIMEOUT 300)

# The judge suite's dry run (evals/judge.py): this lol, a scripted judge, no model. An oracle
# judge must pass every case and a contrarian none, so the suite's fixture, scripted agents and
# scoring still work against the binary of this commit. The paid run is the owner's call.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME e2e/evals_judge_dry_run
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/evals/judge.py --dry-run
          --lol $<TARGET_FILE:lol>)
set_tests_properties(e2e/evals_judge_dry_run PROPERTIES LABELS "e2e;slow;evals" TIMEOUT 600
  COST 100)
