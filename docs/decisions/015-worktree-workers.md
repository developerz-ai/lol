# 015 — Worktree workers, one PR each, spawned only by main

**Context.** The hive was one level deep: main spawns every agent, every agent works in the one checkout, and main owns git ([05](../idea/05-subagents.md)). That holds for one PR. A program of many PRs (plan 2026/12/18/101 § 11) sometimes needs a second branch live at the same time, and one checkout has only one branch checked out. The fixed width cap of 6 was set for one laptop, not for the machine lol runs on.

**Decision.**
- **Only main spawns.** Workers never get `task`; a worker that calls it is told to ask main by mail (`send {to: "main"}`). There is no lead role and no depth 2: two levels, main → workers, are enough, and one place sees every agent, so no two hold one file and the width holds.
- **One checkout is the default.** Workers on disjoint file sets share one branch, exactly as before.
- **A worktree is the exception**, for when a second branch must be live at the same time:
  1. two independent PRs in flight at once, each needing its own branch
  2. a stacked PR built while its base is still in CI or review
  3. a long build or test of one branch while another branch is being edited (build dirs would clash)
  4. a throwaway experiment to discard

  Not for a single PR, parallel work on disjoint files, read-only exploration, or PRs one after another. Why: each worktree costs a full build dir, disk and a cold build (the shared ccache softens it, nothing removes it).
- **`task {worktree: "<name>"}`** (optional, default none) runs a worker in `<repo>/.claude/worktrees/<name>` on `lol/<name>`, created or joined as `lol -w` does it ([06](../idea/06-worktrees-and-queues.md)). That worker owns its PR end to end: build, gate, push, review, land. Git is allowed to it inside its worktree only. Its claim, its post-run audit and its evidence are keyed to the worktree: the claim is stored under `.claude/worktrees/<name>/`, so it never meets a claim in the checkout or in another worktree.
- **Its report is the PR's ledger line** (`#12 merged base=main head=… gate=…→0 ci=green`) plus its status line, not its story: main keeps one line per PR.
- **Live worktrees are capped** at one per heavy slot, between 2 and 4; past the cap the spawn is refused with the names of the live ones. A worktree worker that ran with no other branch in flight gets a note in its report that the worktree was not needed (a hint, not a refusal).
- **Merged worktrees are pruned** only when merged, pushed, unlocked, with no process inside, and holding nothing but regenerable files; moved to `.claude/worktrees/.trash/`, whole. lol deletes none (v1.2): no check made beforehand rules out a write a moment later, so the log names each and the user removes it ([06](../idea/06-worktrees-and-queues.md) § Removal).
- **When a PR merges**, its base is merged (never rebased: no force-push) into every worktree stacked on it, and that worker, else main, is told to push.
- **The default width follows the machine:** `clamp(cores / 2 + 2 × heavy slots, 6, 32)`. `--width` still caps it.

**Why not the alternatives.**
- *A lead role that spawns its own workers (depth 2):* more concepts, a second coordinator to brief and to watch, and a width that two levels share. Main fanning out worktree workers covers "many PRs in flight" with nothing new.
- *A worktree per worker:* [06](../idea/06-worktrees-and-queues.md) keeps its rule: workers share one tree on disjoint files. A worktree is only for a second branch in flight.
- *A new flag or command:* `worktree` is a parameter of `task` ([009](009-few-parameterized-tools.md)); a user types nothing new.

**Consequences.**
- A run can keep up to the cap of PRs in flight, each in its own worktree, each landed by its own worker; stacked PRs are sequenced by main.
- A worker that needs more hands or a file it does not own asks main by mail; main reassigns.

2026-12-18

**Amended 2026-12-23 (v1.3): the trash empties itself.** "lol deletes none" above left one build dir per merged worktree to the user, gigabytes each. What it says of a check made beforehand still holds, so there is none: a day after the move each file is looked at right before its own unlink, and goes only when its bytes are in the commit its branch holds, or when what makes it again is known and nobody has written it since the move. Directories go only when empty, no branch is deleted, and whatever is left stays and is named ([06](../idea/06-worktrees-and-queues.md) § Removal).
