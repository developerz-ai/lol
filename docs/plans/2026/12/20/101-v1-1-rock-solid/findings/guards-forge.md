# Findings: guards, secrets, GitHub

## Guards
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| GF4 P1 | `guards.cpp:228-240` (`&` ends a command), `:258-264`, `~1880` | `git commit -m x 2>&1` is refused, and the command it advises is `git commit -m 'fix: x' '2>'` → redirections are operators, not words | `2>&1`, `>/dev/null 2>&1`, `&>log`; `\| tail` is still refused, with advice that runs |
| GF8 P1 | `user_work.cpp:180-236`, `session.cpp:1887` | "Write clean code", "a DELETE endpoint", "reset password", "clear cache" in the ask switch off the protection of uncommitted work for the whole run; `git checkout -- . && git clean -fd` then destroys it (seen) → bulk commands (`reset --hard`, `checkout .`, `clean`, `stash`) need words that name the changes or the tree; before a waived loss, copy to `<scratch>/kept/` | the four sentences; "discard my changes" still waives |
| GF6 P1 | `guards.cpp:1396-1433` (`shapes`), `bash.cpp:349-420`, `config/scrub.cpp:26-39` | Stripe, Google, GitLab, npm and lol's own configured keys pass the commit and PR scans (a commit with four of them went through) → a "holds a configured key" check from the scrubber; one table of shapes with `scrub.cpp` | each shape; a configured key |
| GF7 P1 | `check_gh`, `session.cpp:128-146` (seat ui) | Enterprise, ssh alias or a remote not named origin: no `pr` tools, and `gh pr create` is refused too → allow a literal title with `--body-file`; detect by `gh repo view` | guard; table of remotes |
| GF9 P2 | `check_push` | A force-push of a worktree's branch is refused as main → HEAD of the directory the command runs in | both ways |
| GF10 P2 | `env_file` ~1130 | `.env.test`, AWS's example key, a PEM header in a string are "secrets", with no way out → by content unless newly added; PEM needs a body; skip `EXAMPLE` | each |
| GF13 P2 | `redirect_write` | `debug.go` or `test_app.py` at the root goes to scratch → never a source file with siblings there | root with `main.go` |
| GF15 P2 | `guards.cpp:527-557` (`check_poll`) | Any loop with a `sleep` is refused, in the background too, where the advice is to use the background: `until pg_isready; do sleep 1; done`, but also a bounded `for i in 1 2 3` → allowed in the background and for a `for` over a literal list; the refusal names `until` (seat process) and `curl --retry-connrefused` | all three |
| GF16-17 P3 | `scan_public_text`, `hides_commit`, `check_stash`, `check_push` | a URL route that starts like a home path is no home; `grep git commit` is no commit; `stash list` is harmless; `push --delete main` is not | each |

## GitHub
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| GF1 P1 | `merge.cpp:139-157` | A PR that merged but whose branch clean-up failed (base checked out in another worktree) is "not merged" → first, `MERGED` at the same head is success with the clean-up error as a note; then delete the remote branch in a call of its own, so the user's checkout never moves | fake exits 1, state MERGED |
| GF2 P1 | `merge.cpp:130-136` | Nothing merges on a base with a queue → no `--delete-branch`, no method, never `--admin` (it would jump the queue) | a fake that refuses the flag |
| GF3 P1 | `verdict.cpp:368-390,541-546` | A run that a newer one replaced keeps the PR red → newest per name, workflow and event | superseded; older green + newer red |
| GF5 P1 | `verdict.cpp:425`, `merge.cpp:97` | A repo with no CI at all never gets a verdict, so its PR waits for ever → a verdict of its own, `no_ci`, never `green`: told at once when the repo has no workflow, no check app and no required check. It is a diagnosis, not a proof: `merge` refuses it, also when the run's own gate passed, and the run ends with the open PR and the line "no CI here, so no verdict: the PR stays open; add a workflow and wait for green on its head". CI exists but reported nothing: not mergeable either, whatever GitHub's merge state says. 15 § 3b first | no CI at all → `no_ci` at once, and merge refuses it with a green local gate; workflows there, no results, CLEAN → refused; BLOCKED → refused |
| GF14 P2 | `ci_logs.cpp` `digest_log` | The first 300 error lines win, the real one is dropped → rank `##[error]` and `file:line`, keep the last | 900 noisy lines |
| GF12 P2 | `status.cpp` | `pr {}` can pick a fork's PR with the same branch name → same head repo, open first | fork first |
| GF11 P2 | `gh.cpp` `rate_limited` | "already exceeded" is missed → `rate limit` + `exceeded` | string |
| PS11 P2 | `threads.cpp:361`, `guards.cpp:620`, `forge/tools.cpp:202` | The tools advise what the prompt forbids → one rule, worded in seat prompts | reference lint (13) |
| TS17 P3 | `verdict.cpp` | "rebase and resolve" → merge the base in; a red status names `logs` | text |
