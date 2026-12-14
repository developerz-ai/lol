# 14 — Inspirations: what we took, from whom

Full distillation with file paths and quoted prompts: [../research/coding-agents.md](../research/coding-agents.md) (8 agents cloned and read `As of 2026-12-14`). The owner's own doctrine is the other half: [08](08-prompts-and-skills.md).

## Taken
| Idea | From | Where in lol |
|---|---|---|
| Message queue while the agent works; `!cmd`; `@file` | Claude Code | [01](01-cli.md), [06](06-worktrees-and-queues.md) |
| `.claude/commands`, `agents`, `skills` as the project format | Claude Code | [08](08-prompts-and-skills.md) |
| `provider/model` refs, providers keyed by id with `base_url` | opencode | [02](02-providers-and-profiles.md) |
| Judge call for "done": separate, no tools, JSON verdict, stall detection | opencode `/goal`, qwen verifier | [03](03-agent-loop.md) |
| Lazy `AGENTS.md` load when a tool first touches a subdir | opencode, gemini-cli | [03](03-agent-loop.md), [08](08-prompts-and-skills.md) |
| Edit: exact match, then quote/whitespace-tolerant; keep line endings; on a miss return the nearest lines | opencode | [03](03-agent-loop.md) tools |
| Multiple edits per call (`edits[]`), atomic | pi | [03](03-agent-loop.md) tools |
| Repair malformed tool calls (`"20"`→20, stringified JSON, name aliases) | opencode | [03](03-agent-loop.md) errors |
| Per-endpoint OpenAI-compat quirks (`max_completion_tokens`, developer role, reasoning field) | pi | [02](02-providers-and-profiles.md) wire layer |
| `key_cmd` (key from a shell command) | pi | [02](02-providers-and-profiles.md) |
| Big tool output: keep head+tail, full output to a file, return the path | pi, qwen | [03](03-agent-loop.md) |
| Small model for titles, summaries, judge, explore | crush | [02](02-providers-and-profiles.md) roles |
| "Your final message is the entire deliverable" for subagents | crush | [`prompts/subagent.md`](../../prompts/subagent.md) |
| Compaction sent as the last message of the full history (prompt cache hit); keep recent turns verbatim | opencode | [03](03-agent-loop.md) |
| Identical tool call 5× → break the loop; 3 failed fixes → restate assumptions, change approach | gemini-cli | [03](03-agent-loop.md) |
| Per-step file snapshots in a private git object store → `/undo` without touching the repo's git | opencode | [03](03-agent-loop.md) |
| `-p`, JSON event stream, stdin as input | codex, pi | [01](01-cli.md) |
| `/init`: "would an agent miss this without help?", prefer executable truth over prose | opencode | [`prompts/commands/init.md`](../../prompts/commands/init.md) |

## Skipped
| Idea | From | Why not |
|---|---|---|
| Sandboxes, approval policies, execpolicy, guardian classifiers | codex, gemini | yolo only ([decision 002](../decisions/002-yolo-only.md)) |
| "Ask before git mutations", "never touch files outside cwd" | kimi | autonomy |
| 1000-line composable prompts | gemini, qwen | strong models need less prompt |
| Text-block (SEARCH/REPLACE) editing, repo-map PageRank | aider | tool calls + grep do it |
| Full-screen TUI | opencode, crush | scrollback and copy-paste matter more ([10](10-ui.md)) |
| JS sandbox batching tool calls | opencode | heavy for v1 |
| Hooks, plugins, settings UIs | Claude Code et al. | not building ([00](00-thesis.md)) |

## Limits
Read from source at one point in time; these projects move weekly. Re-distill before a major lol version.
