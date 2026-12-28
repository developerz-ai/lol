# lol

The coding agent CLI built for elite devs, with full access: it gets things done, efficient (good value per dollar), fast, good to build with. Yolo by design (no permission prompts), unattended from one ask to merged PRs. One C++23 binary, any OpenAI/Anthropic-compatible provider, seven commands (`/goal`, `/planx`, `/feature`, `/init`, `/resume`, `/model`, `/effort`; a line without one is a message, answered without a judge), yolo only, asks only at the start (before main's first change; headless, it stops with exit 4 instead of guessing); one ask from a 100-line fix to a program of many large PRs.

**Status `As of 2026-12-27`:** v1.13 on `main` (last plan `docs/plans/2026/12/25/106-v1-11-lean-and-solid/`; what is released: `git describe --tags --abbrev=0 origin/main`), every module wired in `src/lol/app/`, lol on the web in `web/`; next: `next_step` in plan 106's `status.yml`; the paid M7 runs were skipped (§ Limits). What is not built or not met is in `docs/idea/00-thesis.md` § Limits, the one list: read it, and never describe unbuilt behaviour as existing.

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
| Budgets are tests | RSS, startup, binary size, first token checked by `bench/` against `bench/budgets.json` |
| Tests next to behaviour | `tests/<module>_test.cpp`, failure case first |
| Prompts are product | `prompts/` and `skills/` are reviewed like code; provider-neutral, each rule with its why |
| No private names | no private repo, client, person, host or key in any file: this repo is public |
| One checkout | big work = a team in this checkout on disjoint file sets; a worktree only for a second branch, under `.claude/worktrees/` |

## Map
| Path | Holds |
|---|---|
| `src/main.cpp` | argv → `cli::Command` → run |
| `src/lol/` | modules (layout and dependency rule: `docs/idea/12-architecture.md`); what Linux and macOS do differently is in `src/lol/os/` alone |
| `tests/` | tests, run by ctest |
| `prompts/` | built-in system, command, subagent, judge, compact prompts (embedded at build) |
| `skills/` | built-in skills (`<name>/SKILL.md`) |
| `docs/guide/` | for users: what is built, with real output; a PR that changes what a user sees updates its page. `scripts/lib/guide.test.ts` checks the commands and flags it names |
| `docs/idea/` | design, index in `docs/idea/README.md` |
| `docs/decisions/` | one-way doors |
| `docs/research/` | distilled prior art and stack research |
| `docs/plans/` | `/planx` output |
| `.claude/` | AI tooling for working on lol: `commands/` (/feature, /planx), `agents/` (one specialist per area + cpp-reviewer, memory-hunter), `skills/` (verify-change, new-module, fakes-and-fixtures, add-tool, memory-debugging, perf-budgets, evals-and-ab, release) |
| `.dz/` | developerz.ai maintainer + reviewer config (`maintainer/reviewer.md` is the review-time distillation of this file) |

## Finding code: ulsp

Ask the `ulsp` MCP server before a grep and read loop: `explore` for where something is and how it works, `relations` for who calls it. Before you change a symbol run `impact`, and fix the cause its callers share. Grep stays right for strings, comments and config.

## Commands
```bash
bin/setup                                  # toolchain + bun check, vcpkg bootstrap, bun install (exit 75 + the fix line when a precondition is missing)
bin/state                                  # where the project stands: main, nightly, PRs, issues, release, production, flaky tests
bin/doctor [--prune]                       # after a reboot or a weird failure: toolchain, caches, stale build dirs and worktrees
bin/dev -v                                 # builds lol alone (debug) and runs it where you are, with these args
bin/test [--changed] [ctest args]          # inner loop: debug build (shared ccache, mold), fast tests (-LE slow|e2e|fuzz); --changed = touched modules only (a changed test file: its own cases)
bin/check <paths>                          # scoped gate: those files + their modules' tests; exit 79 = passed, CI grades the rest
bin/check --syntax <files>                 # a seat in a shared checkout: GCC reads those files, no build; 79 = pass
bin/check                                  # THE gate (queues itself through heavy): public tree, format, scripts, ASan+UBSan+LSan -Werror, tidy, TSan, bench
bin/check-public-tree [--self-test]        # no private names, secrets or third-party source in the tree (a stage of bin/check)
bin/ci <leg>                               # one CI leg locally, exactly (bin/ci --list): same compiler, stages, tidy shard
bin/integrate [branches|PRs]               # do the open PRs build and pass together? conflicts and breaking merges, per branch
bin/pr-wait <pr> [--timeout 30m]           # wait for the verdict (pr_status vocabulary) without polling; 0 green, 1 other, 2 timeout
bin/ci-failures [<pr>|--run <id>]          # why CI is red: per failed job its conclusion, failed steps, stage, cause lines, bin/ci repro and gh run rerun line
bin/pr-merge <pr> [--timeout 2h]           # the only way to merge: lands a green head only when it contains main's tip, else updates the branch and waits again
bin/pr-threads <pr> [--split owners.json]  # what the round must answer: open threads (severity, path:line), unanswered comments; --split = a JSON per owner
bin/pr-reply <pr> --file <f|dir> [more...] # answer (and resolve) review threads, 10 per GraphQL mutation; more files after --file (never --file twice); posts nothing unless each open thread has one reply
bin/pr-resolve <pr> [--list]               # resolve the review threads whose last word is your reply, batched
bin/revert-guard [<pr>]                    # does the PR, merged, delete lines main added since it forked? (CI job; `revert-ok: <reason>` in a commit message of the branch overrides)
bin/tidy [--preset p] --all|<files>        # clang-tidy, one process per file in parallel, over a preset's compile database
bin/mem <args>                             # valgrind / heaptrack on the debug binary, reports under tmp/lol/
bin/soak [--steps N]                       # the long soak by hand: a run of days through outages, cut replies, a kill -9; RSS/fds must stay flat
bin/fuzz-guards [--commands N]               # random deletes and reverts run for real in a container: does the guard on the user's uncommitted work let one through?
```
The scripts' logic is Bun TypeScript in `scripts/` (tests beside each module, `bun test scripts`); `bin/*` are thin entry points ([decision 008](docs/decisions/008-dev-scripts-in-bun.md)).
Exit codes of every gate script: 0 pass · 75 a precondition is missing (refused to grade) · 79 scoped pass · anything else red. Every script has `-h`; output is one summary line plus the error lines, full logs under `tmp/lol/<script>/`.
Tag every Catch2 test case with its module (`[net]`, `[store]`, …) and `[slow]`/`[e2e]`/`[concurrency]` where it applies: the scoped gate and the inner loop select by tag.
Toolchain: GCC 14+ or Clang 19+ (on macOS Homebrew's `llvm@22` and no other, [decision 022](docs/decisions/022-macos-arm64.md)), CMake 3.28+, Ninja, Bun, python3 (bench and evals), clang-tidy **22** (CI's major, `scripts/lib/llvm.ts`); clang-format, actionlint and zizmor are fetched by `bin/setup`, pinned by checksum (`scripts/lib/pinned-tools.ts`); `bin/check` refuses other versions with exit 75; the scripts pick a C++23-capable compiler by probe. (GCC 13 lacks `<print>`; Clang 18 can't use `std::expected` with newer libstdc++.)

## Preventive rules
- **`bin/check` is the only gate**: CI runs exactly it, split into legs `bin/ci <leg>` reproduces. No git hooks.
- **Never poll CI in a loop**: `bin/pr-wait <pr>` sleeps on GitHub's event stream and prints one summary; merge only with `bin/pr-merge <pr>`.
- **Don't add a dependency outside `vcpkg.json`**: the stack, each pick with its why, is in `docs/idea/12-architecture.md` § Stack.
- **Never log to stdout/stderr in REPL mode**: it corrupts the status line. Logs go to `~/.lol/logs/`.
- **Never write a `.lol/` dir into a repo**: project state is `.claude/`, scratch is `tmp/lol/` ([decision 004](docs/decisions/004-claude-dir-is-home.md)).

Conventions: the `gold-standards-in-ai` repo of developerz-ai.
