---
name: new-module
description: "Use when adding a new module or file under src/lol/<module>/ — layout, dependency rule, test file, fakes; CMake needs no edit."
---

# Add code to a module

1. Find the module in `docs/idea/12-architecture.md` § Modules. Dependency rule: `ui` → `agent` → `tools`/`provider` → `net`/`store`/`config`. Never an upward include. Nothing below `agent` knows about the UI.
2. Files: `src/lol/<module>/<name>.{hpp,cpp}`, namespace `lol::<module>`. Sources are globbed, so CMake needs no edit (re-run configure once to pick up a new file).
3. The public header is light: forward declarations or pimpl rather than Boost includes where possible (build speed).
4. Fallible functions return `std::expected<T, Error>` and are `[[nodiscard]]`. Resources live in owning types with deleted copy.
5. Test: `tests/<module>_test.cpp` (Catch2 v3), failure case first. Shared doubles: `tests/support/<module>_fakes.hpp`. Label slow tests `[slow]`, process/concurrency tests `[concurrency]`.
6. `clang-format -i` and `clang-tidy -p build/debug` on your files, then the verify-change skill.
