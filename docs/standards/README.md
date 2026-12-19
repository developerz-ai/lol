# Standards

> established by the developerz.ai maintainer agent for the maintainers of this repository from what onboarding read and ran in this repo, then owned by
> its maintainers. Correct it in place; setup never overwrites a page that exists.

Rules a coding agent follows here, with the enforcing check.
- Format touched C++ with `clang-format -i <files>` (.clang-format); enforced by the clang-format dry-run in `bin/check` and in .github/workflows/ci.yml.
- Inner loop `bin/test --changed` (or `bin/test -L <module>`), then `bin/check <paths>` (79 = pass). The full `bin/check` (public-tree, format, scripts, asan, tidy, tsan, bench) is CI's only gate, no git hooks.
- Add a failing case to `tests/<module>_test.cpp` before the implementation; ctest in bin/check runs it.
- Keep the module dependency rule in docs/idea/12-architecture.md § Modules (the one source, not copied here); enforced by the dependency check in the scripts stage of `bin/check`.
- No dependency outside `vcpkg.json` (pinned baseline); reviewed in PR.
- No .lol/ directory in a repo, no stdout/stderr logging in REPL mode (docs/decisions/004-claude-dir-is-home.md); reviewed in PR.
- No permission system or approval prompts (docs/decisions/002-yolo-only.md); reviewed in PR.
- No private repo, client, person, host or key in any file; enforced by `bin/check-public-tree` (the public-tree stage of `bin/check`).
