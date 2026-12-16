# First live run of lol: 5 tasks, z-ai/glm-5.1

2026-12-16, lol built from `main` at 6d93112 (release preset). lol only; no comparison with another agent.

**5 of 5 tasks passed on the first try, with no human message, for $2.34.** One run per task, so this shows that lol can finish such tasks, not how often it does.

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

- The upstream fixes are public, so the model may have seen them in training.
- 5 of the 28 tasks, all small Python repos. No large repo, no other language, no pull request or CI work.

## Found on the way

| finding | effect |
|---|---|
| OpenRouter was probed as Anthropic-only, so models came back without prices and with ids like `anthropic/z-ai/glm-5.3[1m]` | `--max-cost` refused every model with a 1M context |
| `usage` events in `--json` had `cost_usd: null` | a script cannot read the cost; the cap itself worked |
| Asked to "reply with the word ok and nothing else", lol demanded its report sections, then its judge rejected them | 8 model calls for one word |

## Budgets

`bench/run.sh` on an 8-core AMD EPYC machine, Ubuntu 24.04, that was also running other builds. Two runs each; the RSS and first-token figures are for a warm start.

| metric | budget | static release binary | local release build |
|---|---|---|---|
| `lol -v` | 5 ms | **5.5** / 3.4 | 3.5 / 4.1 |
| stripped size | 15 MiB | 14.7 | **16.5** |
| idle RSS | 25 MiB | 21.1 / 20.6 | **43.5 / 43.5** |
| peak RSS, 6 subagents | 80 MiB | 58.0 / 56.7 | **82.2 / 80.1** |
| first token | 10 ms | **96 / 74** | **117 / 116** |

Bold is over budget. The static binary is what users install: the CI build of #44 (d091b48), which also caches the model list. It misses only the first-token budget. The local build (glibc, `main` at 71ebb49) is what `bench/run.sh` builds and what `bench/baseline.json` holds, so a plain `bench/run.sh` stays red until it meets the budgets too.

`bench/memory` on the local build of 6d93112: 17.8 MiB peak heap (massif) both idle and with 6 subagents, no definite leak.

## Tool selection

[2026-12-15-tool-selection-glm-5.3.md](2026-12-15-tool-selection-glm-5.3.md) ($0.04) used the tool names from before #38. Do not compare it with a run on the current tools.

## Left for the owner

The full comparison of lol and Claude Code, which costs more than this run's budget.
