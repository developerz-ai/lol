# lol v1.0.0: production ready

## Goal
Ship lol v1.0.0, production ready: a coding CLI that is powerful, fast, efficient and smart. It it works smart, not hard, and it delivers anything from one terse ask. That range runs from a 100-line PR to a program of many large PRs of about 100k changed lines each, unattended, over days, to a very high bar. The plan does three things:
- Fix what five audits found.
- Build what the spec promises but the code lacks.
- Remove every limit that only bites at scale.

M7 proves the result: lol against Claude Code, with a big-task track. The dev loop, the CI and the weekly maintenance by developerz.ai keep it that way after v1.

## Context
- v0.1.3 is on main, CI green (`gh run list --branch main`: 12b4136 success). Known gaps: `docs/idea/00-thesis.md:41-70`.
- This plan comes from six audits by fable Explore agents (spec against code in three areas, big repos and big diffs, long runs and many PRs, dev experience and CI), on 2026-12-18, of `docs/idea/` against `src/lol/`. Every finding below was read in code, not just grepped. Spot-checked here:
  - `src/lol/agent/loop.cpp:424`: ownership checks only the exact names `edit`/`write`.
  - `src/lol/app/toolbox.cpp:85`: `.may_write = {}`.
  - `src/lol/agent/loop.cpp:742`: `cache_key = spec_.name`.
  - `src/lol/provider/dialect_util.hpp:135`: an unknown in-stream error becomes 500.
  - `src/lol/agent/judge.cpp:763`: `max_tokens = 8192`.
  - `Request::reasoning` is never set outside tests (`src/lol/provider/request.hpp:29`).
  - `src/lol/app/model_hub.cpp:190`: a router with a single target.
  - `src/lol/app/observers.cpp:257`: `on_failover` is empty.
  - `bench/baseline.json:3`: 15.955 MiB, over the 15 MiB budget at `bench/budgets.json:3`.
- The previous plan, `docs/plans/2026/12/14/101-lol-v1-end-to-end/`, shipped as v0.1.x. Its `status.yml` still says 55 %: this PR closes it.

## Slices: four waves
A slice owns its files exclusively within its wave. Waves run in order, so a file may change owner from one wave to the next.

**Wave A: the spec**
1. [01-spec.md](01-spec.md): fix ~40 drift lines to match the code. Mark everything this plan builds as "planned (plan 2026/12/18/101)", the scale work of wave C included.

**Wave B: gaps against the spec** (in parallel)
2. [02-agent.md](02-agent.md):
   - close the `files_owned` bypass
   - set a cache key per session
   - ask for reasoning
   - clamp the judge
   - tighten the plan role
   - write a subagent prompt of their own
   - ladder rung 3
   - add a reminder at 75 % of context
3. [03-provider.md](03-provider.md): map in-stream errors, send `require_parameters` from every encoder, learn the three quirks that never turn on, send Bearer auth, wire failover.
4. [04-reminders.md](04-reminders.md): reminders for a file changed on disk and an MCP server coming online.
5. [05-cli-ui.md](05-cli-ui.md): `-h` in subcommands, `/exit` from argv, a status line that is always on, the staff shown after `/model`, the model in each panel row, tests and guide.
6. [06-runtime-speed.md](06-runtime-speed.md): `read` through mmap, connection pre-warm, a parallel walk, maintenance at idle priority.
7. [07-gates.md](07-gates.md): a dependency check, bench on the musl binary, bench in release, a budget for the whole tool block.

**Wave C: scale, from 100 lines to many 100k-line PRs** (in parallel)
8. [09-judge-at-scale.md](09-judge-at-scale.md):
   - a PR ledger for the run
   - a diff fingerprint from `--raw`
   - proof records
   - evidence by churn
   - a judge that never fails the run
   - gate scans that are not capped
9. [10-long-horizon-context.md](10-long-horizon-context.md):
   - compaction never ends a run
   - the previous summary survives
   - `plan_dir` and progress are pinned
   - early elision of superseded reads
   - a hand-over at every merge
10. [11-hive-at-scale.md](11-hive-at-scale.md):
    - `task` in a worktree
    - a `lead` role at depth 2
    - width set by the machine
    - members evicted when idle
    - real glob ownership
    - merged worktrees pruned
    - stacks rebased
11. [12-pr-program-prompts.md](12-pr-program-prompts.md):
    - PR size follows the work
    - PRs run in parallel and are stacked
    - `prs:` in `status.yml`
    - review is required above 2k lines
    - lol writes `status.yml` itself
12. [13-tools-at-scale.md](13-tools-at-scale.md):
    - caps scale with the window
    - only what git ignores is pruned
    - rg streamed with the glob pushed down
    - edits to large files
    - a multi-file `edit`
    - `read {diff}`
    - a streamed secret scan
    - a smarter heavy classifier
    - forge paging
    - a symbol index
13. [14-long-run-ops.md](14-long-run-ops.md):
    - a startup tree from git
    - unfinished runs are never pruned
    - an archive of the transcript
    - maintenance on a timer
    - a watchdog and self-resume
    - a soak with the hive

14. [16-devex-and-maintenance.md](16-devex-and-maintenance.md):
    - CI that is correct and fast: PR ≤ 7 min, main ≤ 10 min
    - an inner loop that skips needless builds
    - `.claude/` agents, skills and commands made current
    - CLAUDE.md, kept true by a test
    - a README that sells it
    - weekly developerz.ai maintenance: improve, spec-drift, release-due, a dry eval run

**Wave D: proof**
15. [15-evals-m7.md](15-evals-m7.md): lol against Claude Code on 20 tasks, plus a big-task track (a 2k-file codemod, a migration of more than 10k lines, a stacked two-PR program).
**Wave E: v1.0.0**
16. [17-release-v1.md](17-release-v1.md):
    - the v1 promise (decision 014)
    - an upgrade test from 0.1 databases
    - `SECURITY.md` and upgrade notes
    - the readiness gate
    - the `v1.0.0` tag
17. Close (coordinator): flip the markers, then update § Limits, roadmap M1–M7 and the CLAUDE.md status line.

## Decisions
- **The spec follows the code** where the code is the better product: 3 blocking threads, pidfd reaping, hand-written fork/exec, head 8 KiB / tail 50 KiB caps, two-part `provider/model` refs, `41m` in the report. Why: those have shipped and been measured. Rewriting them would add risk and no gain.
- **Build rather than drop** where it makes lol stronger: mmap read, pre-warm, parallel walk, reminders, failover, reasoning, ladder rung 3. Why: the owner wants a powerful, fast CLI and does not want its scope trimmed.
- **Drop from the spec:** string interning, `malloc_trim`, the SPSC ring, the xxh3 edit index, `std::generator`, `MSG_NOSIGNAL`. Why: there is no measured hot spot. musl has no `malloc_trim`. `SIGPIPE` is already ignored. "Measure first" applies (memory note: SIMD hot paths).
- **Reasoning is on by default** for models the catalog says can reason. Effort is high for judge, plan and review, medium for main and workers. It ships only if `evals/tool_selection.py` and `early.py` show it is not worse and costs at most 1.3×. Why: work smart. Thinking pays off on judgment calls and costs most on routine steps.
- **Ladder rung 3:** a stuck piece is re-run once on the staff's strongest model before it is deferred. Why: the spec promises this (03:50). One strong try is cheaper than a human message.
- **Failover:** a model ref may list fallbacks. The router already supports them (`provider/router.cpp:92-166`). Wire them up and record each switch in the ledger. Fuel pools and credit wait for a next plan, which builds on this one.
- **`guards` ↔ `tools`:** guards sit in the tools tier. They may include only `tools/fs.hpp` and `tools/walk.hpp`. `deps.ts` enforces that. Why: moving `fs` and `walk` would touch about 40 files and gain nothing.
- **Bench grades the musl binary** (what ships). The glibc binary's size is reported but not graded.
- **Scale is a product requirement, not an option.**
  - The PR ledger, proof records, worktree leads and a hand-over per merge make a run of many PRs reach `met`.
  - Why: today the judge sees 10 PRs, 80 calls and the first 4 MiB of a diff, so a 20-PR program cannot prove itself.
- **No new flags for scale.**
  - Worktrees and leads are `task` params. `edit {paths}`, `read {diff}` and `grep {def,refs}` are params. Self-resume is default behaviour.
  - Why: simple but powerful, and few parameterized tools (decision 009). New concepts (`lead`, multi-file edit) get decision records first.
- **The symbol index starts as a regex table cached in scratch.**
  - Why: no new dependency, and no migration. It ships only if the evals show fewer steps. tree-sitter can come later.
- **Responses format:** probed on `api.openai.com` only. The spec says so. Why: no other host serves it reliably.
- **Update check:** REPL only. The spec says so. Why: a script should never phone home on its own.

## Preflight
- `gh auth status` ok. The tree is clean on main, and the main CI run is green.
- This plan needs no new vcpkg dependency (mmap is POSIX; xxh3 is dropped).
- One eval budget for the whole plan: $40, against an OpenRouter balance of about $50.
  - Allocation: $5 for slice 02's A/B, $5 for slice 12's A/B, $20 for the M7 comparison, $10 for the big-task track.
  - Each run is bounded before it starts: `--max-cost` is set from what remains, kept in `evals/results/budget.jsonl`.
  - The owner raises the total; a slice never does.

## Done when
- `heavy bin/check` exits 0 on main after every slice has merged, and so does each `bin/ci <leg>`.
- These tests pass (filters given in each slice): `ctest -R 'owner|cache_key|reasoning|failover|reminder|mmap|walk'`.
- `lol -p "rename foo to bar in one file"` in a fixture repo, with a worker whose ownership is set, makes `Edit {file_path}` on a file it does not own fail with the ownership error.
- `bench/run.sh` on the musl binary: every metric is within budget, or is named in § Limits with a number.
- `evals/results/<date>-m7-*.md` is committed, with lol and Claude Code over the same tasks, model and caps.
- `docs/idea/` has no "planned (plan 2026/12/18/101)" marker left that is not true.
- Scale proof:
  - A recorded-provider e2e goes from one ask to 3 PRs in 3 worktrees, all merged, and the judge reaches `met` (slices 09 and 11).
  - A 10 MB diff counts as progress (slice 09).
  - 300 compactions keep their pins and decisions (slice 10).
  - `bin/soak --steps 2000` with the hive stays flat on RSS and fds (slice 14).
- **Wave C integration gate** (slice 14 runs it last, after slices 09–13 have merged): `tests/e2e/scale_test.cpp` checks one recorded run at the advertised size.
  - The run is 3 PRs of about 100k changed lines each, generated by a fixture codemod, with at least 5 compactions.
  - The judge keeps a proof record for every PR through the compactions and reaches `met`.
- M7's big-task track: every PR merged green, with no human message.
- CI: the PR long pole is ≤ 7 min warm, and main's verdict ≤ 10 min (slice 16).
- The weekly `improve` schedule has opened a PR and merged it green.
- `v1.0.0` is published, and `lol update` from v0.1.3 reaches it (slice 17).

## Risks
- **Line-range ownership in wave B.** Slice 06 owns the maintenance lines of `app/session.cpp` and `app/repl.cpp`, and slice 05 owns the rest of those files. Land 06's change to those lines first, or hand both to 05 if the change is more than about 30 lines.
- **Wave C is the largest work.** The audits put slices 09–13 at around 5–15k lines each. Each is one big PR, which the owner is fine with.
  - Slice 11 is the riskiest: depth 2 changes the subagent spec (`05-subagents.md`), so a decision record comes first.
  - If the evals show worktree leads costing more than a serial run, keep the leads opt-in by words and say so.
- **Spec markers break exclusive file sets.** Slice 01 owns `docs/idea/**`. Each later slice flips only the one-line markers of its own items, and those flips are serialized through `bin/pr-merge`. The edits are single lines and cannot conflict.
- **Fable's audit itself.** One finding is unconfirmed: whether the fuzzy resolver accepts a three-part ref. Slice 05 checks it before changing the doc.
- **Reasoning costs more** on some providers, and z.ai/DeepSeek would no longer get `thinking: disabled` (`provider/openai_chat.cpp:240`). The eval gate decides. If it fails, the spec says "not requested" and the code stays.
- **M7 compares on the same provider.** Claude Code is pointed at OpenRouter's Anthropic endpoint. If that does not work, compare on one Anthropic key and say so in the results.
- **Out of scope:** issue #9 is managed by a developerz.ai dashboard. `17-client-server.md` stays parked. macOS (M8) is not part of this plan.
