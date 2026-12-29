---
name: verify-change
description: "Use before every commit or PR in lol: prove the change with the repo's own gate, push, wait for CI and the review, answer both, merge."
---

# Verify a change in lol, and land it

What each script does is in its `-h`; what the exit codes mean is in `CLAUDE.md` § Commands. `bin/pr-wait` and what follows it print the command that goes on.

| When | Run |
|---|---|
| while you edit | `bin/test --changed` or `bin/test -R <name>`; for `scripts/`, `bun test ./<file>` |
| it builds | `bin/dev -p "…"` with a real input, and the recorded-provider fixtures: say what you saw |
| before the push | `bin/check <paths you touched>` (79 = pass), then `bin/revert-guard` |
| it needs another open PR | `bin/integrate <branches>`, before either merges |
| after the push | `bin/pr-wait <pr>`, one call. Never an `until gh pr checks …; sleep` loop: dozens of agents doing it burn the box and GitHub's quota |
| `pending` (exit 2) | the same call again, same head, no push |
| `failing` | `bin/ci-failures <pr>`. The change broke it: fix the cause, push. The runner or the network did: the `gh run rerun` line it prints, no push |
| `infra` | the jobs never ran: the same rerun lines, nothing to fix |
| `threads` | one round for all of them: `bin/pr-threads <pr> --split owners.json`, each owner fixes its findings and writes its replies (fixed how, or why not: a wrong finding is refuted, not obeyed), push, then the `bin/pr-reply` line the split printed. Replies alone need no push |
| `unmergeable` | conflicts: rebase onto `origin/main` |
| `stalled` | look at the Actions tab: no check registered, or one hangs |
| `green` | `bin/pr-merge <pr>`, never a raw `gh pr merge`: two PRs that are green alone can break `main` together, so it lands only a head that CI saw on top of `main`'s tip |

The scripts queue themselves through `heavy` ("queued Ns" in the summary is that wait, not the change's cost); `heavy bin/check` does not queue twice. Several agents in one checkout: one builds for all, see the fan-out rules in `.claude/commands/feature.md`.

## Red here and green in CI, or the other way round
- **The compiler.** The scripts take CI's GCC 14 where it is installed, else the nearest; CI builds with GCC 14 and Clang 19, at night with GCC 16 too. `bin/check <paths>` has the GCC nearest to 14 read your files too, by syntax alone: a warning that needs the optimizer (`maybe-uninitialized`) shows in a real build, `bin/ci gcc-14`.
- **A machine without a cache.** The whole gate compiles everything there, twice with a sanitizer, and GCC takes about twice Clang's time for it. `bin/check <paths>` is what a change needs before the push; CI grades the rest: the unit tests with both compilers, the end-to-end ones under Clang's ASan (GCC's only at night and in a run by hand). If it has to be the whole stage and the time is bounded: `CXX=clang++-19 bin/check --only asan`.
- **The machine.** `bin/check` has to pass on a bare box as well: no first process that collects the dead, `umask 077`, a login that is an ordinary word (`bin/check-public-tree` takes yours for a private name). The gate runs the scripts', the evals' and GCC's tests under the first two (`bareBox` in `scripts/lib/bare-box.ts`).

## Rules
1. The failing test first. One written after the change is run once without it and seen to fail: a green that was never red proves nothing.
2. A run that printed nothing is not a pass: look for the count of what ran, and the exit code of the program itself, not of the `tail` behind it.
3. Red → fix the root cause. Never loosen a warning, a tidy check or a test. A compiler's or a sanitizer's warning is a false alarm only once a minimal program has shown it: GCC 15's `may be used uninitialized` on `auto [a, b] = co_await …` looked like one and was a miscompile.
4. Run the gate once and read its log (`tmp/lol/check/last/`) rather than run it again to filter.
5. Stop everything you started. `git status` is clean apart from your change.
