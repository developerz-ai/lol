# lol

The coding agent CLI for busy devs: one C++23 binary, any OpenAI/Anthropic-compatible provider, five commands (`/planx`, `/feature`, `/init`, `/resume`, `/model`), yolo only, never asks.

**Status `As of 2026-12-15`:** design done (`docs/idea/`); M1 build stack and the Pages site are on main; the store, net, ui and update modules and the v1 prompts are merged, with config, provider, tools and agent in review (`docs/plans/2026/12/14/101-lol-v1-end-to-end/status.yml`). The binary still only does `lol -v`, `lol -h` and arg parsing until the app slice wires the modules; everything else prints "not built yet". Never describe unbuilt behaviour as existing.

**Reader:** every agent run on this repository loads CLAUDE.md as its project brain. Write for that reader: lead with the rule, keep tables over prose, index deeper docs instead of inlining them.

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
| Layering | `ui` → `agent` → `tools`/`provider` → `net`/`store`/`config` → `simd` (leaf); nothing below `agent` includes a `ui` header ([12](docs/idea/12-architecture.md)) |

## Stack
| Need | Pick |
|---|---|
| Language / target | C++23, one static stripped binary; Linux x86_64 + aarch64 first ([decision 005](docs/decisions/005-linux-first.md)) |
| Compiler | GCC 14+ or Clang 19+ with libstdc++, picked by probe; GCC 13 lacks `<print>`, Clang 18 can't use `std::expected` with newer libstdc++ |
| Build | CMake 3.28+ presets, Ninja; shared ccache, mold else lld, split DWARF in debug |
| Scripts | Bun 1.4.5 + TypeScript in `scripts/` (typescript, @biomejs/biome, @types/bun pinned in `bun.lock`); `bin/*` are thin entry points ([decision 008](docs/decisions/008-dev-scripts-in-bun.md)) |
| Format / lint | clang-format + clang-tidy **19**, LLVM major pinned in `scripts/lib/llvm.ts`; `bin/check` refuses another with exit 75 |
| Dependencies | `vcpkg.json` manifest, builtin-baseline `773a86e49d7871ac9fecb13203558f6ab02161e5`, all static: Boost.Asio/Beast/JSON/Process/Regex/Container/Describe/URL, OpenSSL, SQLiteCpp, CLI11, fmt, spdlog, toml++, md4c, Highway, isocline (overlay port in `vcpkg-ports/`, SHA512-pinned), mimalloc (Linux), Catch2 v3 (tests feature) |
| Tests | Catch2 v3, one ctest entry per `TEST_CASE`; tags are the labels gates select by |

## Map
| Path | Holds |
|---|---|
| `src/main.cpp` | argv → `cli::Command` → run |
| `src/lol/` | modules (layout and dependency rule: `docs/idea/12-architecture.md`) |
| `tests/` | tests, run by ctest |
| `prompts/` | built-in system, command, subagent, judge, compact prompts (embedded at build) |
| `skills/` | built-in skills (`<name>/SKILL.md`) |
| `docs/idea/` | design, index in `docs/idea/README.md` |
| `docs/decisions/` | one-way doors, index in `docs/decisions/README.md` |
| `docs/research/` | distilled prior art and stack research |
| `docs/plans/` | `/planx` output |
| `.claude/` | AI tooling for working on lol: `commands/` (/feature, /planx), `agents/` (one specialist per module + cpp-reviewer, memory-hunter), `skills/` (verify-change, new-module, fakes-and-fixtures, add-tool, memory-debugging, release) |
| `.dz/` | developerz.ai maintainer + reviewer config (`maintainer/reviewer.md` is the review-time distillation of this file) |

## Commands
```bash
bin/setup                                  # toolchain + bun check, vcpkg bootstrap, bun install (exit 75 + the fix line when a precondition is missing)
bin/doctor [--prune]                       # after a reboot or a weird failure: toolchain, caches, stale build dirs and worktrees
bin/dev -v                                 # debug build + run with args
bin/test [--changed] [ctest args]          # inner loop: debug build (shared ccache, mold), fast tests; --changed = touched modules only
bin/test -R <name>                         # one area by ctest label/tag (e.g. -R store): debug build + just that area's tests
bin/check <paths>                          # scoped gate: those files + their modules' tests; exit 79 = passed, CI grades the rest
bin/check                                  # THE gate (queues itself through heavy): public tree, format, scripts, ASan+UBSan+LSan -Werror, tidy, TSan
bun test scripts                           # script unit tests (package.json: test); bun install required by setup
bun run typecheck                          # tsc --noEmit -p tsconfig.json (package.json: typecheck)
bun run lint                               # biome check scripts (package.json: lint)
bin/check-public-tree                      # private-name / vendored-source scan of the tracked tree (exit 75 when bun is missing)
bin/ci <leg>                               # one CI leg locally, exactly (bin/ci --list): same compiler, stages, tidy shard
bin/integrate [branches|PRs]               # do the open PRs build and pass together? conflicts and breaking merges, per branch
bin/pr-wait <pr> [--timeout 30m]           # wait for the verdict (pr_status vocabulary) without polling; 0 green, 1 other, 2 timeout
bin/pr-reply <pr> --file replies.json      # answer (and resolve) review threads, 10 per GraphQL mutation; bodies from JSON, never a heredoc
bin/pr-resolve <pr> [--list]               # resolve the review threads whose last word is your reply, batched
bin/revert-guard [<pr>]                    # does the PR, merged, delete lines main added since it forked? (CI job; `revert-ok: <reason>` in the body overrides)
bin/tidy [--preset p] <files>              # clang-tidy, one process per file in parallel, over a preset's compile database
bin/mem <args>                             # valgrind / heaptrack on the debug binary, reports under tmp/lol/
```

| Script convention | Rule |
|---|---|
| Runtime | Bun TypeScript in `scripts/`, tests beside each module (`bun test scripts`); `bin/*` are thin entry points |
| Exit codes | 0 pass · 75 precondition missing (refused to grade) · 79 scoped pass · anything else red |
| Help and logs | every script has `-h`; output is one summary line plus error lines, full logs under `tmp/lol/<script>/` |
| Test tags | tag every Catch2 case with its module (`[net]`, `[store]`, …) and `[slow]`/`[e2e]`/`[concurrency]` where it applies: the scoped gate and inner loop select by tag |

## Preventive rules
| Preventive rule | Why |
|---|---|
| `bin/check` is the only gate | CI runs exactly it, split into legs `bin/ci <leg>` reproduces. No git hooks. |
| Never poll CI in a loop | `bin/pr-wait <pr>` sleeps on GitHub's event stream and prints one summary; merge with the `--match-head-commit` line it prints. |
| Don't add a dependency outside `vcpkg.json` | from M1; M0 has none on purpose. The stack is in `docs/idea/12-architecture.md`. |
| Never log to stdout/stderr in REPL mode | it corrupts the status line. Logs go to `~/.lol/logs/`. |
| Never write a `.lol/` dir into a repo | project state is `.claude/`, scratch is `tmp/lol/` ([decision 004](docs/decisions/004-claude-dir-is-home.md)). |
| Never loosen a warning, tidy check or test | fix the cause; a failing guard is the asset, not noise. |

Deeper reading: [design index](docs/idea/README.md) · [decisions index](docs/decisions/README.md) · [reviewer's distillation](.dz/maintainer/reviewer.md).

Conventions: the `gold-standards-in-ai` repo of developerz-ai.
