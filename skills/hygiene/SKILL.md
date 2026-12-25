---
name: hygiene
description: Leave a repo clean. Use for "clean up", "git status shows changes", leftover worktrees, branches or processes.
---
1. "Clean up this repo" means the repo itself, not only leftovers. Run every check it defines (lint, format, types, hooks, tests: `tox.ini`, `.pre-commit-config.yaml`, Makefile, package scripts, CI), make each green, then remove dead code, stale files and unused dependencies. Its done-when is those commands, because "clean" is what the repo's own rules say. Asked only about leftovers → start at 2.
2. `git status --ignored`: your real work → committed into a PR when it is to ship, else reported; scratch, probes, debug logs and build output this run made, ignored ones too → deleted. Anything this run didn't make is the user's and stays as it is; when they ask in their own words for it to go, it goes.
3. Worktrees: `git worktree list`; remove your merged ones under `.claude/worktrees/` (push any unpushed commit first; uncommitted changes in one you didn't make keep it); never leave copies beside the repo.
4. Branches: delete the merged ones you made; `git fetch --prune`.
5. Ignore rules: lol's own state (`tmp/lol/`, `.claude/worktrees/`) goes in the exclude file (`git rev-parse --git-path info/exclude`; `.git` is a file inside a linked worktree); new build output the change created gets its `.gitignore` line in its PR.
6. Root clutter from the run → deleted or moved under `tmp/lol/`. Tool caches under `tmp/`, not root dotdirs.
7. Processes: kill dev servers, watchers, containers you started.
8. Red default branch or a flaky test you saw → in a run, fix it in its own PR (or Next if out of scope); else tell the user.
9. Stale PRs/issues you opened that are obsolete → close with a reason.
