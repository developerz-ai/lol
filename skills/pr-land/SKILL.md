---
name: pr-land
description: Get a PR from open to merged. Use for "merge it", "land the PRs", a PR URL, red CI, review threads.
---
1. One bounded watcher in the background to a verdict (green / red / threads / unmergeable). No sleep loops.
2. Red: read the failed job's log (`gh run view --log-failed`), fix the cause on the branch, push, watch again.
3. Behind base: merge the base branch in. Never force-push, never rebase a shared branch.
4. Threads: check each claim against the code; fix it or answer with evidence (file:line or commit); resolve. Bot reviews: one summary reply.
5. After ~3 rounds with green CI and nothing critical (correctness, security, data loss): merge, list leftovers in Next.
6. Merge: `gh pr merge --squash --delete-branch` on the head you verified. A policy-only block with green checks → `--admin` is fine when the user has granted it in CLAUDE.md or memory; otherwise report the block.
7. `git switch <default> && git pull && git fetch --prune`; confirm the deploy if the repo deploys on merge.
