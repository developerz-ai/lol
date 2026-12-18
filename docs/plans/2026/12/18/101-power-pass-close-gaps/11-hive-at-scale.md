# 11 — the hive for many huge PRs (wave C)

Depends on: wave B merged. Owns:
- `src/lol/agent/{subagents,ownership,mailbox}.*`
- `src/lol/app/worktree.*`
- `prompts/subagent.md`
- `tests/agent_subagents_*`, `tests/agent_ownership_*`, `tests/app_worktree_*`

## Steps
1. **`task` takes a worktree.**
   - A `worktree` (branch) argument creates or joins one under `.claude/worktrees/` (spec 06).
   - Ownership, the audit and the evidence are keyed per worktree.
   - This lets one run keep N independent PRs in flight (`subagents.cpp:39-66`).
2. **A `lead` role.**
   - A lead owns one PR or worktree and may spawn workers inside its own file set: depth 2, total width bounded.
   - A lead's report is the PR ledger line, not its transcript.
   - Write a decision record and the spec (`05-subagents.md`) first.
3. **Wider hive.** The width default scales with cores and heavy slots instead of a fixed 6 (`subagents.hpp:27`). `--width` still caps it.
4. **Members are evicted.** An idle finished member keeps a short report; its history is reloaded from `lol.db` on follow-up (`subagents.cpp:428`).
5. **Quiet audits.**
   - "Changed outside the set" leaves out other live members' claims and is capped at N plus a count (`subagents.cpp:576-608`).
   - A worker's slice check is accepted only if its command log shows the slice gate exited 0.
6. **Ownership.**
   - Real glob intersection, falling back to expanding against `git ls-files` (`ownership.cpp:31,175-190`).
   - A roster of thousands of paths is summarised by directory prefix.
7. **Worktree pruning** (spec: planned, `07-storage.md`).
   - Quarantine, then remove, a worktree whose branch is merged and that no live session lock holds.
   - When a dependent branch's base merges, rebase or merge the base into it.
8. **`prompts/subagent.md`.** Add a rule for lead and worktree workers: git is allowed only inside their own worktree.

## Tests
- `ctest -R 'subagents|ownership|worktree'`. Cases: two leads in two worktrees each land a PR; a glob claim `**/*.test.ts` against `src/**` is refused only on real overlap.

## Done when
- A recorded e2e: one ask, then 3 PRs in flight in 3 worktrees, all merged.
- RSS stays flat over 200 finished members.
