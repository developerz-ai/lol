---
name: verify-change
description: "Use before every commit or PR in lol: prove the change with the repo's own gate, inner loop first, bin/check last."
---

# Verify a change in lol

| Step | Command | Notes |
|---|---|---|
| setup | `bin/setup`, then `bin/doctor` | toolchain check; bootstraps vcpkg into `${VCPKG_ROOT:-~/.cache/lol-vcpkg}`. Re-run after a `vcpkg.json` change. `bin/doctor` after a reboot or an unexplained failure |
| inner loop | `heavy bin/test --changed` or `heavy bin/test -R <name>` | seconds: PCH, a ccache shared by every worktree, mold. One summary line; the log is in `tmp/lol/test/` |
| run | `bin/dev <args>` | debug build + run: `bin/dev -v`, `bin/dev -p "…"` |
| scoped gate | `heavy bin/check <paths>` | your files and their modules' tests; 79 = pass |
| gate | `heavy bin/check` | format, clang-tidy, ASan+UBSan+LSan `-Werror` build, all tests, TSan concurrency tests. CI runs exactly this, split in legs |
| one CI leg | `heavy bin/ci <leg>` | `bin/ci --list`; the leg's compiler, stages and tidy shard, read from `ci.yml` |
| together | `heavy bin/integrate <branches>` | when your PR depends on another open one: merges them on `origin/main` and builds after each merge |
| after the push | `bin/pr-wait <pr>` | waits on GitHub events, not a poll; see below |

## Exit codes of `bin/check`
| Exit | Means |
|---|---|
| 0 | the change passes |
| 75 | a tool or precondition is missing: the gate refused to grade. Blame the environment, not the change |
| 79 | a scoped run (`bin/check <paths>`) passed everything it ran; CI grades the rest. A pass, not a red |
| other | red: fix the cause |

## Waiting for CI and the review: `bin/pr-wait`
Never write `until gh pr checks …; sleep` loops: dozens of agents doing it burn the box. `bin/pr-wait <pr> [--timeout 30m]` sleeps on `gh event listen` (check suites, reviews, pushes, close) and re-reads the PR on each event, then prints one summary: every check's state, the deduped error lines of each failed Actions job (`gh run view --log-failed`), and the latest developerz.ai verdict with its Critical/Major/Minor/Nit counts. The review counts only when its `<!-- dz-reviewed-head: SHA -->` is the PR's current head.

| Exit | Means | Do |
|---|---|---|
| 0 | merge-ready: checks green, developerz.ai has no critical or major finding on this head | merge |
| 1 | red: a check failed (it stops at the first), the review has critical/major findings, or the PR was closed | fix from the excerpt, push, call it again |
| 2 | timed out, still pending | call it again |

## Several agents in one checkout or box
Each agent runs the inner loop on its own paths. `bin/check` is the whole-repo gate: run it once at the end, under `heavy`, by whoever owns the branch. Never use a check that diffs the working tree to decide what to run: it would grade the other agents' half-written files.

## Rules
1. Write the failing test first; a green that never went red proves nothing.
2. Run the gate once, with its output saved to `tmp/lol/gate.log`. Grep the log rather than re-running to filter.
3. Red → fix the root cause. Never loosen a warning, a tidy check or a test.
4. Exercise the real path too: `bin/dev` with a real input and the recorded-provider fixtures. Report what you saw.
5. Stop everything you started. `git status` is clean apart from your change.
