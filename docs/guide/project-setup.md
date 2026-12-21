# Project setup

lol works in any project as it is. What you write down saves it from guessing.

## Your rules
lol reads the instruction files of other coding agents too: `CLAUDE.md`, `AGENTS.md`, `GEMINI.md`, `.cursor/rules`, `.github/copilot-instructions.md` and [more](../idea/08-prompts-and-skills.md#instructions-always-in-context). You don't have to convert anything.

If there is none, `/init` writes a `CLAUDE.md` from what it finds in the project: versions, commands, layout, conventions. It corrects an existing file instead of replacing it. In an empty directory, `/init <your idea>` starts a new project.

What helps most in that file:

- the exact commands to set up, test and check everything;
- what must not be touched;
- how you ship: branch names, who approves, whether to merge.

Rules for all your projects go into `~/.lol/AGENTS.md`. `~/.claude/CLAUDE.md` is read as well.

## Your commands
A text you type often can become a command. Put it into a Markdown file, here `.claude/commands/prices.md`:
```
---
description: Check prices
argument-hint: <file>
---
Check the prices in $ARGUMENTS.
```
Then type `/prices data/2026.csv`. Tab completes the name. Commands written for opencode, Gemini CLI, Cursor and Codex work as well.

lol's own commands are never replaced. A file named like one of them, such as `feature.md` or `planx.md`, is your local version: type `/lfeature`, `/lplanx`, `/lgoal` or `/linit` (`l` for local). `/feature` stays lol's; to give it your repo's gate, write the command into `CLAUDE.md`.

## Skills and agents
A **skill** is a longer procedure that the model loads when it fits: `.claude/skills/release/SKILL.md`. Its description says when to use it. You can also start it by name: `/release`.
```
---
name: release
description: Release the shop. Use for "release".
---
1. make test
```
An **agent** is a role for a helper: `.claude/agents/<name>.md`. Details and formats: [what lol loads](../idea/08-prompts-and-skills.md).

## MCP servers
List them in `.mcp.json` in the project, or in `~/.lol/mcp.json` for all projects. The format is the one Claude Code uses:
```json
{
  "mcpServers": {
    "stock": { "command": "python3", "args": ["stock_server.py"] },
    "docs": { "type": "http", "url": "https://mcp.example.com/mcp" }
  }
}
```
```
❯ /mcp
  docs: not connected
  stock: not connected
```
That is normal: lol connects to a server when the model first needs it. A changed file takes effect at lol's next step, also in the middle of a task.

If `/mcp` says `no MCP server configured` although the file is there, the file is probably not valid JSON. The [log](trouble.md#the-log) names it:
```
warn mcp: /home/me/shop/.mcp.json: not JSON: syntax error
```

## Changing them while lol runs
No restart: lol notices what you edit.

- A new or changed command works on your next line, and Tab shows it.
- Your rules (`CLAUDE.md`, `AGENTS.md`, …), skills and `~/.lol/config.toml` count from your next message. If you edit a rules file while lol works, it is told at its next step, and keeps to the new text.
- An agent file counts for the next helper lol starts.
- MCP servers in `.mcp.json` count from lol's next step.

A `config.toml` that does not parse changes nothing; lol says so once:
```
/home/me/.lol/config.toml:4:1: unknown key "model" in [work] — only url and key are read: lol goes on with the config it read before
```

## What lol puts into your project
- `tmp/lol/`, only if the project has a `tmp/` directory: logs and downloads. Otherwise they go to `~/.cache/lol/`. Files older than 7 days are deleted.
- `.claude/worktrees/`, only with `lol -w` or when a run needs a second branch.

Outside it: one-off scripts and temp files go in the session's scratchpad, `/tmp/lol-<uid>/scratchpad/<hash>-<session>-XXXXXX/` (always the system temp dir, never `TMPDIR`), a new one each time lol opens the session, private to you and deleted when lol exits. When `lol-<uid>` is a symlink or another user's, or the system temp dir is not root's and sticky, there is none (lol logs why). A directory you mount inside it is never emptied. Anything worth keeping goes in the repo or `tmp/lol/`.

git does not see either: lol adds both to `.git/info/exclude`; `/init` also writes them into your `.gitignore`, for your teammates.

A big task also commits its plan to `docs/plans/` ([Big tasks](big-tasks.md#what-happens-then)).
