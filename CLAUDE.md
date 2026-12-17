# lol

The coding agent CLI for busy devs: one C++23 binary, any OpenAI/Anthropic-compatible provider, five commands (`/planx`, `/feature`, `/init`, `/resume`, `/model`), yolo only, asks at most once, at the start.

**Status `As of 2026-12-16`:** v0.1: every module is on main and wired in `src/lol/app/` (REPL, `-p`, `--json`, `-w`, resume, the five commands, MCP, `lol update`). Auto model staff is built but off unless `LOL_AUTO_STAFF=1`. Not built yet, marked "planned" where the spec covers it: provider failover and fuel pools, suggesting or pruning merged worktrees, the `ask` tool. Known gaps: `docs/idea/00-thesis.md` § Limits. Never describe unbuilt behaviour as existing.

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
| `docs/guide/` | for users: what is built, with real output; a PR that changes what a user sees updates its page. `scripts/lib/guide.test.ts` checks the commands and flags it names |
| `docs/idea/` | design, index in `docs/idea/README.md` |
| `docs/decisions/` | one-way doors |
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
bin/check <paths>                          # scoped gate: those files + their modules' tests; exit 79 = passed, CI grades the rest
bin/check                                  # THE gate (queues itself through heavy): public tree, format, scripts, ASan+UBSan+LSan -Werror, tidy, TSan
bin/ci <leg>                               # one CI leg locally, exactly (bin/ci --list): same compiler, stages, tidy shard
bin/integrate [branches|PRs]               # do the open PRs build and pass together? conflicts and breaking merges, per branch
bin/pr-wait <pr> [--timeout 30m]           # wait for the verdict (pr_status vocabulary) without polling; 0 green, 1 other, 2 timeout
bin/pr-merge <pr> [--timeout 2h]           # the only way to merge: lands a green head only when it contains main's tip, else updates the branch and waits again
bin/pr-reply <pr> --file replies.json      # answer (and resolve) review threads, 10 per GraphQL mutation; bodies from JSON, never a heredoc
bin/pr-resolve <pr> [--list]               # resolve the review threads whose last word is your reply, batched
bin/revert-guard [<pr>]                    # does the PR, merged, delete lines main added since it forked? (CI job; `revert-ok: <reason>` in the body overrides)
bin/tidy [--preset p] <files>              # clang-tidy, one process per file in parallel, over a preset's compile database
bin/mem <args>                             # valgrind / heaptrack on the debug binary, reports under tmp/lol/
bin/soak [--steps N]                       # the long soak by hand: a run of days through outages, cut replies, a kill -9; RSS/fds must stay flat
```
The scripts' logic is Bun TypeScript in `scripts/` (tests beside each module, `bun test scripts`); `bin/*` are thin entry points ([decision 008](docs/decisions/008-dev-scripts-in-bun.md)).
Exit codes of every gate script: 0 pass · 75 a precondition is missing (refused to grade) · 79 scoped pass · anything else red. Every script has `-h`; output is one summary line plus the error lines, full logs under `tmp/lol/<script>/`.
Tag every Catch2 test case with its module (`[net]`, `[store]`, …) and `[slow]`/`[e2e]`/`[concurrency]` where it applies: the scoped gate and the inner loop select by tag.
Toolchain: GCC 14+ or Clang 19+, CMake 3.28+, Ninja, Bun, and clang-format/clang-tidy **19** (CI's LLVM major, pinned in `scripts/lib/llvm.ts`; `bin/check` refuses another with exit 75); the scripts pick a C++23-capable compiler by probe. (GCC 13 lacks `<print>`; Clang 18 can't use `std::expected` with newer libstdc++.)

## Preventive rules
- **`bin/check` is the only gate**: CI runs exactly it, split into legs `bin/ci <leg>` reproduces. No git hooks.
- **Never poll CI in a loop**: `bin/pr-wait <pr>` sleeps on GitHub's event stream and prints one summary; merge with the `--match-head-commit` line it prints.
- **Don't add a dependency outside `vcpkg.json`** (from M1). M0 has none on purpose; the stack is in `docs/idea/12-architecture.md`.
- **Never log to stdout/stderr in REPL mode**: it corrupts the status line. Logs go to `~/.lol/logs/`.
- **Never write a `.lol/` dir into a repo**: project state is `.claude/`, scratch is `tmp/lol/` ([decision 004](docs/decisions/004-claude-dir-is-home.md)).

Conventions: the `gold-standards-in-ai` repo of developerz-ai.
