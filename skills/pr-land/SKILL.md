---
name: pr-land
description: Get a PR, or every PR of a big task, from open to merged. Use for "merge it", "land the PRs", a PR URL, red CI, review threads.
---
1. `pr {}` → verdict (the current branch's PR; pass `pr` for another, and then pass the same `pr` to every call below, the merge included: without it each call means the current branch's PR, so you would wait on one PR and merge another). Pending → `pr {action:"wait"}` (background; you are woken on the verdict). Never poll: it burns turns and wakes nothing sooner.
2. `failing` → `pr {action:"logs"}`, fix the cause on the branch, push, `pr {action:"wait"}` again.
3. Behind base: merge the base branch in. Never force-push or rebase a shared branch: it rewrites commits others hold.
4. `threads` → `pr {action:"threads"}`; check each claim against the code; fix it or answer with evidence (file:line or commit); answer them all in one `pr_write {action:"reply"}` batch (resolve on: a thread you answered but left open still blocks the merge). Bot reviews: same, one batch.
5. After ~3 rounds with green CI and nothing critical (correctness, security, data loss): merge, list leftovers in Next.
6. `green` → `pr_write {action:"merge"}` (squash; it re-reads the status and merges only a fresh green on that exact head with every thread resolved). A protection refusal is a signal to fix, not to bypass: fix the failing check, answer or wait for the missing review. Never `admin: true` by default, because the review is the owner's gate. It only waives a bot review that `stalled` names as missing, and only when the user, told that, explicitly asks to merge without it: pass the `waiver:` line of the status they agreed to as `waiver`, and say in the report which review was skipped and why. Otherwise report the block.
7. `git switch <default> && git pull && git fetch --prune`; confirm the deploy if the repo deploys on merge.
8. A big task with several PRs: land them in dependency order; after each merge, merge the new base into the next branch and re-run its gate, because the base it was tested on is gone. Update `status.yml` per merge. The task is landed when every planned PR is merged, not the first.
