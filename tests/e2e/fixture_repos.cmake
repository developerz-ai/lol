# The fixture repos as git repos, made once per build: a test copies one instead of running git to
# make it (tests/e2e/support/fixture_repo.cpp).
#   cmake -DFIXTURES=<tests/e2e/fixtures> -DNAMES=<a|b> -DOUT=<dir> -P fixture_repos.cmake
string(REPLACE "|" ";" names "${NAMES}")
file(REMOVE_RECURSE ${OUT})
foreach(name IN LISTS names)
  file(COPY ${FIXTURES}/${name} DESTINATION ${OUT})
  foreach(args IN ITEMS "init|-q|--template=|-b|main" "add|-A" "commit|-q|-m|fixture")
    string(REPLACE "|" ";" args "${args}")
    # Nothing of the developer's: no config, hook, ignore file or GIT_* variable, so none of the
    # environment but PATH. The identity is the one the tests' own git runs have.
    execute_process(
      COMMAND env -i "PATH=$ENV{PATH}" GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
              "GIT_AUTHOR_NAME=lol e2e" GIT_AUTHOR_EMAIL=e2e@example.com
              "GIT_COMMITTER_NAME=lol e2e" GIT_COMMITTER_EMAIL=e2e@example.com
              git -c maintenance.auto=false ${args}
      WORKING_DIRECTORY ${OUT}/${name}
      COMMAND_ERROR_IS_FATAL ANY)
  endforeach()
endforeach()
file(TOUCH ${OUT}/made)
