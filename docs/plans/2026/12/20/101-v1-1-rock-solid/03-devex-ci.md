# 03 — PR 3: compiler, scripts, CI

> Part of [overview.md](overview.md). Depends on: 01. Runs beside 02 (no shared file), in its own worktree. 4 seats.

**Aim:** the loop is fast enough that nobody skips it, and red always means something. [findings/devex-ci.md](findings/devex-ci.md) has the rows and the measured levers.

**Strategy**
- Measure, pull the biggest lever, measure again. A lever that buys under 10 s is not worth its upkeep.
- Cut work before adding machines: fewer headers parsed, nothing built twice, nothing slept through.
- A gate that can pass without testing is worse than a slow one: correctness rows before speed rows.
- Owner's steps (repo settings) are asked for once, at the start, and block nothing.
- **One answer to "what can this change break", for laptop and CI:** the module behind `bin/test --changed` decides CI's legs too (CI24-CI28, first thing to land: every later PR gains). It fails closed; the nightly runs all.
- A script that refuses names the one command that fixes it.

| Seat | Owns |
|---|---|
| build | `CMakeLists.txt`, `CMakePresets.json`, `cmake/**`, `vcpkg*.json`, `vcpkg-configuration.json` (not the isocline port) |
| scripts | `bin/**`, `scripts/**` |
| ci | `.github/**`, `ci/**`, `.dz/**` |
| bench | `bench/**`, `site/**`, `.claude/{agents,skills}/**` |

Slow and flaky tests belong to 02's seats; the list is in [findings/tests.md](findings/tests.md).

**Gate:** `heavy bin/check`; three CI runs in a row for each number.
**Done when:** a Markdown-only PR is green in under 1 min with no build; a scripts-only PR builds no C++; `bin/ci --list` says the same legs CI runs · the numbers in [findings/devex-ci.md](findings/devex-ci.md) are met or stand in § Limits · issue #127 is closed · memory budgets run on PRs · every script has been run with no network, a dirty tree, the wrong compiler, from a subdirectory and on Ctrl-C.
