# lol

The coding agent CLI for busy devs: one C++23 binary, any OpenAI/Anthropic-compatible provider, five commands (`/planx`, `/feature`, `/init`, `/resume`, `/model`), yolo only, never asks.

**Status `As of 2026-12-15`:** design done (`docs/idea/`); M1 build stack and the Pages site are on main; the store, net, ui and update modules and the v1 prompts are merged, with config, provider, tools and agent in review (`docs/plans/2026/12/14/101-lol-v1-end-to-end/status.yml`). The binary still only does `lol -v`, `lol -h` and arg parsing until the app slice wires the modules; everything else prints "not built yet". Never describe unbuilt behaviour as existing.

## Response rules
Execute, no preamble. Read before speculating. Disagree when wrong. Terse. Final report: changed · verified · PRs · deferred · next.

## Rules
| Rule | Means |
|---|---|
| The idea docs are the spec | `docs/idea/` wins; change the doc first (same PR), then the code |
| Simple but powerful | fewest commands, flags and concepts; a new flag or command needs a decision record |
| Yolo only | no permission system, hooks, settings UI, injection filters; ever ([decision 002](docs/decisions/002-yolo-only.md)) |
| No libs in git | every dependency is downloaded at dev, CI and build time by vcpkg (pinned baseline; overlay port pinned by SHA512 for one not in the registry); never `third_party/`, `vendor/`, submodules or archives |
| RAII everything | processes, fds, temp files, SQLite txns, worktrees, heavy slots: owned by an object, released in its destructor |
| `std::expected` for failure | no exceptions on hot paths; never swallow an error |
| Arena per turn | per-turn allocations through `std::pmr` / Boost.JSON monotonic resources |
| Budgets are tests | RSS, startup, binary size checked by `bench/` (from M1) |
| Tests next to behaviour | `tests/<module>_test.cpp`, failure case first |
| Prompts are product | `prompts/` and `skills/` are reviewed like code; provider-neutral, each rule with its why |
| No private names | no private repo, client, person, host or key in any file: this repo is public |
| One checkout | big work = a team in this checkout on disjoint file sets; a worktree only for a second branch, under `.claude/worktrees/` |

## Map
| Path | Holds |
|---|---|
| `src/main.cpp` | argv → `cli::Command` → run |
| `src/lol/` | modules (layout and dependency rule: `docs/idea/12-architecture.md`) |
| `tests/` | tests, run by ctest |
| `prompts/` | built-in system, command, subagent, judge, compact prompts (embedded at build) |
| `skills/` | built-in skills (`<name>/SKILL.md`) |
| `docs/idea/` | design, index in `docs/idea/README.md` |
| `docs/decisions/` | one-way doors |
| `docs/research/` | distilled prior art and stack research |
| `docs/plans/` | `/planx` output |
| `.claude/` | AI tooling for working on lol: `commands/` (/feature, /planx), `agents/` (one specialist per module + cpp-reviewer, memory-hunter), `skills/` (verify-change, new-module, fakes-and-fixtures, add-tool, memory-debugging, release) |
| `.dz/` | developerz.ai maintainer + reviewer config (`maintainer/reviewer.md` is the review-time distillation of this file) |

## Commands
```bash
bin/setup                                  # toolchain check + vcpkg bootstrap (exit 75 + the fix line when a precondition is missing)
bin/dev -v                                 # debug build + run with args
bin/test                                   # inner loop: debug build, ctest without slow|e2e, ccache line
bin/check <paths>                          # scoped gate: those files + their modules' tests; exit 79 = passed, CI grades the rest
heavy bin/check                            # THE gate: public-tree scan, clang-format, ASan+UBSan+LSan -Werror, all tests, clang-tidy, TSan concurrency
bin/tidy <files>                           # clang-tidy per file, in parallel
bin/mem <args>                             # valgrind / heaptrack on the debug binary, reports under tmp/lol/
```
Exit codes of every gate script: 0 pass · 75 a precondition is missing (refused to grade) · 79 scoped pass · anything else red.
Tag every Catch2 test case with its module (`[net]`, `[store]`, …) and `[slow]`/`[e2e]`/`[concurrency]` where it applies: the scoped gate and the inner loop select by tag.
Toolchain: GCC 14+ or Clang 19+, CMake 3.28+, Ninja; the scripts pick a C++23-capable compiler by probe. (GCC 13 lacks `<print>`; Clang 18 can't use `std::expected` with newer libstdc++.)

## Preventive rules
- **`bin/check` is the only gate**: CI runs exactly it. No git hooks.
- **Don't add a dependency outside `vcpkg.json`** (from M1). M0 has none on purpose; the stack is in `docs/idea/12-architecture.md`.
- **Never log to stdout/stderr in REPL mode**: it corrupts the status line. Logs go to `~/.lol/logs/`.
- **Never write a `.lol/` dir into a repo**: project state is `.claude/`, scratch is `tmp/lol/` ([decision 004](docs/decisions/004-claude-dir-is-home.md)).

Conventions: the `gold-standards-in-ai` repo of developerz-ai.
