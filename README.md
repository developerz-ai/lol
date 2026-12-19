<h1 align="center">lol</h1>

<p align="center"><strong>The coding agent CLI built for elite devs: it gets things done, fast, lean, good value per dollar, and with full access.</strong><br>
One terse ask, then you walk away. It runs unattended from the ask to merged pull requests, and tells you what it did.<br>
No permission prompts. If it must ask, it asks at the start, before it changes anything, then never again. In a script it stops and says what it needs.</p>

<p align="center">
<a href="https://github.com/developerz-ai/lol/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/developerz-ai/lol/actions/workflows/ci.yml/badge.svg"></a>
<img alt="C++23" src="https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus">
<a href="LICENSE"><img alt="MIT" src="https://img.shields.io/badge/license-MIT-blue.svg"></a>
</p>

> **Status `As of 2026-12-19`:** v1.0.0, on Linux x86_64 and aarch64. What it doesn't do yet: [known limits](docs/idea/00-thesis.md#limits) · [roadmap](docs/idea/13-roadmap.md).

## Install
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh   # verifies the signed release, then runs lol init
lol "add discount codes to the checkout"                          # in any repo
```
A key in `ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, `OPENROUTER_API_KEY` or `ZAI_API_KEY` is all the setup it needs; `lol init` adds any other OpenAI- or Anthropic-compatible URL, a local one too. Signature checks need OpenSSL 3: [Start](docs/guide/start.md).

## Why it is fast and efficient
Measured by `bench/run.sh` ([`bench/baseline.json`](bench/baseline.json), budgets in [`bench/budgets.json`](bench/budgets.json)):

| | measured | budget |
|---|---|---|
| `lol -v` | 4.5 ms | 5 ms |
| idle REPL | 23.4 MiB | 25 MiB |
| six subagents streaming | 67.8 MiB | 80 MiB |
| binary | one static file, about 16 MiB | 17 MiB |

The tools the model sees are few and parameterized, held to a byte budget in a test, because every step re-sends them ([decision 009](docs/decisions/009-few-parameterized-tools.md)). Independent tool calls run side by side; agents work in parallel on disjoint files.

## One ask, any size
Say what you want to be true, in one line. lol reads the code, docs, tests and issues for the rest, and takes the work to a merged pull request (or a commit, without a GitHub remote).

- **A small fix:** it does it, tests it, ships it.
- **A big goal:** it writes a plan to `docs/plans/`, merges the plan as its own PR, then builds it part by part, several agents at once on their own files. A run goes on through outages, cut replies and restarts ([long runs](docs/guide/long-runs.md)).
- **A program of many large PRs** from one ask: a PR in flight per worktree, each with its own worker and proof. A recorded run of three PRs of about 100k changed lines each, through repeated context compaction, is a test ([`tests/e2e/scale_test.cpp`](tests/e2e/scale_test.cpp), scripted model). The comparison with Claude Code on real models (M7) is built and dry-run, not yet run: see [known limits](docs/idea/00-thesis.md#limits).

A judge checks every done-when item against proof from the run (a command and its exit code) before it stops. The report ends with what really ran.

## What you see
```
 build ━━━━━━░░░ ── ship ○   ETA ~1m · 77.3k tok · ~$0.21 → ~<$1
 add discount and ta… · claude-opus-5-5 · 9s · ETA ~1m · 2/3 done · 77.3k tok (subs 19k) · $0.21
 ● worker:discou…   write test_discount.py                                          7s   9.5k
 ● worker:tax.py    write test_tax.py                                               7s   9.5k
```
Copied from a run on a demo project with a scripted model ([Big tasks](docs/guide/big-tasks.md)): the stage with time left and cost, the task, one row per agent. The terminal title shows the same, so 40 windows stay readable.

## Five commands
| | |
|---|---|
| *(plain text)* | the goal: plan if it is big, build, verify, ship |
| `/planx` | stop after the plan, so you can read it |
| `/feature` | build without a separate plan, or build a plan's directory |
| `/init` | set up a repo for lol |
| `/resume` | go on with one of the last sessions (`lol -c` from the shell) |
| `/model` | pick the model, in words: `/model opus` |

Scripts: `lol -p "…"` runs one task and exits (0 done and verified), `--json` streams events, `-w` works in a worktree. [Scripts](docs/guide/scripts.md).

## What it is
- **Yolo by design.** Full access to your shell, files, git and credentials, and no permission prompts, no settings for them ([decision 002](docs/decisions/002-yolo-only.md)). Guards stop an honest model's accidents: a key in a commit, your uncommitted work deleted. They are not a sandbox: what that means for you is in [SECURITY.md](SECURITY.md).
- **Any provider, any mix.** OpenAI- or Anthropic-compatible; model names come live from each provider.
- **Works with your repo as-is.** Reads Claude Code, Codex, opencode, Cursor, Gemini & co. instructions, commands, subagents, skills, MCP. Its own state is `.claude/`, never a `.lol/` dir.
- **One static C++23 binary**, no runtime to install, and `lol update`, signed ([security](SECURITY.md)).
- **A v1 promise.** From v1.0.0 the flags, exit codes, `--json` events, config keys, `lol.db` upgrades and the `.claude/` paths lol reads only break in a major version ([decision 014](docs/decisions/014-v1-stability.md)).

**[How to use lol](docs/guide/README.md)** · design: [`docs/idea/`](docs/idea/README.md) · prompts: [`prompts/`](prompts/) · skills: [`skills/`](skills/) · [security](SECURITY.md)

Found a bug? `/bug` (or `lol bug`) writes a report without your code or prompts and links to a new issue; you look at it and send it.

## Build from source
```bash
bin/setup && bin/check      # Linux, GCC 14+ or Clang 19+, CMake 3.28+, Ninja, Bun
```

## License
[MIT](LICENSE)
