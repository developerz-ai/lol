# 08 — M7: lol against Claude Code

Depends on: waves B and C merged (it measures the finished product: reasoning, failover, scale work). Owns `evals/**`, `evals/tasks/4*` (new big-task fixtures).

## Steps
1. **A Claude Code runner** in `evals/harness.py`, beside the lol runner, with the same task setup:
   - empty `HOME` with a git identity
   - only the provider key set
   - the same `--max-cost`
   - Claude Code with `ANTHROPIC_BASE_URL` set to OpenRouter's Anthropic endpoint, the same model, and its goal-style loop
   
   Record human messages, checks met, minutes and cost.
2. **Tasks.** Freeze 20 of the 33 in `evals/tasks/` before the first result. Use a mix of bugfix, feature, test and lazy tasks, and commit the list first (as `evals/early.md` does).
3. **Run** one try per task per agent. The cap is $20 from the plan's eval budget (overview § Preflight). The harness checks what remains of the allocation before each run and passes the rest as `--max-cost`.
4. **Results** go in `evals/results/<date>-m7-<model>.md` and `.jsonl`, in the format of `2026-12-16-lol-live-glm-5.1.md`.

## Tests
- `bun test` / `python -I -m pytest evals/tests` for the new runner, with a fake `claude` binary.

## Done when
- The results file is committed.
- `13-roadmap.md` M7 is marked done if lol finishes more tasks with fewer human messages at no more than the cost; otherwise it gets the numbers and a next step.

## Big-task track (added for scale)
- Add 3 large tasks to `evals/tasks/`: a cross-repo rename across about 2k files, an API migration of more than 10k lines on a public repo pinned by SHA, and a two-PR program where PR B builds on PR A.
- Grade them by hidden checks plus "all PRs merged green, with no human message".
- Run lol only, capped at $10 from the plan's eval budget. Record wall time, compactions, judge rounds, PR count, and peak RSS from `bin/soak`-style sampling.
