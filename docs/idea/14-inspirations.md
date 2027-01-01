# 14 — Inspirations: what we took, from whom

Full distillation with file paths and quoted prompts: [../research/coding-agents.md](../research/coding-agents.md) (8 agents cloned and read `As of 2026-12-14`). The owner's own doctrine is the other half: [08](08-prompts-and-skills.md).

## Taken
| Idea | From | Where in lol |
|---|---|---|
| Message queue while the agent works; `!cmd`; `@file` | Claude Code | [01](01-cli.md), [06](06-worktrees-and-queues.md) |
| `.claude/commands`, `agents`, `skills` as the project format | Claude Code | [08](08-prompts-and-skills.md) |
| `provider/model` refs, providers keyed by id with `base_url` | opencode | [02](02-providers-and-profiles.md) |
| models.dev as the fallback catalog for context sizes, prices, capabilities | opencode | [02](02-providers-and-profiles.md) |
| Judge call for "done": separate, no tools, JSON verdict, stall detection | opencode `/goal`, qwen verifier | [03](03-agent-loop.md) |
| Lazy `AGENTS.md` load when a tool first touches a subdir | opencode, gemini-cli | [03](03-agent-loop.md), [08](08-prompts-and-skills.md) |
| Edit: exact match, then quote/whitespace-tolerant; keep line endings; on a miss return the nearest lines | opencode | [03](03-agent-loop.md) tools |
| Multiple edits per call (`edits[]`), atomic | pi | [03](03-agent-loop.md) tools |
| Repair malformed tool calls (`"20"`→20, stringified JSON, name aliases) | opencode | [03](03-agent-loop.md) errors |
| Per-endpoint OpenAI-compat quirks (`max_completion_tokens`, developer role, reasoning field) | pi | [02](02-providers-and-profiles.md) wire layer |
| `key = "!command"` (key from a shell command) | pi | [02](02-providers-and-profiles.md) |
| Big tool output: keep head+tail, full output to a file, return the path | pi, qwen | [03](03-agent-loop.md) |
| A cheaper model for summaries and exploring | crush | [04](04-commands.md) § Auto staff |
| "Your final message is the entire deliverable" for subagents | crush | [`prompts/subagent.md`](../../prompts/subagent.md) |
| Compaction sent as the last message of the full history (prompt cache hit); keep recent turns verbatim | opencode | [03](03-agent-loop.md) |
| Identical tool call again and again → break the loop (3rd and 8th, below); 3 failed fixes → restate assumptions, change approach | gemini-cli | [03](03-agent-loop.md) |
| `-p`, JSON event stream, stdin as input | codex, pi | [01](01-cli.md) |
| `/init`: "would an agent miss this without help?", prefer executable truth over prose | opencode | [`prompts/commands/init.md`](../../prompts/commands/init.md) |
| File-state contract: refuse write over an unread file, refuse edit on content changed since read | ai-task-master (`packages/ai-claude-compat/src/file-state.ts`) | [15 § 3](15-contracts.md) |
| Per-step aggregate output budget; spill the rest to a file the model pages | ai-task-master (`step-output-budget.ts`, `tool-output-store.ts`) | [15 § 3](15-contracts.md) |
| Harness → model reminders ride inside tool results, keeping the cache prefix stable | ai-task-master (`system-reminder.ts`) | [15 § 3](15-contracts.md) |
| Stable per-role system prefix; all per-run variability in the first user message | ai-task-master (`docs/prompt-design.md` § 3) | [03](03-agent-loop.md) context assembly |
| "Never claim done without a tool result" kept in the always-on block, because weak routed models need it most | ai-task-master (`docs/prompt-design.md` § 5) | [`prompts/system.md`](../../prompts/system.md) |
| OpenRouter `require_parameters: true` so tool calls never land on an endpoint that drops them | ai-task-master (`docs/providers.md`) | [15 § 2](15-contracts.md) |
| Log line anatomy `[model agent step time]`: planned, not built | ai-task-master (README § console stream) | [10](10-ui.md) |
| Profiles switched like a version manager (`profile use`) | ai-task-master | [02](02-providers-and-profiles.md) `lol use` |
| One PR verdict (green/pending/failing/threads/unmergeable/stalled), failed-job logs to files, batch reply+resolve, merge only the verified head | developerz.ai `scripts/pr-watch.ts` | [15 § 3b](15-contracts.md) forge tools |
| CI infra failures (zero-step jobs) re-run, not "fixed"; billing-lock annotation = stop with the reason | claude-task-master `github/ci_infra.py`, `ci_rerun.py` | [15 § 3b](15-contracts.md) |
| Usage-limit notices are an account condition: park until reset, never burn retries or mark tasks done | claude-task-master `core/usage_limit.py` | [02](02-providers-and-profiles.md) § Fuel |
| Session lock that names its holder by pid + start time; lol holds it with `flock`, not `O_EXCL`, so a `kill -9` leaves no stale one | claude-task-master `core/session_lock.py` | [07](07-storage.md) |
| Hide tool state via `.git/info/exclude`, not a committed `.gitignore` change | claude-task-master `core/git_exclude.py` | [09](09-hygiene.md) |
| Graded doom-loop guard: reminder from the 3rd identical call, refusal at the 8th | ai-task-master `tool-guards.ts` | [03](03-agent-loop.md) |
| GraphQL review-thread pagination with cursor and dedup guards; JSON parse errors that name the `gh` command | ai-task-master `src/github/review-threads.ts` | [15 § 3b](15-contracts.md) |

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
| A bundled headless browser | various | heavy; a browser MCP (Playwright, browser-use) is one entry in `.mcp.json` away when a site needs JS |
| A separate orchestrator with Planner → Worker → Reviewer roles and per-PR branches it resets between groups | ai-task-master | lol is one agent that hives on demand; `/planx` + `/feature` cover the split |
| Bash deny-rules (no `git push --force`, no `gh pr merge` for models) | ai-task-master | yolo; only the hygiene guards ([09](09-hygiene.md)), which send a merge to the tool that looks at CI first |
| Hard caps (`--max-prs`, `--max-sessions`, fix-attempt cap) | ai-task-master | no cap unless you pass one; being stuck climbs the escalation ladder ([03](03-agent-loop.md)) instead of hitting a cap |

## Limits
Read from source at one point in time; these projects move weekly. Re-distill before a major lol version.
