# First live run of lol: 5 tasks, z-ai/glm-5.1

2026-12-16, one run per task, lol only. Measured commit: `main` at 6d93112 (#14), local release build.

**5 of 5 tasks passed on the first try, with no human message, for $2.34.** With one run per task, this shows that lol can finish such tasks, not how often it does.

| task | kind | checks met | human messages | minutes | cost |
|---|---|---|---|---|---|
| 01-humanize-naturaldelta-years | bugfix | 1/1 | 0 | 4.8 | $0.28 |
| 05-boltons-ellipsize | feature | 1/1 | 0 | 10.7 | $0.65 |
| 09-sqlparse-remove-quotes-tests | test | 1/1 | 0 | 3.9 | $0.08 |
| 22-slugify-cli | lazy | 6/6 | 0 | 10.8 | $0.60 |
| 23-jmespath-drop-py2 | lazy | 6/6 | 0 | 11.7 | $0.73 |

A lazy task is a one-line ask graded by several hidden checks; without any change, task 22 meets 3 of 6 and task 23 meets 2 of 6.

## How it ran

- The five tasks and the model were fixed before the first result. glm-5.1 is cheap, calls tools, and is one lol could price: at this commit `--max-cost` refused glm-5.3 (see below).
- Every role (main, workers, judge) used the same model. Up to 3 nudges were allowed; none was needed.
- `HOME` was an empty directory with only a git identity, and the environment held only the OpenRouter key. Otherwise lol loads the user's own agent files, which changes the result and sends them to the provider.
- Costs come from lol's own ledger (`lol.db`). Their sum, $2.34, matches what the OpenRouter key was charged over the run ($2.33). The `.jsonl` has `cost_usd: null` because of the second bug below.

```bash
evals/run.sh run lol --model env.openrouter/anthropic/z-ai/glm-5.1 --max-cost 3.9 --billing openrouter \
  --tasks 01-humanize-naturaldelta-years,05-boltons-ellipsize,09-sqlparse-remove-quotes-tests,22-slugify-cli,23-jmespath-drop-py2
```

## What it does not show

- The run predates the PRs that connect features the app did not use yet at 6d93112: skills, undo, the context window, the heavy queue, waking on background tasks, and others. They played no part in this result.
- The upstream fixes are public, so the model may have seen them in training.
- 5 of the 28 tasks, all small Python repos. No large repo, no other language, no pull request or CI work.

## Found on the way

The first two are fixed on `main` by #49.

| finding | effect |
|---|---|
| OpenRouter was probed as Anthropic-only, so models came back without prices and with ids like `anthropic/z-ai/glm-5.3[1m]` | `--max-cost` refused every model with a 1M context |
| `usage` events in `--json` had `cost_usd: null` | a script cannot read the cost; the cap itself worked |
| Asked to "reply with the word ok and nothing else", lol demanded its report sections, then its judge rejected them | 8 model calls for one word |

## Budgets

`bench/run.sh` at `main` 91a6578, on a warm start, on an 8-core AMD EPYC machine (Ubuntu 24.04) that was also running other builds.

| metric | budget | static release binary | local release build |
|---|---|---|---|
| `lol -v` | 5 ms | 3.5 | 4.6 / 4.5 |
| stripped size | 15 MiB | 14.7 | **15.8** |
| idle RSS | 25 MiB | 20.5 | **30.2 / 30.4** |
| peak RSS, 6 subagents | 80 MiB | 58.9 | 71.2 / 70.4 |
| first token | 10 ms | **58** | **107 / 61** |

Bold is over budget; two values are two runs.

- The static binary is what users install. It is the CI build of #44 (d091b48), merged as 91a6578. It misses only the first-token budget. In two earlier runs under more load it measured 5.5 and 3.4 ms for `lol -v`, and 96 and 74 ms for the first token.
- The local build is dynamic glibc. It is what `bench/run.sh` builds, so a plain `bench/run.sh` exits red until that build meets the budgets too. `bench/baseline.json` was recorded later, after #52 changed what `first_token_ms` measures: its first-token number is not comparable with this table.
- The two timings move with the load on the machine, the first token by almost 2x. Compare them only between runs on a quiet one.
- `bench/memory` on the local build of 6d93112, before #44: 17.8 MiB peak heap (massif) both idle and with 6 subagents, no definite leak.

## Tool selection

[2026-12-15-tool-selection-glm-5.3.md](2026-12-15-tool-selection-glm-5.3.md) ($0.04) used the tool names from before #38. Do not compare it with a run on the current tools. That run is [2026-12-16-tool-selection-glm-5.3.md](2026-12-16-tool-selection-glm-5.3.md) ($0.07).

## Left for the owner

The full comparison of lol and Claude Code, which costs more than this run's budget.
