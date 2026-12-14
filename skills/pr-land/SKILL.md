---
name: pr-land
description: Get a PR from open to merged. Use for "merge it", "land the PRs", a PR URL, red CI, review threads.
---
1. `pr_status` → verdict. Pending → `pr_wait` (background; you are woken on the verdict). Never poll.
2. `failing` → `ci_logs`, fix the cause on the branch, push, `pr_wait` again.
3. Behind base: merge the base branch in. Never force-push, never rebase a shared branch.
4. `threads` → `pr_threads`; check each claim against the code; fix it or answer with evidence (file:line or commit); answer them all in one `pr_reply` batch (resolve on). Bot reviews: same, one batch.
5. After ~3 rounds with green CI and nothing critical (correctness, security, data loss): merge, list leftovers in Next.
6. `green` → `pr_merge` (squash, the verified head). Refused for policy only with green checks → `admin: true` when CLAUDE.md or the user allows it; otherwise report the block.
7. `git switch <default> && git pull && git fetch --prune`; confirm the deploy if the repo deploys on merge.
