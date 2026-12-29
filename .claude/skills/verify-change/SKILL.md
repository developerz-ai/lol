---
name: verify-change
description: "Use before every commit or PR in lol: prove the change with the repo's own gate, inner loop first, bin/check last, then wait for CI with bin/pr-wait."
---

# Verify a change in lol

| Step | Command | Notes |
|---|---|---|
| where things stand | `bin/state` | main, the nightly, PRs, issues, release, production, tests red now and then: one call, changes nothing |
| setup | `bin/setup`, then `bin/doctor` | toolchain and bun check; vcpkg uses nonempty `VCPKG_ROOT`, else `XDG_CACHE_HOME/lol-vcpkg` if `XDG_CACHE_HOME` is absolute, else `~/.cache/lol-vcpkg`; `bun install`, CI's linters into `~/.cache/lol-tools`, on Ubuntu clang-tidy 22 from LLVM's apt repository (sudo). Re-run after a `vcpkg.json` or `package.json` change. `bin/doctor` after a reboot or an unexplained failure |
| inner loop | `bin/test --changed` or `bin/test -R <name>` | the touched modules only; a ccache shared by every worktree, mold, `TMPDIR` on tmpfs. One summary line; the logs are in `tmp/lol/test/last/` |
| run | `bin/dev <args>` | debug build + run: `bin/dev -v`, `bin/dev -p "…"` |
| syntax | `bin/check --syntax <files>` | GCC reads those C++ files on the debug build's flags, a new file on its neighbours': seconds a file, no build, queue or lock. For a seat in a shared checkout. 79 = pass |
| scoped gate | `bin/check <paths>` | your files, the `.cpp` files including a header you touched, and the tests of every module those files belong to (a header in A included from B runs A's and B's); every fast test for a `prompts/` or `skills/` path; the `scripts` stage for `bin/`, `scripts/`, `ci/`, `action.yml` and `.github/` (actionlint and zizmor over the workflows); your files read by a second GCC, the one here nearest to CI's 14. A file clang-tidy found clean before, with nothing it includes changed, is not checked again: a rerun is cheap. 79 = pass |
| gate | `bin/check` | stages (`bin/check -h`): public-tree, format, scripts, asan (ASan+UBSan+LSan `-Werror`, every test but the end-to-end ones), e2e (those, on the same build), tidy, tsan, bench. CI runs exactly this, split in legs: you rarely need it locally |
| one CI leg | `bin/ci <leg>` | `bin/ci --list`; the leg's compiler, stages and tidy shard, read from `ci.yml`; `bin/ci lint` is the job every PR gets. A PR runs e2e under ASan with Clang only; `bin/ci gcc-14-e2e` is the nightly's GCC leg |
| together | `bin/integrate <branches>` | when your PR depends on another open one: merges them on `origin/main` and builds after each merge |
| before the PR | `bin/revert-guard` | your branch, merged onto origin/main, must not delete lines main added since you forked (a stale checkout copied over a rebase); meant: `revert-ok: <why>` in a commit message, then push (a re-run alone never changes the verdict); CI runs it too |
| after the push | `bin/pr-wait <pr>`, then what its verdict prints (`bin/ci-failures`, `bin/pr-threads`) | waits on GitHub events, not a poll; see below |

On a shared box each run takes one `heavy` slot by itself and keeps it to its end; the summary's "queued Ns" is that wait, not the change's cost (`heavy bin/check` is fine too: a nested call does not queue twice).

Outside GitHub Actions, Ubuntu setup installs missing ccache and mold with noninteractive sudo. If sudo is unavailable, follow setup's manual guidance before timing the gate.

To validate the fleet gate itself, run unmodified `bin/check` on a dedicated fleet-equivalent Linux box with CI's TSan-compatible layout (`vm.mmap_rnd_bits=28`) or a verified compatible runtime. Record the revision, compiler, parallelism, starting cache state, ASan build elapsed time and ASan test result separately. Check reuse across a `HOME` rollover separately from the cold build. Do not count a resumed timed-out build as a cold pass or ASan alone as a full pass.

**The linters are CI's versions** (clang-tidy 22; clang-format, actionlint and zizmor by checksum, `scripts/lib/pinned-tools.ts`): `bin/check` refuses (75, with the line that installs them) rather than grade with another one. clang-tidy also reports Clang's own warnings as errors, so what only Clang refuses is red before the push. **For the compiler, a local pass is evidence for this machine's toolchain only.** The scripts pick the newest capable compiler on PATH (GCC 16 or Clang 22 here); CI builds with GCC 14 and Clang 19. The scoped gate's second GCC finds most of what 14 refuses and 16 accepts, by syntax alone; warnings that need the optimizer (`maybe-uninitialized`) are CI's. `bin/ci <leg>` runs a leg with its own compiler when it is installed, and says so when it is not.

## Exit codes
| Exit | Means |
|---|---|
| 0 | the change passes |
| 75 | a tool or precondition is missing: the gate refused to grade. Blame the environment, not the change |
| 79 | a scoped run (`bin/check <paths>`) passed everything it ran; CI grades the rest. A pass, not a red |
| other | red: the summary's error lines say what; the full log is in `tmp/lol/<script>/` |

## Waiting for CI and the review: `bin/pr-wait`
Never write `until gh pr checks …; sleep` loops: dozens of agents doing it burn the box. `bin/pr-wait <pr> [--timeout 30m]` sleeps on `gh event listen` (check suites, reviews, pushes, close), reads the PR once per event, and prints one summary in the vocabulary of lol's own `pr_status` tool (docs/idea/15-contracts.md § 3b):

| Verdict | Exit | Do |
|---|---|---|
| green | 0 | every check passed (the required ones on this head), developerz.ai reviewed this head with no critical or major finding, no unresolved thread: merge with the printed `bin/pr-merge <pr>`, never a raw `gh pr merge` (below) |
| failing | 1 | run the `bin/ci-failures <pr>` it prints: each failed job's conclusion, the steps that did not succeed, stage, cause lines (compiler and tidy errors, Catch2 blocks, sanitizer reports) and `bin/ci <leg>` repro. Fix what the change broke, push, wait again; when a job failed for the runner or the network, re-run it with the `gh run rerun <run> --job <id>` line it prints |
| infra | 1 | the failed jobs never ran: re-run them (`bin/ci-failures <pr>` prints each job's `gh run rerun` line), nothing to fix |
| threads | 1 | findings or unresolved review threads: run the round below, push |
| unmergeable | 1 | conflicts (rebase onto `origin/main`) or the PR is closed |
| stalled | 1 | no check registered for 15 minutes, or pending for 2 hours: look at the Actions tab |
| pending | 2 | still running at the timeout: call it again. Also when GitHub's hourly quota is used up and refills after the timeout (it says when); before it, it waits by itself |

## A review round: `bin/pr-threads`, `bin/pr-reply`
One round of findings, however many threads, in four commands (`<out>` = the fresh `tmp/lol/pr-threads/<owner>/<name>/<pr>/<UTC stamp>/` the split prints, with the exact `bin/pr-reply` line; nothing there is deleted automatically):

```bash
bin/pr-threads <pr> --split owners.json   # <out>/<owner>.json per agent, unassigned.json, conversation.json; red on an unassigned thread
# each owner fixes its findings and writes <out>/replies/<owner>.json: [{"thread": "PRRT_…", "body": "Fixed: … / Why not: …"}]
bin/pr-reply <pr> --file <out>/replies --expect <out>   # merged; posts nothing unless every planned open thread has exactly one reply
bin/pr-wait <pr>                          # the next verdict: the reviewer's counts on the new head, the open threads
```

`owners.json` is `[{"owner": "net", "paths": ["src/lol/net/**", "tests/net_*"]}, …]`, first match wins. `bin/pr-threads <pr>` alone lists the round, one line a thread (id, path:line, severity, first line), with the conversation comments and review summaries nobody answered marked `[comment]`/`[review]`: answer those in the conversation, `bin/pr-reply` answers threads only. A coverage gap (a thread without a reply, one with two, a reply to a thread not open) is listed and nothing is posted.

## Merging: `bin/pr-merge`
Two PRs can each pass CI alone and break `main` together when they merge minutes apart: one changes a signature, the other adds a caller, and no run saw both. `bin/pr-merge <pr> [--timeout 2h]` merges only a head that contains `main`'s current tip, so the CI that passed was built on top of `main` as it is now. When `main` moved, it runs `gh pr update-branch` (a merge commit, never a force-push), waits for green again by `bin/pr-wait`'s rule, and checks again. It merges with `--match-head-commit`, so a push in between makes GitHub refuse the merge. Exit 0 merged (it prints the merge sha), 1 not green or refused, 2 timed out.

## Several agents in one checkout
Many writers, one builder. A seat runs `bin/check --syntax <its files>` and builds nothing; the one who spawned them builds once for all, runs `bin/test --changed`, then `bin/check <all paths>`, and hands each red line to its seat. Do not take a build dir each: every header edit is then compiled once per agent. `LOL_SEAT=<name>` builds apart in `build/<preset>@<name>`, for a run nobody should wait for (a soak, other flags). A second run in one build dir waits for the first and says for whom. Never use a check that diffs the working tree in a seat (`--changed`): it grades the others' half-written files.

## Rules
1. Write the failing test first; a green that never went red proves nothing.
2. Run the gate once; its logs stay in `tmp/lol/check/last/`. Read the log rather than re-running to filter.
3. Red → fix the root cause. Never loosen a warning, a tidy check or a test.
4. Exercise the real path too: `bin/dev` with a real input and the recorded-provider fixtures. Report what you saw.
5. Stop everything you started. `git status` is clean apart from your change.
