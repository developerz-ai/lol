---
name: pr-land
description: Take a PR, or a stack of them, from open to merged. Use for "merge it", "land the PRs", a PR URL, red CI, review threads.
---
The loop: wait for CI → fix → reply short and resolve → wait again → merge → update the PRs stacked on it. Merge only when CI is green, every thread is answered and resolved, and what a person wrote outside threads has its answer. An open thread blocks the merge; for such a comment it only shows it once and then goes through, so that check is yours.

1. `pr {}` → the verdict on the current branch's PR. Another PR → pass its `pr` here and in every call below, the merge included, or you wait on one PR and merge another. Pending → `pr {action:"wait"}`.
2. `failing` → wait if the status says so (jobs run again), else `pr {action:"logs"}`, fix the cause on the branch, push, wait again. lol has already re-run by itself what never ran, hit an outage, or failed without naming a file of yours; what is red after that is real.
   `stalled` → a check never started or never ends: find out why (`gh run view`), fix it if it is the repo's workflow, else report the PR as open with the name of the check. Never cancel a run that waits for an approval: it may be the owner's deployment.
3. Behind base: merge the base branch in. Never force-push or rebase a shared branch: it rewrites commits others hold.
4. `threads` → `pr {action:"threads"}`.
   - Decide each finding on its merits against the code, an AI reviewer's too: reviewers are often wrong, and the code is the judge. Fix what needs code and push first, so a reply can name the commit.
   - Answer them all in one `pr_write {action:"reply", replies:[{thread_id, body}]}` call (50 at most, the rest in a second call), which also resolves them: an answered thread left open still blocks the merge. Each body is one or two lines, `fixed in <sha>: <what>` or `kept: <why>`, no essays and no thanks.
   - Only a thread whose last word is already yours gets the resolve-only form, `{thread_id}` with no body. One that a human re-opened or answered after you gets a new reply: they asked again, and a silent resolve hides the answer from them.
   - A big PR's threads come in pages, and a cut list ends with the exact next call: read every page before you count 0 unresolved, because the next page may hold the one that blocks.
   - What was said outside threads counts the same: the list ends with the comments that have no answer; answer each one a person wrote in the same call, its id as the `thread_id`. A bot's needs none: fix what is right in it, list the rest in the report.
5. `green` → `pr_write {action:"merge"}` (squash). It merges only a head that is green now and holds the base branch's tip, because two PRs green alone can break the base together. A rule that is neither a check nor a thread (a required approval nobody will give) → it merges as admin if the user has that right: name that rule in the report. Not `gh pr merge`: it looks at none of this. Not green, and it will not be → report the PR as open with the reason; only a line of the user's own, such as `merge #7 although it is red`, lets that pass, and then the same call merges it. Never wait for a reviewer that did not come and never spawn reviewers as a gate: nobody may be watching, and green with every comment answered is the bar. A change you judge risky can get a self-review: `task {role:"review"}` with the original request and the diff (`git diff <base>...HEAD`), not your summary.
6. `git switch <default> && git pull && git fetch --prune`; if the repo deploys on merge, look at the live result.
7. **Several PRs**: `status.yml` `prs:` is the stack ledger (number, base, depends_on, state); set an entry's `number:` when you open its PR, lol keeps the rest current. No plan → the same list goes into the todo. Land bottom-up: a PR merges only after everything in its `depends_on`, because its diff was built on theirs. After each merge, for every PR stacked on it:
   - the default branch is merged into its branch (lol does it in the worktree of an idle worker, who then pushes; a busy one is told to do it itself; elsewhere fetch and merge it yourself). Never rebase: that needs a force-push onto a branch its worker still holds;
   - its gate re-runs, it is pushed, then `pr {pr:<n>, action:"wait"}`: the base it was tested on is gone, so its old green proves nothing;
   - GitHub points it at the default branch, since the merge deleted the old base: check the status, then set its `base` in the ledger.
   The task is landed when every entry is merged, not the first.
