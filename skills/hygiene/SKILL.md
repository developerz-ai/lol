---
name: hygiene
description: Leave a repo clean. Use for "clean up", "squeaky clean", "git status shows changes", and at the end of every run.
---
1. `git status`: real work → committed into a PR (or reported); scratch, probes, debug logs → deleted.
2. Worktrees: `git worktree list`; remove merged ones under `.claude/worktrees/` (push any unpushed commit first); never leave copies beside the repo.
3. Branches: delete merged local branches; `git fetch --prune`.
4. Ignore rules: lol's own state (`tmp/lol/`, `.claude/worktrees/`) goes in `.git/info/exclude`, never a `.gitignore` diff, so the repo carries no tool footprint (`/init` is the exception: it writes them for teammates). Build or generated output the change created gets its `.gitignore` line in the same PR. Never `git add -f` an ignored path, and never commit secrets (`.env*`, keys).
5. Root clutter from the run → deleted or moved under `tmp/lol/`. Tool caches under `tmp/`, not root dotdirs.
6. Processes: kill dev servers, watchers, containers you started.
7. Red default branch or a flaky test you saw → fix in its own PR (or Next if out of scope).
8. Stale PRs/issues you opened that are obsolete → close with a reason.
