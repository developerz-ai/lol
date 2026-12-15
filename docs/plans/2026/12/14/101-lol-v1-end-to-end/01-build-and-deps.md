# 01 — Build and deps

> Part of [overview.md](overview.md). Depends on: none.

## Files to change
- `vcpkg.json` — already drafted; add `zlib` only if update ships `.tar.gz` (it won't: research § 7 item 7, ship `.gz`).
- `CMakeLists.txt` — replace M0 file with research `cpp-stack.md` § 9 `CMakeLists.txt`; keep M0's tests; add `cmake/embed.cmake` (contracts § 10); `lol_core` source list grows per slice via `file(GLOB_RECURSE CONFIGURE_DEPENDS src/lol/*.cpp)` so later slices never edit this file.
- `CMakePresets.json` — research § 9 presets minus `dist-macos` (debug/mold, release/LTO, asan, tsan, dist-linux); toolchain from `$env{VCPKG_ROOT}`.
- `cmake/embed.cmake` (new) — generate `build/generated/lol/embedded.{hpp,cpp}` from `prompts/**/*.md` + `skills/*/SKILL.md`.
- `src/boost_impl.cpp` (new) — the 3 Boost src includes (research § 9).
- `vcpkg-ports/isocline/` — overlay port pinned by commit + SHA512, registered in `vcpkg-configuration.json` (no library source in git).
- `bin/setup` — bootstrap vcpkg (`git clone --filter=blob:none` + `bootstrap-vcpkg.sh -disableMetrics`) into `${VCPKG_ROOT:-$HOME/.cache/lol-vcpkg}`; check cmake ≥ 3.28, ninja, a compiler (GCC 14+/Clang 19+).
- `bin/check` — format → configure asan → build → ctest → `run-clang-tidy -p build/asan src` (changed files on PRs, all on main) → tsan build + `ctest -L concurrency`.
- `.github/workflows/ci.yml` — add vcpkg binary cache (`VCPKG_BINARY_SOURCES=clear;x-gha,readwrite`), keep ccache, path filter. Linux only.
- `.clang-tidy` — keep; fix findings rather than disabling checks.

## Steps
1. Bootstrap vcpkg locally via `bin/setup`; configure the `debug` preset; confirm every `find_package` resolves (research § 10 notes the Boost per-library fallback).
2. Add `embed.cmake` + a test that `lol::embedded::get("prompts/system.md")` is non-empty and every `{{placeholder}}` in embedded files is in the allowed set.
3. Port tests to Catch2 (`tests/cli_test.cpp` → Catch2 cases; keep the 3 ctest CLI tests).
4. CI green on Linux GCC 14 and Clang 19.

## Tests
`ctest --preset debug -R embed`, `bin/check`.

## Done when
`heavy bin/check` green locally and in CI with all deps linked; `lol -v` still prints the version; warm CI < 5 min.
