# 09 — judge and evidence at scale (wave C)

Depends on: wave B merged. Owns:
- `src/lol/agent/{judge,run}.*`
- `src/lol/app/{command,shell,run_facts}.*`
- `src/lol/app/session.cpp` (wave C owner)
- `prompts/judge.md`
- `tests/agent_judge_*`, `tests/agent_run_*`

## Steps
1. **Truncation is visible.** `ShellResult` gains `truncated` (`app/command.hpp:16`, `app/shell.cpp:42`). Every caller that hashes or scans output fails closed or says so.
2. **Diff fingerprint.**
   - Hash `git diff --raw -z <start>` (blob oids) instead of the whole diff, which is capped at 4 MiB (`judge.cpp:636-639`).
   - Fingerprint the full numstat, not the 200 rows shown.
   - An entry with a null destination oid is handled by its status:
     - A deletion (`D`) keeps its raw record as is.
     - Any other status, for a path that still exists, is hashed from its working-tree content with `git hash-object --stdin-paths`, so an edit that keeps the line count still counts as progress.
   - Test: deleting a tracked file changes the fingerprint and runs no hash of a missing path.
3. **Gate-loosening scan per file.** The scan in `session.cpp:277-287` runs per file over `git diff -U0`, streamed, with no cap. Bound the size of its report section (`:304-310`).
4. **The run's own PR ledger.**
   - Fields: number, base, head sha, gate command and exit, CI verdict, review round, merged-at, dependents.
   - It lives in `run_json` (`run_facts.cpp:123-134`) and is filled from `pr_write create` and `pr` results.
   - The judge queries exactly these PRs, not `--author @me --limit 10` (`judge.cpp:700`).
   - Project their states to `number/state/merged/failing checks` and cap the bytes.
5. **Proof records.** Each done-when item keeps the tool call that proved it. This survives the 80-call / 24 KB evidence window (`judge.hpp:86-87`), so a 20-PR run can reach `met`.
6. **Evidence for a big diff.**
   - The top N files by churn, a per-directory rollup of the rest, the ratio of test files, and the gate's exit on the head sha.
   - Above 2k changed lines, `met` requires a review artifact. This slice defines it and produces it:
     - The ledger entry of each PR gets `reviews: [{head_sha, reviewer_model, findings, open}]`.
     - `run_facts` writes it when a `task {role: "review"}` whose brief names the PR ends.
     - The judge accepts it only for the PR's current head sha with `open: 0`.
   - Slice 12's prompts tell the model when to spawn reviewers. The gate does not depend on slice 12 to work.
7. **Robust judge.**
   - A cut or failed judge reply is retried with backoff and never fails the run (`run.cpp:234-252`).
   - `waits` resets whenever the fingerprint shows progress (`run.cpp:175-178`).
8. **Memory.** `CommandLog::records_` becomes a ring of the last 400 records (`judge.cpp:375`).

## Tests
- `ctest -R 'judge|run_|ledger'`. Fixtures: a 10 MB diff, 25 PRs, and a cut judge reply.

## Done when
- A recorded-provider e2e with 12 merged PRs reaches `met`.
- A 10 MB diff whose late file changes counts as progress.
- Two unstaged replacements in that late file, each keeping the same line count, each change the fingerprint.
- Above 2k lines, a review artifact for an old head sha does not satisfy the gate.
- `bin/check src/lol/agent/judge.cpp src/lol/app`.
