---
name: hygiene
description: Leave a repo clean. Use for "clean up", "squeaky clean", "git status shows changes", and at the end of every run.
---
1. `git status`: your real work → committed into a PR (or reported); scratch, probes and debug logs this run made → deleted. Anything this run didn't make is the user's and stays as it is; what they ask in their own words to remove is moved to `kept/` in the scratch dir, not deleted, because git has no copy of it.
2. Worktrees: `git worktree list`; remove your merged ones under `.claude/worktrees/` (push any unpushed commit first; uncommitted changes in one you didn't make keep it); never leave copies beside the repo.
3. Branches: delete the merged ones you made; `git fetch --prune`.
4. Ignore rules: lol's own state (`tmp/lol/`, `.claude/worktrees/`) goes in the exclude file (`git rev-parse --git-path info/exclude`; `.git` is a file inside a linked worktree), never a `.gitignore` diff, so the repo carries no tool footprint (`/init` is the exception: it writes them for teammates). New untracked build output the change created gets its `.gitignore` line in the same PR; generated files the repo already tracks are regenerated and committed with their source. Never `git add -f` an ignored path, and never commit secrets (`.env*`, keys).
5. Root clutter from the run → deleted or moved under `tmp/lol/`. Tool caches under `tmp/`, not root dotdirs.
6. Processes: kill dev servers, watchers, containers you started.
7. Red default branch or a flaky test you saw → fix in its own PR (or Next if out of scope).
8. Stale PRs/issues you opened that are obsolete → close with a reason.
