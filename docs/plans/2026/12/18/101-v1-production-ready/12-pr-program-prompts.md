# 12 — prompts and skills for a program of big PRs (wave C)

Depends on: wave B merged. Owns:
- `prompts/system.md`, `prompts/plan.md`, `prompts/commands/**`
- `skills/pr-land/**`, `skills/planx/**`, `skills/feature/**`
- `src/lol/app/plan_status.*` (new)
- `tests/app_plan_status_*`, `tests/prompts_*`

## Steps
1. **PR rules in `system.md:78`.** Replace "at most two in flight" with:
   - Size follows the work, from 100 lines to 100k.
   - Each PR is green and revertible on its own.
   - Independent PRs run in parallel through worktree leads (slice 11).
   - Dependent PRs are stacked.
   
   Each rule carries its why (prompts are product).
2. **`/planx` emits `prs:` in `status.yml`.** Each entry: slices, base, depends_on, gate, size estimate, split rule (`prompts/plan.md`, `prompts/commands/planx.md`).
3. **Mandatory review above 2k changed lines.**
   - Reviewers fan out per slice file set, on another model family where the staff has one.
   - Findings are a merge precondition, recorded in `status.yml` (`skills/pr-land/SKILL.md` step 6, `prompts/commands/feature.md` step 8).
4. **Stacks.** In `skills/pr-land`, a stack ledger: rebase dependents after each merge, and land bottom-up.
5. **lol writes `status.yml` itself.**
   - `app/plan_status.cpp` updates the mechanical fields on each PR event and judge round: slice status from the todo, PR numbers, evidence commands.
   - The model writes only the prose fields.
6. **Eval gate.** Before and after, run `evals/early.py` plus the lazy tasks, $5 from the plan's eval budget. Prompt changes ship only if scores are no lower (memory: lazy path, big tasks).

## Tests
- `ctest -R plan_status`. `bun test scripts` covers any embedded-prompt token budgets.

## Done when
- The tests above pass.
- The eval A/B is committed in `evals/results/`.
