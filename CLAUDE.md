# lol

The coding agent CLI for busy devs: one C++23 binary, any OpenAI/Anthropic-compatible provider, five commands (`/planx`, `/feature`, `/init`, `/resume`, `/model`), yolo only, never asks.

**Status `As of 2026-12-14`:** design done (`docs/idea/`), M0 skeleton runs (`lol -v`, `lol -h`, arg parsing). Everything else prints "not built yet". Never describe unbuilt behaviour as existing.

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
bin/setup                                  # toolchain check
bin/dev -v                                 # debug build + run with args
heavy bin/check                            # THE gate: clang-format, ASan+UBSan -Werror build, all tests
cmake --preset debug && cmake --build --preset debug && ctest --preset debug -R cli   # one test
clang-format -i <files>                    # format what you touched
```
Toolchain: GCC 14+ or Clang 19+, CMake 3.28+, Ninja. (Clang 18 can't use `std::expected` with newer libstdc++.)

## Preventive rules
- **`bin/check` is the only gate**: CI runs exactly it. No git hooks.
- **Don't add a dependency outside `vcpkg.json`** (from M1). M0 has none on purpose; the stack is in `docs/idea/12-architecture.md`.
- **Never log to stdout/stderr in REPL mode**: it corrupts the status line. Logs go to `~/.lol/logs/`.
- **Never write a `.lol/` dir into a repo**: project state is `.claude/`, scratch is `tmp/lol/` ([decision 004](docs/decisions/004-claude-dir-is-home.md)).

Conventions: the `gold-standards-in-ai` repo of developerz-ai.
