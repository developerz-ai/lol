# Standards

> established by the developerz.ai maintainer agent for the maintainers of this repository from what onboarding read and ran in this repo, then owned by
> its maintainers. Correct it in place; setup never overwrites a page that exists.

Rules a coding agent follows here, with the enforcing check.
- Format touched C++ with `clang-format -i <files>` (.clang-format); enforced by the clang-format dry-run in `bin/check` and in .github/workflows/ci.yml.
- Build and test with `bin/check` (ASan+UBSan -Werror plus ctest); that exact command is CI's only gate, no git hooks. A single test: `bin/test -R cli` (configures and builds the debug preset first, then runs ctest).
- Add a failing case to `tests/<module>_test.cpp` before the implementation; ctest in bin/check runs it.
- Keep the module dependency rule `ui` -> `agent` -> `tools`/`provider` -> `net`/`store`/`config` (docs/idea/12-architecture.md); reviewed in PR, no automatic check yet.
- No dependency outside `vcpkg.json` (pinned baseline); reviewed in PR.
- No .lol/ directory in a repo, no stdout/stderr logging in REPL mode (docs/decisions/004-claude-dir-is-home.md); reviewed in PR.
- No permission system or approval prompts (docs/decisions/002-yolo-only.md); reviewed in PR.
- No private repo, client, person, host or key in any file; reviewed in PR.
