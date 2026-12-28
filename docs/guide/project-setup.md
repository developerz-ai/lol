# Project setup

lol works in any project as it is. What you write down saves it from guessing.

## Your rules
lol reads the instruction files of other coding agents too: `CLAUDE.md`, `AGENTS.md`, `GEMINI.md`, `.cursor/rules`, `.github/copilot-instructions.md` and [a few others](../idea/08-prompts-and-skills.md#instructions-always-in-context). You don't have to convert anything.

If there is none, `/init` writes a `CLAUDE.md` from what it finds in the project: versions, commands, layout, conventions. It corrects an existing file instead of replacing it. In an empty directory, `/init <your idea>` starts a new project.

What helps most in that file:

- the exact commands to set up, test and check everything;
- what must not be touched;
- how you ship: branch names, who approves, whether to merge.

Rules for all your projects go into `~/.lol/AGENTS.md`. `~/.claude/CLAUDE.md` is read as well.

Symlinks work: with `AGENTS.md` linked to `CLAUDE.md` the text is read once. A link that leaves the repo, or your home for a file there, is not followed. When lol does not read a file for this or another reason, such as a link whose file has moved, it says so when it starts.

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
An **agent** is a role for a helper: `.claude/agents/<name>.md`. lol tells the main agent which ones you have, by name and the first sentence of the description, so it hands `ui-terminal` the terminal work by itself; the helper shows on the screen under that name. Details and formats: [what lol loads](../idea/08-prompts-and-skills.md).

## MCP servers
The servers you gave Claude Code, Codex, opencode, Cursor, Gemini CLI or VS Code are there already, with their environment and headers. One you switched off there stays off. For lol alone, list them in `.mcp.json` in the project, or in `~/.lol/mcp.json` for all projects. The format is the one Claude Code uses:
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
  tickets: not connected
```
Here `tickets` comes from `.cursor/mcp.json`. `not connected` is normal: lol connects to a server when the model first needs it. A changed file takes effect at lol's next step, also in the middle of a task.

With [`ulsp`](https://github.com/developerz-ai/universal-lsp) installed or in one of these files, lol finds the real callers of a function, not every line with its name. There is nothing to configure.

A file that is no JSON is named when lol starts, with the place:
```
/home/me/shop/.mcp.json:1:28: not JSON: syntax error
```
A problem in another agent's file goes to the [log](trouble.md#the-log) only.

## Web search
Works without setup: lol asks DuckDuckGo, and when that refuses, another service. Those whose key is in your environment come first (`BRAVE_API_KEY`, `TAVILY_API_KEY`, `EXA_API_KEY`, `JINA_API_KEY`), then Parallel's free public one. The result names who answered.

So a query can reach more than one service. With your own server in `url`, it goes only there: when that server fails, the search fails and lol asks nobody else.

To choose, add one line to `~/.lol/config.toml`:
```toml
[search]
url = "https://searx.example.com"   # your own SearXNG, and nobody else
# or: brave = "$BRAVE_KEY"          # Brave first, the others when it refuses
```

## Changing them while lol runs
No restart: lol notices what you edit.

- A new or changed command works on your next line, and shows in the list under `/`.
- Your rules (`CLAUDE.md`, `AGENTS.md`, …), skills and `~/.lol/config.toml` count from your next message. If you edit a rules file while lol works, it is told at its next step, and keeps to the new text.
- An agent file counts for the next helper lol starts.
- MCP servers count from lol's next step.

A `config.toml` that does not parse changes nothing; lol says so once:
```
/home/me/.lol/config.toml:4:1: unknown key "model" in [work] — only url and key are read: lol goes on with the config it read before
```

## What lol puts into your project
- `tmp/lol/`, only if the project has a `tmp/` directory: logs and downloads. Otherwise they go to `~/.cache/lol/`. Files older than 7 days are deleted.
- `.claude/worktrees/`, only with `lol -w` or when a run needs a second branch.
- `docs/plans/`, for a big task: its plan, committed ([Big tasks](big-tasks.md#how-to-ask)).

git does not see the first two: lol adds them to `.git/info/exclude`, and `/init` also writes them into your `.gitignore`, for your teammates.

One-off scripts and temp files stay outside the project, in a directory of the session under `/tmp/lol-<uid>/scratchpad/`, private to you and deleted when lol exits.
