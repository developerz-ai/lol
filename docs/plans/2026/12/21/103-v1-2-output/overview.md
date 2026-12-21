# 103 — v1.2: more shipped per run, less to look at

**Goal (owner, 2026-12-21):** "the best coding CLI, all areas, focused on output": every area of lol made better at turning one ask into finished work, and at saying so in one glance.

**Context.** v1.1.0 is out. The problems are the open items of [`docs/idea/00-thesis.md` § Limits](../../../../../idea/00-thesis.md#limits), the rows [plan 101's findings](../../20/101-v1-1-rock-solid/findings/) left open, and what running lol on real work shows ([findings/dogfood.md](findings/dogfood.md)). Runs beside plan [102](../102-fast-ci-and-dev/overview.md), which makes the gate and the inner loop fast and lands first.

## PRs
| PR | What | Seats | Where |
|---|---|---|---|
| 102 | fast CI and dev loop | 6 | `.claude/worktrees/fast-ci`, branch `ci/fast-ci-dev` |
| 103 | [01-product.md](01-product.md): all of `src/`, prompts, skills, evals, docs, site, release | 14 | the main checkout, branch `feat/v1-2-output` |

## Decisions
- **Two big PRs, not twenty.** Each PR costs a full CI run and a review round; the seats' file sets are disjoint, so one integration serves them all.
- **102 merges first.** It cuts the time of every CI run and edit the product PR still needs.
- **A Limits item is closed or stays listed, with its number.** Never reworded into looking done.
- **No new command, flag or config key** without a decision record; five commands stay five.
- **Paid runs:** only the dogfood seat, at most $10 in all, on cheap models. The M7 and A/B runs stay the owner's call.

## Done when
- Every seat's rows are closed by a test that was seen red, or named as deferred with the reason.
- `heavy bin/check` green on the combined tree, CI green, every review thread answered and resolved, both PRs merged.
- § Limits, the guide and the README say what is true of the merged tree.
- v1.2.0 released, and `lol update` from 1.1.0 lands on it.

## Risks
- **Two branches, one spec:** both edit `docs/idea/00` and `12`. 103 merges `main` after 102 lands and re-reads both files.
- **Prompt changes are unmeasured** on real models: dry judge cases and renders guard the facts, not the taste.
- **Wide PR:** per-seat commits keep it reviewable and let one seat be reverted alone.
