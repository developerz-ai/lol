---
name: new-module
description: "Use when adding a new module or file under src/lol/<module>/ — layout, dependency rule, test file, fakes; CMake needs no edit."
---

# Add code to a module

1. Find the module in `docs/idea/12-architecture.md` § Modules and obey its dependency rule there (the one source; the scripts stage of `bin/check` enforces it). A new module gets its place in that rule in the same PR.
2. Files: `src/lol/<module>/<name>.{hpp,cpp}`, namespace `lol::<module>`. Sources are globbed: CMake needs no edit (re-run configure once to pick up a new file).
3. The public header is light: forward declarations or pimpl rather than Boost includes where possible (build speed).
4. Fallible functions return `std::expected<T, Error>` and are `[[nodiscard]]`. Resources live in owning types with deleted copy.
5. Test: `tests/<module>_test.cpp` (Catch2 v3), failure case first, every case tagged `[<module>]` plus `[slow]`, `[e2e]`, `[concurrency]` or `[slow][nightly]` (the long form of a random walk) where it applies (the tags are ctest labels). Shared doubles: `tests/support/<module>_fakes.hpp`.
6. `bin/test -L <module>`, then the verify-change skill.
