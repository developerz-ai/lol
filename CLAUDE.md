# lol

The coding agent CLI built for elite devs, with full access: it gets things done, good value per dollar, fast, good to build with. Unattended from one ask to merged PRs, be it a 100-line fix or a program of many large PRs. One C++23 binary, any OpenAI/Anthropic-compatible provider, seven commands (`/goal`, `/planx`, `/feature`, `/init`, `/resume`, `/model`, `/effort`; a line without one is a message, answered without a judge). It asks only before main's first change; headless, it stops there with exit 4 instead of guessing.

**Status `As of 2026-12-30`:** v1.16; `bin/state` says which release is out and how main, CI and production stand. Every module is wired in `src/lol/app/`, lol on the web is in `web/`. What is not built or not met is in `docs/idea/00-thesis.md` § Limits, the one list: read it, and never describe unbuilt behaviour as existing.

## Response rules
Execute, no preamble. Read before speculating. Disagree when wrong. Terse. Final report: changed · verified · PRs · deferred · next.

## Rules
| Rule | Means |
|---|---|
| The idea docs are the spec | `docs/idea/` wins; change the doc first (same PR), then the code |
| Few concepts | the fewest commands and flags; a new one needs a decision record |
| Yolo only | no permission system, hooks, settings UI, injection filters; ever ([002](docs/decisions/002-yolo-only.md)) |
| No libs in git | vcpkg downloads every dependency (`vcpkg.json`, pinned baseline; an overlay port pinned by SHA512 for one not in the registry); never `third_party/`, `vendor/`, submodules or archives. Each pick with its why: `docs/idea/12-architecture.md` § Stack |
| RAII everything | processes, fds, temp files, SQLite txns, worktrees, heavy slots: owned by an object, released in its destructor |
| `std::expected` for failure | no exceptions on hot paths; never swallow an error |
| Arena per turn | per-turn allocations through `std::pmr` / Boost.JSON monotonic resources |
| The screen is the REPL's | nothing else writes to stdout/stderr there: it corrupts the status line. Logs go to `~/.lol/logs/` |
| No `.lol/` in a repo | project state is `.claude/`, scratch is `tmp/lol/` ([004](docs/decisions/004-claude-dir-is-home.md)) |
| Budgets are tests | RSS, startup, binary size, first token: `bench/` against `bench/budgets.json` |
| Tests next to behaviour | `tests/<module>_test.cpp`, failure case first, each case tagged with its module (`[net]`) and `[slow]`/`[e2e]`/`[concurrency]` where it applies: the gates select by tag |
| Prompts are product | `prompts/` and `skills/` are reviewed like code; provider-neutral, each rule with its why |
| No private names | no private repo, client, person, host or key in any file: this repo is public |
| One checkout | big work = a team in this checkout on disjoint file sets; a worktree only for a second branch, under `.claude/worktrees/` |

## Map
| Path | Holds |
|---|---|
| `src/main.cpp`, `src/lol/` | argv → `cli::Command` → run; the modules (layout and dependency rule: `docs/idea/12-architecture.md` § Modules). What Linux and macOS do differently is in `src/lol/os/` alone |
| `web/` | lol on the web, the hub and the relay: a stack of its own (Bun) with its own rules, `web/CLAUDE.md`; no import crosses the line |
| `prompts/`, `skills/` | the product's prompts and built-in skills, embedded at build |
| `docs/idea/` | the design (`docs/idea/README.md` is the index); one-way doors in `docs/decisions/`, prior art in `docs/research/`, `/planx` output in `docs/plans/` |
| `docs/guide/` | for users: what is built, with real output. A PR that changes what a user sees updates its page and adds a line to `docs/changelog/next.md` |
| `bin/`, `scripts/` | the dev scripts: thin entry points, their logic in Bun TypeScript with its tests beside it |
| `bench/`, `evals/`, `site/`, `ci/` | budgets · is lol better or worse · the landing page · what CI and the release run |
| `.claude/` | commands, skills and an agent per area, for work on lol (`.claude/README.md`) |
| `.dz/` | developerz.ai's maintainer; its `maintainer/reviewer.md` distils this file for the review |

Finding code: ask the `ulsp` MCP server before a grep and read loop: `explore` for where something is and how it works, `relations` for who calls it, `impact` before you change a symbol, then fix the cause its callers share. Grep stays right for strings, comments and config.

## Commands
```bash
bin/state                       # where main, the nightly, PRs, issues, release and production stand
bin/setup                       # toolchain, vcpkg, linters; again after vcpkg.json or package.json changed
bin/doctor [--prune]            # after a reboot or an unexplained failure: caches, stale builds, worktrees
bin/dev <args>                  # builds lol (debug) and runs it where you are
bin/test --changed              # inner loop: the touched modules; or ctest's arguments: -R <name>, -L <module>
bin/check --syntax <files>      # a seat in a shared checkout: GCC and Clang read them, nothing is built
bin/check <paths>               # before the push: those files, their modules' tests, clang-tidy
bin/check                       # THE gate, whole. CI runs exactly it, in legs: you rarely need to
bin/ci <leg>                    # one of those legs here, exactly (--list)
bin/pr-wait <pr>                # after the push: sleeps until there is a verdict, never poll
bin/ci-failures <pr>            # why CI is red: each job's cause, repro and rerun line
bin/pr-threads <pr>             # the review round: what is open, --split per owner
bin/pr-reply <pr> --file <dir>  # posts the round's answers and resolves their threads
bin/pr-resolve <pr>             # resolves the threads whose last word is yours
bin/pr-merge <pr>               # the only way to merge: a green head on top of main's tip
bin/integrate [branches|PRs]    # do the open PRs build and pass together?
bin/revert-guard [<pr>]         # does it delete lines main added since it forked? (a CI job)
bin/check-public-tree           # private names, secrets, third-party source (a stage of the gate)
bin/tidy <files>                # clang-tidy alone
bin/mem valgrind|heaptrack      # memory, on the debug binary
bin/soak [--steps N]            # a run of days by hand: RSS and fds must stay flat
bin/fuzz-guards                 # after a change to src/lol/guards/: random deletes, for real, in a container
```
Every script has `-h`, prints one summary line and the error lines, names the next command where there is one, and logs in full under `tmp/lol/<script>/`. Exit codes of the gates: 0 pass · 75 a precondition is missing: the machine's fault, not the change's · 79 a scoped pass, CI grades the rest · anything else red.
The compilers' floor is CI's, GCC 14 and Clang 19: a newer one here accepts what they refuse. No git hooks.
