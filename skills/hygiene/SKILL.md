---
name: hygiene
description: Leave a repo clean. Use for "clean up", "squeaky clean", "git status shows changes", and at the end of every run.
---
1. `git status`: real work → committed into a PR (or reported); scratch, probes, debug logs → deleted.
2. Worktrees: `git worktree list`; remove merged ones under `.claude/worktrees/` (push any unpushed commit first); never leave copies beside the repo.
3. Branches: delete merged local branches; `git fetch --prune`.
4. Root clutter → `tmp/` or deleted; make `.gitignore` cover it. Tool caches under `tmp/`, not root dotdirs.
5. Processes: kill dev servers, watchers, containers you started.
6. Red default branch or a flaky test you saw → fix in its own PR (or Next if out of scope).
7. Stale PRs/issues you opened that are obsolete → close with a reason.
