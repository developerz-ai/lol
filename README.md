<h1 align="center">lol</h1>

<p align="center"><strong>One line in. Merged pull requests out.</strong><br>
A coding agent for the terminal that works without you: it plans, builds, tests, ships, and tells you what it did.<br>
No permission prompts. If only you can decide something, it asks before its first change, then never again.</p>

<p align="center">
<a href="https://github.com/developerz-ai/lol/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/developerz-ai/lol/actions/workflows/ci.yml/badge.svg"></a>
<img alt="C++23" src="https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus">
<a href="LICENSE"><img alt="MIT" src="https://img.shields.io/badge/license-MIT-blue.svg"></a>
</p>

> **Status `As of 2026-12-23`:** v1.2.1 is the latest release, on Linux x86_64 and aarch64. What it doesn't do yet: [known limits](docs/idea/00-thesis.md#limits) · [roadmap](docs/idea/13-roadmap.md).

## Install
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh   # checks the signature (OpenSSL 3), then runs lol init
lol "add discount codes to the checkout"                          # in any repo
```
A key in `ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, `OPENROUTER_API_KEY` or `ZAI_API_KEY` is all the setup it needs. `lol init` adds any other OpenAI- or Anthropic-compatible URL, a router or a local server too.

**It has your rights**: it runs commands, pushes and merges as you, with no sandbox and no undo. Commit first, and read [what that means](SECURITY.md).

**[The guide](docs/guide/README.md)**: [first task](docs/guide/start.md) · [big tasks](docs/guide/big-tasks.md) · [when you walk away](docs/guide/long-runs.md) · [models and cost](docs/guide/models-and-cost.md) · [when something goes wrong](docs/guide/trouble.md)

## What it does with your line
- **A small fix:** does it, tests it, ships it.
- **A big goal:** writes a plan to `docs/plans/`, merges it as its own PR, then builds it part by part, with up to 4 workers at a time by default, each on its own files.
- **A program of many large PRs:** one PR in flight per worktree, each with its own worker and proof. A run of three PRs of about 20k changed lines each, through 10 summaries of its history, is a test in the gate ([`tests/e2e/scale_test.cpp`](tests/e2e/scale_test.cpp), scripted model); `bin/soak` runs the same at 100k lines each, by hand.

It ends when a judge finds proof for every item: a command that ran, and its exit code. An outage, a cut reply, a usage limit or a restart doesn't end it. With a GitHub remote it goes to the merge, through CI and review; without one, to a commit.

```
 build ━━━░░░░░░ ── ship ○   ETA 1m–4m · 56.4k tok · ~$0.06 → ~<$1
 add discount codes and tax per countr… · claude-opus-5-5 + glm-5.4 · 1m · 1/3 done · subs 26.5k tok
 ● worker:discou…   work/glm-5.4[200k]   write test_discount.py                   20s  13.3k · 6 t/s
 ● worker:tax.py    work/glm-5.4[200k]   write test_tax.py                        20s  13.2k · 5 t/s
```
All there is to watch: the stage, the task, one row per agent. (From a run on a demo project with a scripted model.) The terminal title shows the same, so 40 windows stay readable.

## Five commands
| | |
|---|---|
| *(plain text)* | the goal: plan if it is big, build, verify, ship |
| `/planx` | stop after the plan, so you can read it |
| `/feature` | build without a separate plan, or build a plan's directory |
| `/init` | set up a repo for lol |
| `/resume` | go on with an earlier session (`lol -c` from the shell) |
| `/model` | pick the model, in words: `/model opus` |

Plain words work too: "use planx", "with 4 agents", "workers on deepseek". In scripts, `lol -p "…"` runs one task and exits 0 when it is done and verified ([scripts](docs/guide/scripts.md), [CI](docs/guide/ci.md)).

## Works with what you have
- **Your providers, mixed.** Model names come live from each one. A strong model plans, a cheaper one builds, another family judges, when your providers have them ([who runs on what](docs/guide/models-and-cost.md#who-runs-on-what)).
- **Your repo.** Reads the instructions, commands, subagents, skills and MCP servers of Claude Code, Codex, opencode, Cursor, Gemini & co. Its own state is `.claude/`, never a `.lol/` dir.
- **Your scripts.** Flags, exit codes, `--json` events, config keys and `lol.db` upgrades only break in a major version ([decision 014](docs/decisions/014-v1-stability.md)).

## Measured
By `bench/run.sh` on the static v1.0.0 binary, 2026-12-19 ([`bench/baseline.json`](bench/baseline.json), [`bench/budgets.json`](bench/budgets.json)):

| | measured | budget |
|---|---|---|
| `lol -v` | 4.4 ms | 5 ms |
| idle REPL | 14.3 MiB | 25 MiB |
| six subagents streaming, with the programs lol starts | 56.2 MiB | 80 MiB |
| binary, one static file | 16.3 MiB | 18 MiB |
| first token | 31.9 ms | 10 ms, missed |

On real models: 5 small tasks on real repos, 5 passed without a message from a person, for $2.34 in all, one run each on GLM 5.1 ([record, 2026-12-16](evals/results/2026-12-16-lol-live-glm-5.1.md)). The comparison with Claude Code is built, not run.

## Build from source
```bash
bin/setup && bin/check      # Linux, GCC 14+ or Clang 19+, CMake 3.28+, Ninja, Bun
```
Design: [`docs/idea/`](docs/idea/README.md) · prompts: [`prompts/`](prompts/) · skills: [`skills/`](skills/). Found a bug? `/bug` (or `lol bug`) writes a report without your code or prompts; you look at it and send it.

## License
[MIT](LICENSE)
