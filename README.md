<h1 align="center">lol</h1>

<p align="center"><strong>Life's too short to guide AIs.</strong><br>
The coding agent CLI for busy (and lazy) devs.<br>
Give it a goal. It plans, builds, verifies, ships, and tells you what it did. If it must ask, it asks once, at the start, then never again.</p>

<p align="center">
<a href="https://github.com/developerz-ai/lol/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/developerz-ai/lol/actions/workflows/ci.yml/badge.svg"></a>
<img alt="C++23" src="https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus">
<a href="LICENSE"><img alt="MIT" src="https://img.shields.io/badge/license-MIT-blue.svg"></a>
</p>

> **Status `As of 2026-12-16`:** v0.1, the first version that works end to end, on Linux x86_64 and aarch64. What it doesn't do yet: [known limits](docs/idea/00-thesis.md#limits) · [roadmap](docs/idea/13-roadmap.md).

## `/goal` your idea
```
❯ /goal a dashboard for my sales numbers
  spec → plan → plan PR merged → build with subagents → PRs merged → deployed → checked live
```
One run; if it must ask you something, it does so before it starts. Typing the idea without `/goal` works too. Small tasks go straight to building.

Overrides: `/planx` plan only · `/feature` build only · `/init` set up a repo · `/resume` latest 4 sessions · `/model` pick the model.

## Install
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
lol init        # providers: url + key, checked live
lol             # in any repo
```
The installer verifies the release signature, which needs OpenSSL 3 (`apk add openssl`, `apt-get install openssl`, `dnf install openssl`); without it, it installs nothing.

## Providers
```toml
# ~/.lol/config.toml — only where your tokens come from
[router]
url = "https://router.example.com"
key = "…"

[zai]
url = "https://api.z.ai/api/coding/paas/v4"
key = "$ZAI_API_KEY"
```
Model names come live from each provider. `/model opus` picks the model every role runs on. "using glm 5.4" changes the workers for one command. Auto staff, which plans, codes and checks on different models of the provider, is off by default: `LOL_AUTO_STAFF=1` turns it on.

## What you see
```
 spec ✓ ── plan ✓ ── merged ✓ ── build ━━━━━━░░░ ── ship ○   ETA ~40m · PRs 1/4 · 2.4M tok · ~$3.10 → ~$7
 /goal sales dashboard · opus + glm · 28m · ETA ~40m · PRs 1/4 · 6/9 done · 2.4M tok (subs 320k) · $3.10
 ● worker:src/api   edit src/api/sales.ts               12m   180k
 ● worker:src/web   bash bun test chart                  9m   140k
```
Like a flight map: stage, ETA, PRs merged of those opened, tokens and cost so far → at landing. Then results and decisions. Nothing else. The terminal title shows the same, so 40 windows stay readable.

## What it is
- **Yolo only.** No permissions, no prompts, no settings.
- **Never stops early.** A judge checks every done-when item with proof from the run.
- **Any provider, any mix.** OpenAI- or Anthropic-compatible.
- **Works with your repo as-is.** Reads Claude Code, Codex, opencode, Cursor, Gemini & co. instructions, commands, subagents, skills, MCP.
- **One C++23 binary.** Linux, ms startup, tens of MB, `lol update`.

**[How to use lol](docs/guide/README.md)**: first task, big tasks, models and cost, scripts, when something goes wrong.

Found a bug? `/bug` (or `lol bug` in the shell) writes a report without your code or prompts and links to a new issue; you look at it and send it.

Design: [`docs/idea/`](docs/idea/README.md) · prompts: [`prompts/`](prompts/) · skills: [`skills/`](skills/)

## Build from source
```bash
bin/setup && bin/check      # Linux, GCC 14+ or Clang 19+, CMake 3.28+, Ninja
```

## License
[MIT](LICENSE)
