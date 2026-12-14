<h1 align="center">lol</h1>

<p align="center"><strong>The coding agent CLI for busy devs.</strong><br>
Give it a goal. It plans, builds, verifies, ships, and tells you what it did. It never asks.</p>

<p align="center">
<a href="https://github.com/developerz-ai/lol/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/developerz-ai/lol/actions/workflows/ci.yml/badge.svg"></a>
<img alt="C++23" src="https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus">
<a href="LICENSE"><img alt="MIT" src="https://img.shields.io/badge/license-MIT-blue.svg"></a>
</p>

> **Status `As of 2026-12-14`: design + skeleton.** The design is complete in [`docs/idea/`](docs/idea/README.md). The binary builds and runs `lol -v` / `lol -h`; the agent itself is milestone M1 ([roadmap](docs/idea/13-roadmap.md)). Nothing below the quick start runs yet.

## Why
You run AI on many repos a day. You don't have time to answer it. Or you're new to coding with AI and don't know how to steer it yet: with lol you don't have to. Today's agents ask for permission per command, stop when the model ends its turn whether the work is done or not, and lock you into one vendor.

| | lol |
|---|---|
| Permissions | **None. Yolo is the only mode.** No prompts, no allow-lists, no settings file to tune |
| Stopping | `/feature` runs until a separate judge confirms every done-when item, with proof from this run |
| Providers | Any OpenAI- or Anthropic-compatible endpoint. Profiles → providers → models. **Mix two providers in one run** |
| Commands | Five: `/planx`, `/feature`, `/init`, `/resume`, `/model` |
| Your repo | Auto-detects every agent's files as-is: Claude Code, Codex, opencode, pi, Gemini, Qwen, Cursor, Copilot, Windsurf, Cline, Aider, Kiro (instructions, commands, subagents, skills, MCP) |
| Runtime | One static C++23 binary (Linux first). Milliseconds to start, tens of MB of RAM, `lol update` |
| Brain | A system prompt distilled from thousands of real daily agent runs + the best of 8 open agents |

## Quick start
```bash
git clone https://github.com/developerz-ai/lol && cd lol
bin/setup && bin/dev -v        # builds and prints the version (M0)
```
Release binaries and `curl | sh` install arrive with M6.

## How it will work
```bash
lol                                   # REPL in this repo
lol -p "fix the flaky auth test"      # headless: runs to done, prints the report
lol -m duo "/feature add rate limits" # a team: two models, two providers
git diff | lol -p "review this"
lol update
```
In the REPL:
```
/init            new dir → design docs, README, CLAUDE.md, .claude/ · existing repo → CLAUDE.md + .claude/ from the code
/planx <goal>    plan only → docs/plans/YYYY/MM/DD/1NN-slug/ (overview, slices, status.yml)
/feature <goal>  idea → merged PR, re-verified; keeps going until it's actually done
/resume          pick one of the latest 4 sessions here; an unfinished /feature picks up where it stopped
/model           pick profile → provider → model (persists); lol picks the subagents' models from it
```

### Providers: plug in every token source you have
```toml
# ~/.lol/config.toml
default = "work/router/claude-opus-5-5"

[aliases]
kimi = "work/router/moonshotai/kimi-k3"   # a router's OpenRouter account
glm  = "work/zai/glm-5.4"                 # z.ai direct

[teams.duo]
main   = "kimi"
worker = ["kimi", "glm"]                  # subagents round-robin across both
judge  = "glm"                            # a different model checks "done"

[profiles.work.providers.router]          # e.g. multi-ai-router: one URL, every account behind it
base_url = "https://router.example.com"
key      = "mar_live_…"
dialect  = "anthropic"

[profiles.work.providers.zai]
base_url = "https://api.z.ai/api/coding/paas/v4"
key_env  = "ZAI_API_KEY"
dialect  = "openai-chat"
```
Keys are scrubbed from every log, the session DB and anything lol prints.

### Browsers and other MCP servers: bring your own
lol fetches pages and searches the web on its own (batched, browser-like headers, DuckDuckGo with no key). For sites that need a real browser, add one; it's live on the next turn, no restart:
```
/mcp add playwright npx @playwright/mcp@latest
```
Any MCP server works the same way, or put it in `.mcp.json` like Claude Code. Details: [02-providers-and-profiles](docs/idea/02-providers-and-profiles.md).

### What you see
```
feature: rate limits │ duo kimi+glm │ 214k tok (subs 52k) │ $0.84 │ ETA ~6 min │ PRs 1/2 │ 3/5 done │ main
```
Total tokens, subagent tokens, cost, ETA, PRs, progress: the two-second glance ([10-ui](docs/idea/10-ui.md)). Every ~10 minutes a progress pulse says what's done, what's running, and the updated ETA.

One Linux box and one terminal is all it needs: export a provider key and run `lol`. Running 40 VS Code windows across 10 boxes instead? Same binary; each terminal title shows its run (`lol · treasury · ~25m · PRs 1/3`) and lol rings the bell when it's done ([18](docs/idea/18-fleet.md)).

## Design
| | |
|---|---|
| [Thesis](docs/idea/00-thesis.md) | yolo only, autonomy, done means verified |
| [Agent loop](docs/idea/03-agent-loop.md) | tools, context, compaction, the judge |
| [Commands](docs/idea/04-commands.md) | `/planx`, `/feature`, `/init`, `/resume`, `/model` |
| [Subagents](docs/idea/05-subagents-and-teams.md) | one checkout, file sets as locks, roles → models |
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
