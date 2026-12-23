# 105 — v1.4: everywhere

**Goal (owner, 2026-12-23):** the best coding CLI in every area: fast, efficient, great to build with, great to look at. v1.3 made the work right the first time; v1.4 takes it to where developers are (a Mac, a CI job, an issue's label) and closes what v1.3 knowingly left open.

**Context.** v1.3.0 is out. Each row is an item of [`docs/idea/00-thesis.md` § Limits](../../../../../idea/00-thesis.md#limits), the `next_step` of [plan 104](../104-v1-3-output/overview.md), milestone 8 of [the roadmap](../../../../../idea/13-roadmap.md), or something a user meets in the first hour. A row is closed by a test that was seen red, or stays in § Limits with what was learned.

## Rows
| Seat | What it closes | Files |
|---|---|---|
| macos | lol builds, passes its tests and is released for macOS arm64 (M8, decision 022) | a branch of its own: the platform wrappers, `cmake/`, `ci/`, the macOS legs of `ci.yml` and `release.yml`, `install.sh`, `src/lol/update/` |
| action | `uses: developerz-ai/lol@v1`: a task, or a labelled issue, becomes a pull request (decision 023) | `action.yml`, `ci/action*`, `docs/guide/ci.md` |
| judge | one of two flaky tests fixed is not done (F16); one rule for a stand-in for what does not exist (F17); `Root cause:` only where there was a bug (F13) | `prompts/`, `src/lol/agent/judge.*`, `evals/` |
| guards | the natural closing line (`checkout -b … && commit && push`) passes (F9); a refactor of an assertion is not a loosened one (F12) | `src/lol/guards/` |
| facts | a check or a PR that a shell line hid is reported, or said to be unknown | `src/lol/app/{tool_facts,run_facts,gate_baseline}.*` |
| ui | drawing after `kill -STOP` and `fg`; links in the terminal; the screen at its best | `src/lol/ui/` |
| provider | quirks by the model that answers, not by the host; OpenRouter's credit shown or its parser gone | `src/lol/provider/` |
| perf | first token: the unwinder's 16 M instructions, the two fsyncs; startup and size | `CMakeLists.txt`, `cmake/`, `bench/`, `src/lol/store/`, `src/main.cpp` |
| ci | issue #48; a workflow linter in the gate; the small-PR and nightly timings | `scripts/`, `bin/`, `.github/workflows/{ci,warm,cache-prune}.yml` |
| front | the README, the community files, issue forms | `README.md`, `CONTRIBUTING.md`, `CODE_OF_CONDUCT.md`, `.github/` |
| site | an animated terminal for the README made from the recorded run; the landing page; a page of measurements | `site/`, `docs/assets/` |
| first hour | a new user on four distros: install, key, first task, every error on the way | `src/lol/cli.*`, `src/lol/app/startup*`, `docs/guide/{start,trouble}.md` |
| loop, tools, flow, wire | logic bugs and slow algorithms, each found by a failing test: the agent loop; the tools; worktrees, plans and sessions; the network and the store | `src/lol/agent/`, `src/lol/tools/`, `src/lol/app/{worktree,session}*`, `src/lol/net/`, `src/lol/store/` |
| lean | the same work for fewer tokens and turns: what real runs paid for and did not need, measured before and after | where the waste is, by agreement with each seat |
| dogfood | v1.3.0 and this branch on real asks, on cheap models | `findings/dogfood.md` |

Then, on the combined tree: a review against the spec, a hunt for memory errors and races, a security read of the action and the workflows, and the budgets.

## Decisions
- **One big PR** for the disjoint rows; the macOS branch is merged into it before review, so one CI round and one review serve both.
- **macOS ships only if its tests pass on a real macOS runner.** If they do not, it stays on its branch and v1.4 ships without it, and says so.
- **No race between models** (designed, begun, taken out): three attempts at one item are the opposite of cheap. The owner's measure for every row: done, good, fast, efficient, cheap.
- **No memory of a repository** (built, measured, taken out): the tenth run was to start with what the first nine had measured. In 8 pairs of real runs it was ahead in 3, and the median run needed 41 % more replies. The code is in the history of this branch.
- **No new command or flag.** The action is a wrapper around `lol -p`.
- **One way to install.** `install.sh` serves macOS too; no Homebrew formula: `lol update` and a package manager would fight over one file.
- **Paid runs:** judge at most $3, provider at most $2, dogfood at most $5, lean at most $2, memory at most $1, all on cheap models.

## Done when
- Every row is closed or its limit restated with a number.
- `bin/check` green by CI's legs on the combined tree, every review thread answered, the PR merged with `bin/pr-merge`.
- v1.4.0 released, and `lol update` from 1.3.0 lands on it.
