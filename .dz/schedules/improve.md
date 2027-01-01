# Weekly brief: improve

Every Monday. Make lol measurably better in at most three small, finished pull requests. Read `CLAUDE.md` first: its rules are binding, and `docs/idea/` is the spec.

## Read the signals (free)
1. Main's CI: `gh run list --branch main --workflow ci.yml --limit 20` and the nightly full tidy run. A red or flaky main comes first.
2. Speed and size: the last `bench/run.sh` numbers against `bench/budgets.json` and `bench/baseline.json`; CI durations of the last 20 runs on main.
3. Long runs: the last `bin/soak` figures (RSS, fds, lol.db early → late).
4. Open issues labelled bug, newest first.
5. Dependency drift: the vcpkg `builtin-baseline` in `vcpkg.json` against upstream, the pinned toolchain (`scripts/lib/llvm.ts`, the compilers in `.github/workflows/ci.yml`, the Bun version), the linters in `scripts/lib/pinned-tools.ts`. Dependabot bumps `bun.lock`.
   And what is known against the C++ libraries we ship, which Dependabot does not read. Every one in `vcpkg.json`, by its repository and the version the baseline gives (`ports/<name>/vcpkg.json` in the clone), is asked of OSV: `curl -s https://api.osv.dev/v1/query -d '{"package":{"ecosystem":"GIT","name":"https://github.com/openssl/openssl"},"version":"3.5.10"}' | jq -r '.vulns[]?.id'`.
6. `docs/idea/00-thesis.md` § Limits.

## Rows

- `main-red`: main's CI is red, or a test is flaky on it (signal 1, pick 1).
- `bug-repro`: an open issue labelled bug has a repro this run can turn into a failing test (signal 4, pick 1).
- `dep-drift`: the vcpkg baseline, the pinned toolchain or a pinned linter is behind upstream and one bump lands green (signal 5, pick 2).
- `dep-advisory`: an advisory names code of a shipped library that lol reaches: the fixed version, or the reason it is not reached, in the report (signal 5, pick 1).
- `speed-or-size`: a CI minute, a build second or a bench metric can be won, with before and after numbers (signals 2 and 3, pick 3).
- `limits-gap`: a gap named in `docs/idea/00-thesis.md` § Limits small enough to finish this week (signal 6, pick 4).

## Pick at most three, in this order
1. Something broken: a red or flaky main, a bug with a repro, an advisory lol's code reaches.
2. Dependency drift: one bump per PR, with the gate green and, for the toolchain, the reason the new version is safe.
3. Speed with numbers: a CI minute, a build second, a bench metric. Measure before and after; both numbers go in the PR body.
4. A gap named in § Limits, small enough to finish this week.

Nothing qualifies: open no PR, and say so in the report.

## May change
- Code, tests, scripts, workflows and docs inside one area per PR, following `.claude/agents/<area>.md`.
- Never: a loosened warning, test, tidy check or budget (a fake green is a non-goal); a new flag, command or dependency without a decision record; `docs/decisions/` one-way doors; release tags; secrets.

## Ship
Each PR: failing test first where there is behaviour, `bin/test --changed`, `bin/check <paths>`, then push, `bin/pr-wait <pr>`; then the review threads: a person's gets an answer and is resolved; a bot's (CodeRabbit, the developerz.ai reviewer) gets no reply, since bots do not talk to bots: fix a valid finding and resolve its thread, and leave one you judge wrong unresolved, with the why in the run's report. An unresolved thread blocks the merge, so that PR stays open for a human. Merge only through `bin/pr-merge <pr>`. One PR not green by the end of the run is closed with its reason, not left open.

## Spend cap
No paid eval or live provider call: $0 of eval spend. A change that needs a paid A/B is reported as a proposal instead.

## Report
One line per signal read (with the number), what was picked and why, each PR with its link and verdict, what was skipped and why.
