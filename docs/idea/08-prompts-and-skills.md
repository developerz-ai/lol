# 08 — Prompts, skills, and what lol loads from a repo

## Built-in prompts (embedded in the binary, from `prompts/`)
| File | Used for |
|---|---|
| [`prompts/system.md`](../../prompts/system.md) | every main session: autonomy, done-means, root cause, how to work, git, hygiene, subagents, report shape |
| [`prompts/commands/feature.md`](../../prompts/commands/feature.md) | `/feature`: idea → merged, with the judge loop |
| [`prompts/commands/planx.md`](../../prompts/commands/planx.md) | `/planx`: plan dir + status.yml |
| [`prompts/commands/init.md`](../../prompts/commands/init.md) | `/init`: new project vs existing project |
| [`prompts/subagent.md`](../../prompts/subagent.md) | every `task` brief wrapper |
| [`prompts/judge.md`](../../prompts/judge.md) | the "is it done" check after each turn in `/feature` / `-p` |
| [`prompts/compact.md`](../../prompts/compact.md) | compaction summary (same fields as status.yml) |
| [`prompts/pulse.md`](../../prompts/pulse.md) | the ~10-minute progress pulse: done · now · next · ETA · PRs ([10](10-ui.md)) |

Where it comes from: the owner's doctrine (75 rules mined from ~9k real prompts, 166 feedback memories, ~90 `/feature` variants) plus the best passages of 8 open agents ([14](14-inspirations.md), [../research/coding-agents.md](../research/coding-agents.md)).

Prompt rules:
- Provider-neutral: never "you are <vendor model>". The model id goes in the Environment block (some models reason less when they don't know what they are).
- Per-model add-ons, small: `prompts/models/<family>.md` appended when the family needs it (e.g. apply_patch for GPT-family, tool-call discipline for weaker open models). Strong models get less prompt, not more.
- A tool's guidance lives in its tool description, and only loaded tools are described.
- Each rule carries its reason in a few words; no pressure framing, no emojis.

## What lol imports from any repo (and only this)
| Kind | Looked up (nearest wins, all merged where listed) | Becomes |
|---|---|---|
| **Root instructions** | from git root down to cwd, per dir the first of `AGENTS.override.md`, `AGENTS.md`, `CLAUDE.md`, `.claude/CLAUDE.md`; plus `CLAUDE.local.md`; user level `~/.lol/AGENTS.md`, `~/.claude/CLAUDE.md` | the Project instructions block; subdir files load lazily when a tool first touches that dir |
| **Commands** | `.claude/commands/**/*.md`, `.opencode/command/*.md`, `~/.claude/commands/`, `~/.lol/commands/` | `/name` in the REPL; frontmatter `description`, `argument-hint` used; `$ARGUMENTS` / `$1…` substituted. A repo's `planx.md`/`feature.md`/`init.md` overrides the built-in |
| **Subagents** | `.claude/agents/*.md`, `.opencode/agent/*.md`, `~/.claude/agents/`, `~/.lol/agents/` | a named role for `task {"role": "<name>"}`: its body is the subagent's prompt (wrapped by `prompts/subagent.md`); frontmatter `model` maps through lol aliases, `tools` narrows the tool set, `description` goes in the roster the coordinator sees |
| **Skills** | `.claude/skills/*/SKILL.md`, `.agents/skills/`, `.opencode/skill/`, `~/.claude/skills/`, `~/.lol/skills/`, then lol's built-ins | name + description in the skills index; full body loaded by the `skill` tool on demand |
| **MCP servers** | `.mcp.json`, `~/.lol/config.toml [mcp]` | `mcp__server__tool` tools |

**Ignored on purpose:** `settings.json` / `settings.local.json`, permissions and allow-lists, hooks, output styles, statusline scripts, plugin manifests. lol has no equivalent of any of them ([00](00-thesis.md) § Not building).

## Built-in skills (`skills/`, embedded)
| Skill | Trigger |
|---|---|
| [root-cause](../../skills/root-cause/SKILL.md) | any bug, failing run, flaky test |
| [verify](../../skills/verify/SKILL.md) | before any "done" |
| [pr-land](../../skills/pr-land/SKILL.md) | merge it, red CI, review threads |
| [deep-dive](../../skills/deep-dive/SKILL.md) | bug sweep, audit |
| [hive](../../skills/hive/SKILL.md) | "use up to N subagents", big path-separable work |
| [hygiene](../../skills/hygiene/SKILL.md) | clean up; end of every run |
| [status-report](../../skills/status-report/SKILL.md) | "how many PRs left", "all done?" |
| [ops-safe](../../skills/ops-safe/SKILL.md) | migrations, backfills, prod data, infra |
| [distill](../../skills/distill/SKILL.md) | research prior art, "steal ideas", new-project setup |
| [review](../../skills/review/SKILL.md) | review a diff/PR |

A repo skill with the same name overrides the built-in.

## Limits
Frontmatter fields beyond `name`, `description`, `argument-hint`, `model`, `tools` are ignored. `allowed-tools` in commands is ignored (yolo: every tool is allowed).
