<h1 align="center">lol</h1>

<p align="center"><strong>Life's too short to guide AIs.</strong><br>
The coding agent CLI for busy (and lazy) devs.<br>
Give it a goal. It plans, builds, verifies, ships, and tells you what it did. It never asks.</p>

<p align="center">
<a href="https://github.com/developerz-ai/lol/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/developerz-ai/lol/actions/workflows/ci.yml/badge.svg"></a>
<img alt="C++23" src="https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus">
<a href="LICENSE"><img alt="MIT" src="https://img.shields.io/badge/license-MIT-blue.svg"></a>
</p>

> **Status `As of 2026-12-14`: design + skeleton.** The design is complete in [`docs/idea/`](docs/idea/README.md). The binary builds and runs `lol -v` / `lol -h`; the agent itself is milestone M1 ([roadmap](docs/idea/13-roadmap.md)). Nothing below the quick start runs yet.

## `/goal` your idea. That's it.
```
❯ /goal a dashboard for my sales numbers
  1. spec     docs/idea/…, every decision made
  2. plan     docs/plans/…/ (preflight, slices, status.yml)
  3. merge    the spec + plan PR (docs only, merged on green)
  4. build    from main: subagents, the repo's gate, PRs
  5. ship     merged → deployed → checked live → one report
```
One run, no stops. No `/goal` needed either: typing the idea does the same. Small tasks skip straight to building; questions get answers, not changes.

## Why
You run AI on many repos a day. You don't have time to answer it. Or you're new to coding with AI and don't know how to steer it yet: with lol you don't have to. Today's agents ask for permission per command, stop when the model ends its turn whether the work is done or not, and lock you into one vendor.

| | lol |
|---|---|
| Permissions | **None. Yolo is the only mode.** No prompts, no allow-lists, no settings file to tune |
| Stopping | Runs until a separate judge confirms every done-when item with proof from this run: idea → spec → plan → merged → deployed |
| Providers | Any OpenAI- or Anthropic-compatible endpoint: `url` + `key`, model names read live. **Mix two providers in one run** |
| Commands | None needed: `/goal` (or just type it). Overrides: `/planx`, `/feature`, `/init`, `/resume`, `/model` |
| Your repo | Auto-detects every agent's files as-is: Claude Code, Codex, opencode, pi, Gemini, Qwen, Cursor, Copilot, Windsurf, Cline, Aider, Kiro (instructions, commands, subagents, skills, MCP) |
| Runtime | One static C++23 binary (Linux first). Milliseconds to start, tens of MB of RAM, `lol update` |
| Brain | A system prompt distilled from thousands of real daily agent runs + the best of 8 open agents |

## Install (from M6)
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
lol init        # add your providers: url + key, checked live; pick the default model
lol             # in any repo
```
Until the first release: build from source (below); `bin/dev -v` prints the version.

## How it will work
```bash
lol                                   # REPL in this repo
lol -p "fix the flaky auth test"      # headless: runs to done, prints the report
lol -m opus "/feature add rate limits using glm 5.4"   # opus orchestrates, glm workers
git diff | lol -p "review this"
lol update
```
Just type the goal, or only the idea: lol specs it, plans it, then builds, merges and deploys it in the same run. The commands are overrides:
```
/init            new dir → design docs, README, CLAUDE.md, .claude/ · existing repo → CLAUDE.md + .claude/ from the code
/planx <goal>    plan only → docs/plans/YYYY/MM/DD/1NN-slug/ (overview, slices, status.yml)
/feature <goal>  idea → merged PR, re-verified; keeps going until it's actually done
/resume          pick one of the latest 4 sessions here; an unfinished /feature picks up where it stopped
/model           pick profile → provider → model (persists); lol picks the subagents' models from it
```

### Providers: plug in every token source you have
```toml
# ~/.lol/config.toml — optional; only where your tokens come from
[mar]                                   # e.g. multi-ai-router: one URL, every account behind it
url = "https://router.example.com"
key = "mar_live_…"

[zai]
url = "https://api.z.ai/api/coding/paas/v4"
key = "$ZAI_API_KEY"
```
Model names are never configured: lol reads each provider's live model list, so `opus`, `glm 5.4` or `kimi k3` resolve to whatever is served today. Pick the main one with `/model`; lol staffs the subagents; say "using glm 5.4" to change the workers for one command.
Keys are scrubbed from every log, the session DB and anything lol prints.

### Browsers and other MCP servers: bring your own
lol fetches pages and searches the web on its own (batched, browser-like headers, DuckDuckGo with no key). For sites that need a real browser, add one; it's live on the next turn, no restart:
```
/mcp add playwright npx @playwright/mcp@latest
```
Any MCP server works the same way, or put it in `.mcp.json` like Claude Code. Details: [02-providers-and-profiles](docs/idea/02-providers-and-profiles.md).

### What you see
```
feature: rate limits │ opus + glm │ 214k tok (subs 52k) │ $0.84 │ ETA ~6 min │ PRs 1/2 │ 3/5 done │ main
```
Total tokens, subagent tokens, cost, ETA, PRs, progress: the two-second glance ([10-ui](docs/idea/10-ui.md)). Every ~10 minutes a progress pulse says what's done, what's running, and the updated ETA.

One Linux box and one terminal is all it needs: export a provider key and run `lol`. Running 40 VS Code windows across 10 boxes instead? Same binary; each terminal title shows its run (`lol · treasury · ~25m · PRs 1/3`) and lol rings the bell when it's done ([18](docs/idea/18-fleet.md)).

## Design
| | |
|---|---|
| [Thesis](docs/idea/00-thesis.md) | yolo only, autonomy, done means verified |
| [Agent loop](docs/idea/03-agent-loop.md) | tools, context, compaction, the judge |
| [Commands](docs/idea/04-commands.md) | `/planx`, `/feature`, `/init`, `/resume`, `/model` |
| [Subagents](docs/idea/05-subagents.md) | one checkout, file sets as locks, roles → models |
| [Worktrees and queues](docs/idea/06-worktrees-and-queues.md) | message queue, machine-wide heavy queue, run queue |
| [Hygiene](docs/idea/09-hygiene.md) | the only guards: keep repos clean |
| [Architecture](docs/idea/12-architecture.md) | C++23, Boost.Asio coroutines, arenas, RAII, budgets |
| [Inspirations](docs/idea/14-inspirations.md) | what we took from Claude Code, Codex, opencode, pi, crush, Gemini CLI, Kimi CLI, Qwen Code, Aider |

All docs: [docs/](docs/README.md). Built-in prompts: [prompts/](prompts/). Built-in skills: [skills/](skills/).

## Build from source
Linux. GCC 14+ or Clang 19+, CMake 3.28+, Ninja.
```bash
bin/setup        # toolchain check
bin/dev -v       # debug build + run
bin/check        # the gate: format, ASan+UBSan -Werror build, tests
```

## License
[MIT](LICENSE)
