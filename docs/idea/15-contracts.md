# 15 — Contracts

The exact shapes an implementer needs. Where a research doc already holds the detail, this points to the section instead of restating it.

## 1. Internal message model (`src/lol/provider/message.hpp`)
```cpp
enum class Role { system, user, assistant, tool };
struct ToolCall   { std::string id; std::string name; boost::json::object args;
                    std::string raw_args; };  // set only when the streamed args were not a JSON object
struct ToolResult { std::string call_id; std::string content; bool is_error = false; };
struct Part = std::variant<Text{std::string}, Thinking{std::string, std::string signature, bool redacted},
                           Image{std::string media_type, std::string base64},
                           ToolCall, ToolResult>;
struct Message    { Role role; std::vector<Part> parts; std::string model; std::string provider;
                    Usage usage; StopReason stop; };
struct Usage      { int64_t in = 0, out = 0, cache_read = 0, cache_write = 0; };  // in = uncached input
enum class StopReason { end_turn, tool_use, max_tokens, refusal, error };
```
Thinking parts are kept and **replayed** to the same provider (`Message::provider` names it; Anthropic signatures and `redacted_thinking`, OpenAI-compat `reasoning_content` per the quirk flag); dropped when the next turn goes to a different provider. OpenAI Responses never replays reasoning (it needs its own encrypted items; requests are stateless, `store: false`).

## 2. Dialects (`src/lol/provider/{anthropic,openai_chat,openai_responses}.cpp`)
| Dialect | Endpoint | Stream events mapped to `StreamEvent` |
|---|---|---|
| `anthropic` | `POST {base}/v1/messages`, `x-api-key` + `anthropic-version: 2023-06-01` | `content_block_start/delta/stop` (text, thinking, tool_use with `input_json_delta`), `message_delta` (stop_reason, usage), `message_stop` |
| `openai-chat` | `POST {base}/chat/completions` (base includes `/v1`), `Authorization: Bearer` | `choices[0].delta.content`, `.tool_calls[i]` (assembled by index; `arguments` streamed as string), `finish_reason`, final `usage` (`stream_options.include_usage`) |
| `openai-responses` | `POST {base}/responses` | `response.output_text.delta`, `response.function_call_arguments.delta/done`, `response.completed` (usage) |

```cpp
struct StreamEvent = std::variant<TextDelta, ThinkingDelta, ToolCallStart{id,name}, ToolCallArgsDelta{id, json_fragment},
                                  ToolCallEnd{id}, Stop{StopReason}, UsageEvent{Usage}, ProviderError{int status, std::string body}>;
```
Compat quirks per endpoint: the flag list in [research/coding-agents.md § 4 pi](../research/coding-agents.md) (`maxTokensField`, `supportsDeveloperRole`, `requiresNonNullAssistantContent`, `requiresToolsWithToolHistory`, `thinkingFormat`, `supportsUsageInStreaming`, …). Defaults detected from the base URL host (`openrouter.ai`, `api.z.ai`, `api.deepseek.com`, `api.moonshot.ai`, `dashscope`, `localhost` → vLLM/Ollama); learned and cached in `lol.db` on the first 400 that names a parameter; no config.
OpenRouter: every request sets `provider.require_parameters = true` (route only to upstreams that honour tools and every parameter sent); per-provider `[…openrouter.routing]` passes `order`, `sort`, `only`, `ignore` through.
Prompt caching: `anthropic` → `cache_control: {type: ephemeral}` on the system block, the last tool def, and the last user message (max 4 breakpoints). OpenAI-compat: automatic; set `prompt_cache_key = session id` when `promptCacheKeyMode` says so.
Retry: 429/500/502/503/504/529 and connect errors → backoff 1 s, 2 s, 4 s, 8 s (honour `retry-after`), **only before the first byte of output**; then failover to the role's next model; then `ProviderError`.

## 3. Tools — JSON schemas given to the model
All paths absolute or relative to the session cwd. Every result is text; errors set `is_error`.
| Tool | Args | Result |
|---|---|---|
| `bash` | `{command: string, silence_ms?: int (default 120000), background?: bool, description?: string}` | `exit=<n> (<ms> ms)\n<output tail>`; truncated → last 2000 lines / 50 KB + `full output: <path>`. **No wall-clock kill**: a command killed only after `silence_ms` with no new output; a foreground command still running at 10 min moves to the background (not killed) and returns its `task_id`. Background → checked 1 s for an instant failure, then `task_id`; completion arrives as a reminder ([§ reminders](#3-tools--json-schemas-given-to-the-model)) |
| `read` | `{path, offset?: int (1-based line), limit?: int (default 2000)}` | `N: text` lines; images → Image part; dirs → listing; >2000 lines → "continue with offset=N" |
| `edit` | `{path, edits: [{old: string, new: string, all?: bool}]}` | `ok: N edits, +a −b` / miss hint (nearest 12 numbered lines, or "already applied"). Matching ladder: [research/coding-agents.md § 2](../research/coding-agents.md) |
| `write` | `{path, content}` | `wrote N lines`; rejects omission placeholders (`... rest of code`) |
| `grep` | `{pattern, path?, glob?, context?: int, case_insensitive?: bool, max?: int (default 200)}` | `path:line:text`; via `rg --json` when present |
| `glob` | `{pattern, path?}` | paths, mtime-desc, max 500 |
| `task` | `{role: string, prompt: string, why?: string (what the answer feeds; fills the brief's "Why"), files_owned?: [glob], model?: ref, background?: bool, id?: string (follow-up to a live agent)}` | the subagent's final message, prefixed `agent <name> · <tokens> tok · <dur>` |
| `todo` | `{items: [{text, status: pending|in_progress|done}]}` (full list replace) | the rendered list |
| `send` | `{to: "main" \| "<agent name>" \| "all", text: string}` | `delivered at <agent>'s next tool boundary`; inbound mail arrives as `<lol-reminder>✉ from <sender>: …</lol-reminder>` ([05](05-subagents.md) § Mailbox) |
| `fetch` | `{urls: [string] (1–20), raw?: bool, question?: string}` | per URL: final url, status, title, main content as markdown (JSON pretty); 100 KB each to the model, full saved to `tmp/lol/web/` + path. `question` → a cheap-model pass keeps only what answers it (raw page never enters the main context) |
| `web_search` | `{queries: [string] (1–10), max?: int (default 8)}` | per query: ranked `title · url · snippet`; then the agent `fetch`es what it needs |
| `skill` | `{name}` | the skill body with `{{scratch_dir}}` filled |
| `ask` | `{questions: [{q: string, options: [string] (2–4, recommended first), why?: string}]}` (max 4; once, only during `/planx`) | `{answers: [string]}`; unanswered after 60 s, or headless → the recommended options |
| `done_when` | `{items: [string]}` (`/feature` and `-p` only; call once at the start, may call again to refine) | `recorded N items` |
| `undo` | `{steps?: int (default 1)}` | files restored |
| `mcp__<server>__<tool>` | as the server declares | as the server returns |

### 3a. Web: `fetch` and `web_search`
**Fetch like a real browser, in parallel.**
- Headers of a current desktop Chrome (User-Agent, `Accept`, `Accept-Language`, `Accept-Encoding: gzip, deflate, br`, `sec-ch-ua*`, `Sec-Fetch-*`, `Upgrade-Insecure-Requests`), header order as Chrome sends it; TLS with Chrome's cipher/ALPN order where OpenSSL allows (a byte-exact Chrome TLS fingerprint is out of reach without BoringSSL; good enough for ordinary sites).
- Cookie jar per session (set-cookie honoured across redirects and later fetches), redirects followed (max 10), `<meta refresh>` followed once.
- Parallel: all `urls` at once, max 8 in flight, max 2 per host; one shared connection pool ([16](16-systems-tricks.md)). 15-minute response cache per URL (singleflight: two agents fetching one URL = one request).
- Main-content extraction: drop `script/style/nav/footer/aside`, prefer `<article>`/`<main>`/the densest text block, then HTML → markdown (headings, links, lists, tables, code). PDFs → text via `pdftotext` when installed, else saved + path.
- Blocked (403/429 with a challenge page, Cloudflare/"enable JavaScript" markers, empty body that needs JS) → result says `blocked: needs a real browser` and, when a browser MCP is configured (Playwright, browser-use, Chrome DevTools), names its tool to use instead. lol ships no browser.

**Search, free by default.**
| Backend | Key | Note |
|---|---|---|
| `duckduckgo` (default) | none | the HTML endpoint, parsed; works with zero setup; rate-limit → backoff, then says so |
| `searxng` | none | `[search] url = "https://your-searxng/"`, JSON API; best free option when self-hosted |
| `brave`, `tavily`, `exa`, `jina` | yes | `[search] brave = "$BRAVE_KEY"` (same for `tavily`, `exa`, `jina`); check each vendor's current free tier |
| `provider` | none extra | use the model provider's own web search when it has one (OpenRouter `:online`, a router's search route) |
All `queries` run in parallel (max 4 in flight); results deduped by URL across queries.

### 3b. Forge tools (built in, GitHub via `gh`)
The PR loop is where agents waste the most turns, polling and guessing. These tools do it in one call each. They use `gh`'s existing login: no token, no MCP server to configure. Loaded only when the repo has a GitHub remote and `gh auth status` passes. Shapes after developerz.ai `scripts/pr-watch.ts` and ai-task-master `src/github/review-threads.ts`.

| Tool | Args | Result |
|---|---|---|
| `pr_status` | `{pr?: int}` (default: the current branch's PR) | one block: `verdict` (green · pending · failing · **infra** · threads · unmergeable · stalled; `infra` = every failed job recorded zero steps, i.e. never ran: lol re-runs only the failed jobs itself, once, no fix attempt; a GitHub annotation naming a billing/account lock → `blocked: billing` = a money stop) · head sha · checks (name, state, duration) · failed job names · mergeable + reason · review decision · unresolved thread count · PR url |
| `pr_wait` | `{pr?: int}` | always background: returns `task_id`; wakes the agent once, with the new `pr_status`, when the verdict leaves `pending`. Stalled = no checks registered for 15 min, pending > 2 h, or an expected bot review still missing (below). The agent never polls |
| `ci_logs` | `{pr?: int, run?: int, job?: string}` | for each failed job: the error lines (lines matching `error|failed|panic|assert|✗` ± 5 lines context, deduped), then the last 100 lines; full log saved to `tmp/lol/ci/<run>-<job>.log` + path |
| `pr_threads` | `{pr?: int, all?: bool}` | unresolved review threads (all with `all`): `thread_id`, `path:line`, the diff hunk (≤ 15 lines), every comment (author, body), outdated flag. GraphQL, 100 per page, cursor-checked, deduped by id |
| `pr_reply` | `{replies: [{thread_id, body, resolve?: bool (default true)}]}` | per reply: posted + resolved / error. Batch: one call answers every thread |
| `pr_merge` | `{pr?: int, method?: squash\|merge\|rebase (default squash), admin?: bool}` | merges **only the head sha whose `pr_status` was green** (`--match-head-commit`); deletes the branch; returns the merge sha, or the forge's refusal + `verdict` so the agent knows what to fix. never `admin` by default: it waives a missing bot review (below), only on the user's explicit ask, said in the report, and nothing else the verdict checks ([decision 007](../decisions/007-admin-merge-opt-in.md)). It opens lol's own gate only: `gh pr merge --admin` is never used, so the forge's rules still stop a merge, e.g. on a required check that turned red after the status was read |
| `pr_create` | `{title, body, base?, draft?: false}` | url + number; refuses a draft unless asked (PRs open ready) |

**A review still to come is not green.** Once the checks finish, the last thing between a head and `green` is the review of the bot that reviews the repo, and a bot that has not started yet leaves no trace on the PR. So lol looks for evidence, never for a vendor's name: a *review bot* is a Bot account whose app also posts a check of its own on the commits it reviews, and it is expected on a PR when it reviewed an earlier commit of it, or the merged head of more than half of the 5 PRs the repo merged last. Such a bot has done its part when its latest review is of this head (its check there need not have started), or its own check ended `SUCCESS` here; a check that ended `NEUTRAL` or `SKIPPED` without a review of this head has not. Until then the verdict is `pending`, with the minutes left, and `stalled` 15 min after the last check finished (or the PR was opened, if later; not after the push: some bots start on green CI). With several such bots, every missing one is named.
- A repo without such a bot is unaffected, and so are a bot with no check of its own (it reviews once, on open), `NEUTRAL` from any other app, and people, whose reviews GitHub's review decision covers.
- The way out, for a bot that was uninstalled or is down: `stalled` names the bot and why it is expected, the agent reports it, and the user can ask for the merge anyway. Only that explicit ask allows `pr_merge` with `admin: true` here, not a standing opt-in in CLAUDE.md; lol never decides it alone. While the verdict is still `pending`, `admin` is refused too: the review may yet come. It waives only the reviews named, and the merge result names them again for the report: a red check, an open thread, requested changes or an unmergeable PR still refuse.

Rules: every call is one `gh api` (REST or GraphQL) batch, never one call per check or comment (no N+1). `gh` prints a non-JSON page → the error names the command and shows an excerpt. GitLab (`glab`) later, same tool names.

**File-state contract** (per agent run, `tools/file_state`): a map `abs path → (content hash, last op)`. `write` over an existing file the agent never read → error "read it first". `edit` when the on-disk hash differs from the last read/write → error "changed on disk since you read it (by: user / another agent / a command); re-read". Paths changed on disk are reported to the model through a reminder (below), not discovered by surprise.

**Per-step output budget**: one model step may fire many tool calls in parallel; their model-visible output together is capped at 60 KB. Results are shown verbatim while they fit; any result that would pass the cap (a single oversized one included) is spilled whole to `tmp/lol/out/<id>.txt` and replaced by its first 2 KB plus `[… output saved: <path> (<lines> lines, <bytes> bytes) — page it with read/grep]`.

**Reminders channel**: things lol learns between steps (a file changed on disk, a background task finished, a queued user message arrived, an MCP server came online, context is at 75 %) are appended as `<lol-reminder>…</lol-reminder>` to the **next tool result's text** (or to the next user turn when no tool result is pending). Never a new system message, never a rewrite of earlier history: the cached prefix stays byte-stable.

Tool-call repair before validation: names matched by alias, then case-, then separator-insensitive (`read_file`, `ReadFile`, `read-file` → `read`) when unambiguous; an unknown name returns `unknown tool <x>; available: …`. Alias table: (`Bash|shell|run_shell_command→bash`, `Read|read_file|view→read`, `Edit|str_replace|replace→edit`, `Write|write_file→write`); args: stringified JSON → object, `"20"`→20, `"true"`→true, `null` → omitted. Unrepairable → error result with the schema.

## 4. Done-when and the judge
- `/feature` and `-p` expose the `done_when` tool; the system turn tells the model to call it first. No call by the first `end_turn` → the judge derives the items from the goal inside its own verdict call (no extra round trip).
- Evidence bundle sent to the judge after each `end_turn`: goal; items; the final assistant text; every `bash` call this run as `cmd → exit code` (last 40); `git diff --stat` vs the run's start commit; PR states (`gh pr list --author @me --json number,state,mergedAt,statusCheckRollup` when `gh` exists); `status.yml` of a plan in the goal.
- Verdict JSON per [`prompts/judge.md`](../../prompts/judge.md). `not_met` → a user turn: `Not done yet. Gaps:\n- …\nContinue.` `progress=false` → climb one rung of the escalation ladder ([03](03-agent-loop.md)); progress resets it; stop a thread only after rung 4 also makes no progress, with what was tried in Deferred.

## 5. Plain-language model selection
The `main` model gets a `set_models` tool, only when the user's message mentions a model or provider:
`{roles: {main?: ref, worker?: [ref], explore?: ref, judge?: ref, compact?: ref}, scope: "command" | "session" | "persist", only?: ref}`. `only` = every role uses that model ("with just opus"). "using/with X" maps to `worker` only; `main` changes only when the words name the orchestrator ("X orchestrates", "main X") or say "just/only X" ([04](04-commands.md) § Dynamic). Default scope `command`: the override ends when the current `/planx`/`/feature`/prompt finishes; `session` until exit; `persist` writes the default like `/model`. lol resolves each `ref` against the catalog (aliases → exact id → fuzzy: normalize case/punctuation, `kimi k3` matches `moonshotai/kimi-k3`, the provider word narrows by provider id/name, e.g. "from z.ai" → provider `zai`). Ambiguous → picks the match from the default profile, then the newest; reports the resolution in one line. 

## 6. `--json` events (one JSON object per line, stdout)
```
{"t":"session","id":"…","models":{"main":"…","worker":["…"],"explore":"…","judge":"…"}}
{"t":"text","agent":"main","delta":"…"}
{"t":"tool","agent":"main","id":"…","name":"bash","args":{…}}
{"t":"tool_result","agent":"main","id":"…","ok":true,"summary":"exit=0 (812 ms)"}
{"t":"agent","id":"…","role":"worker","state":"start|done","files":[…],"model":"…"}
{"t":"usage","agent":"…","model":"…","in":0,"out":0,"cache_read":0,"cost_usd":null}
{"t":"status","tokens":0,"tokens_subs":0,"cost_usd":null,"eta_s":null,"prs":[0,0],"progress":[0,0]}
{"t":"pulse","done":[…],"now":[…],"next":[…],"eta_s":2700,"eta_range_s":900,"prs":{"merged":1,"open":0,"planned":3}}
{"t":"judge","verdict":"not_met","gaps":[…]}
{"t":"done","exit":0,"report":"…"}
```

## 7. Pricing
From the provider's model list when it publishes prices (OpenRouter `pricing`, routers that pass them through), else unknown: the status line shows blank, never `$0`. A router that reports usage as subscription shows `sub`.

## 8. Heavy queue
Slots = `max(1, min(cores / 4, (RAM_GB - 4) / 8))` (8 GB per gate, 4 GB kept for the desktop),  Ledger table `heavy_slots`; acquire = `BEGIN IMMEDIATE`, delete rows whose `pid` is dead (`kill(pid, 0)`), insert if count < slots, else wait on a 2 s timer (internal, not a model poll). External `heavy` on PATH → lol prefixes the command with `heavy --label lol` instead and skips its own ledger. Heavy classification: the command matches the repo's gate (from CLAUDE.md "Commands" block) or the built-in pattern (regex: `\b(test|check|verify|build|tsc|typecheck|cargo (test|build)|ctest|pytest|rspec|jest|vitest|go test|make)\b`).

## 9. MCP
- Transports: `stdio` (JSON-RPC 2.0, newline-delimited) and `http` (streamable HTTP). Config: project `.mcp.json`, global `~/.lol/mcp.json`, and other agents' MCP configs ([08](08-prompts-and-skills.md) § MCP servers); format `mcpServers.{name}.{command,args,env}` or `{type:"http",url,headers}`.md)). Tools only in v1.
- **Never blocks the prompt**: all servers connect in parallel in the background, one 30 s deadline per server for the whole handshake. The last good `tools/list` per server is cached in `lol.db` (keyed by a hash of its config) and used immediately, so the first turn has tools and the prompt prefix stays stable. A server that's down stays listed to the model as `down: <reason>`.
- **Live, no restart**: config files are re-`stat`ed at each turn boundary; added / removed / changed servers are reconciled (connect / disconnect / reconnect). `notifications/tools/list_changed` → re-fetch. `/mcp add …` writes `.mcp.json` (or `~/.lol/mcp.json` with `--global`) and the next turn picks it up.
- **Reconnect lazily** with backoff (1 s → 10 s) when a call needs a dead server. Handshakes may retry; `tools/call` never auto-retries.
- Names: `mcp__<server>__<tool>`, only `[A-Za-z0-9_-]`, ≤ 64 chars (sanitised names get a 6-hex hash suffix).
- Results over 50 KB → saved to `tmp/lol/out/` + pointer, like any tool.
- stdio servers: own process group, stdin/stdout pipes, stderr drained to the log, killed with the same ladder as `bash`; one server process per (config, cwd), shared by subagents.
- Many servers: if all MCP tool schemas exceed ~25 tools, only names + one-line descriptions go in the prompt and the full schema is sent the first time a tool is used (one extra round trip, large context saving).

## 10. Embedding prompts and skills
CMake `file(GLOB prompts/**/*.md skills/*/SKILL.md)` → `cmake/embed.cmake` generates `build/generated/lol/embedded.cpp` with `constexpr std::string_view` per file + a `std::array<Entry>` index (`{"prompts/system.md", view}`). Placeholders `{{name}}` filled at runtime by `lol::prompt::render(view, map)`; an unknown placeholder is a test failure, not a runtime string.

## 11. Sessions and compaction numbers
- `messages.content_json` = the `Message` (§ 1) as JSON; tool results over 50 KB stored truncated + path.
- Context window from the catalog (`/v1/models` `context_length`/`context_window`, else 128k).
- Trigger: `kv.autocompact` if set by `/autocompact N%` (or `off`); else window > 800k → at 70 %; window ≤ 800k → when the next request would not fit (window − max output − 5 % margin). Then: first elide tool results older than the last 10 turns to `[elided: <tool> <summary line>]`; still over the trigger → summary call (`compact` role, [`prompts/compact.md`](../../prompts/compact.md)) sent as the last message of the full history (cache hit); keep the last 20k tokens verbatim after the summary.

## 12. Snapshots for `/undo`
Before each tool step that edits files: `git --git-dir=~/.lol/snap/<repo-hash>.git --work-tree=<root> add -A && write-tree` → tree id stored on the message row. Undo = `read-tree` + `checkout-index -a -f` of the previous tree for the files the step changed. Never touches the repo's `.git`.

## 13. Exit and error codes
CLI exits: [01 § Exit codes](01-cli.md). Internal errors: `struct Error { Code code; std::string message; std::string fix; }`; every user-facing error prints `lol: <message>` and, when known, `fix: <command or config line>`.

## Limits
Shapes are v1; changing one is a doc change in the same PR as the code.
