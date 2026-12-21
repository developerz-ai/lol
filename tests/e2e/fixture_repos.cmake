# The fixture repos as git repos, made once per build: a test copies one instead of running git to
# make it (tests/e2e/support/fixture_repo.cpp).
#   cmake -DFIXTURES=<tests/e2e/fixtures> -DNAMES=<a|b> -DOUT=<dir> -P fixture_repos.cmake
string(REPLACE "|" ";" names "${NAMES}")
file(REMOVE_RECURSE ${OUT})
foreach(name IN LISTS names)
  file(COPY ${FIXTURES}/${name} DESTINATION ${OUT})
  foreach(args IN ITEMS "init|-q|-b|main" "add|-A" "commit|-q|-m|fixture")
    string(REPLACE "|" ";" args "${args}")
    # Nothing of the developer's git config, and the identity the tests' own git runs have.
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E env --unset=GIT_DIR --unset=GIT_WORK_TREE --unset=GIT_INDEX_FILE
              GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
              "GIT_AUTHOR_NAME=lol e2e" GIT_AUTHOR_EMAIL=e2e@example.com
              "GIT_COMMITTER_NAME=lol e2e" GIT_COMMITTER_EMAIL=e2e@example.com
              git -c maintenance.auto=false ${args}
      WORKING_DIRECTORY ${OUT}/${name}
      COMMAND_ERROR_IS_FATAL ANY)
  endforeach()
  file(GLOB samples ${OUT}/${name}/.git/hooks/*.sample)
  file(REMOVE ${samples}) # nothing reads them, and every test would copy them
endforeach()
file(TOUCH ${OUT}/made)
