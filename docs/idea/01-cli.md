# 01 — CLI surface

Small on purpose. If it needs a manual, it's wrong.

## Binary
```
lol                         REPL in this dir (resumes nothing; new session)
lol "fix the flaky test"    REPL, first prompt sent
lol -p "…"                  headless: run to done, print the final report, exit 0/1
lol -c                      continue the last session in this dir
lol -r [1-4]                resume one of the latest 4 sessions here (picker when no number); same as /resume
lol -m <ref>                model for this run: alias | profile/provider/model  (see 02)
lol -w <name>               run in worktree .claude/worktrees/<name> (created on demand, see 06)
lol --json                  with -p: stream events as JSON lines (for scripts / CI)
lol models [profile]        list models each provider serves (GET /v1/models, cached 1 h)
lol update                  self-update from GitHub Releases (sha256-checked, atomic rename)
lol -v | --version          version + commit + build date
lol -h | --help             this table
```
Stdin is input: `git diff | lol -p "review this"`.

## In the REPL
| Command | Does |
|---|---|
| `/planx <goal>` | plan only → `docs/plans/YYYY/MM/DD/1NN-slug/` ([04](04-commands.md)) |
| `/feature <goal>` | build to done, loops until the judge confirms ([04](04-commands.md)) |
| `/init [idea]` | set up a repo for agents: new or existing ([04](04-commands.md)) |
| `/resume [1-4]` | back into one of the latest 4 sessions here; an unfinished `/feature` continues its loop ([04](04-commands.md)) |
| `/model [ref]` | pick profile → provider → model (fuzzy picker, or a ref/alias/team); becomes the persistent default; subagent models follow automatically ([04](04-commands.md)) |
| `/<name>` | any command found in the repo's `.claude/commands`, `.opencode/command`, skills |

Housekeeping, not features: `/exit`, `/clear`, `/compact`, `/usage`, `/undo`, `/status` (progress pulse now), `/mcp` (list servers + state; add one with `/mcp add <name> <command…>` or `/mcp add <name> <url>`, live, no restart). Tab completes all of them.

## Keys
| Key | Does |
|---|---|
| Enter while the agent runs | **queues** the message; delivered at the next tool boundary ([06](06-worktrees-and-queues.md)) |
| Esc | interrupt the current step; the agent sees "interrupted by user" and replans |
| Ctrl-C ×2 | quit (session is saved continuously) |
| `@path` | attach a file |
| `@<agent> text` | message one running subagent directly (e.g. `@worker:src/net use the pool`) |
| `!cmd` | run a shell command, output into context |

## Output
Streamed markdown, tool calls collapsed to one line each (`✓ edit src/x.cpp +12 −3`, `✓ bash make test (4.1 s)`), expand with `Ctrl-O`. Final report always ends with: what changed, what was verified (the commands), what was deferred and why.

## First run
No config and no provider key in the env → lol prints, once, and exits 2:
```
lol needs one model provider. Quickest:
  export OPENROUTER_API_KEY=…      # or ANTHROPIC_API_KEY / OPENAI_API_KEY + OPENAI_BASE_URL
  lol
More (profiles, mixing providers): docs/idea/02-providers-and-profiles.md
```
With a key: straight into the REPL, default model = the provider's best coding model from its catalog. A repo with no instruction files works as-is; the banner suggests `/init` once.

## Exit codes (`-p`)
`0` done and verified · `1` stopped with a reason · `2` config/provider error · `3` budget exhausted.

## Limits
Flags are the contract; adding one needs a decision record.
