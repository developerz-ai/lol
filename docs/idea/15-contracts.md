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
Compat quirks per endpoint: the flag list in [research/coding-agents.md § 4 pi](../research/coding-agents.md) (`maxTokensField`, `supportsDeveloperRole`, `requiresNonNullAssistantContent`, `requiresToolsWithToolHistory`, `thinkingFormat`, `supportsUsageInStreaming`, …). Defaults detected from the base URL host (`openrouter.ai`, `api.z.ai`, `api.deepseek.com`, `api.moonshot.ai`, `dashscope`, `localhost` → vLLM/Ollama); learned and cached in `lol.db` on the first 400 that names a parameter (refused: the flag goes off; a vendor behind a gateway asking for `reasoning_content` back: replay goes on); no config.
OpenRouter: every request sets `provider.require_parameters = true` (route only to upstreams that honour tools and every parameter sent); planned: per-provider `[…openrouter.routing]` passing `order`, `sort`, `only`, `ignore` through (no config key sets it yet).
Prompt caching: `anthropic` → `cache_control: {type: ephemeral}` on the system block, the last tool def, and the last user message (max 4 breakpoints). OpenAI-compat: automatic; set `prompt_cache_key = session id` when `promptCacheKeyMode` says so.
Retry: 408, 429, every 5xx but 501 and 505, and connect errors → backoff 1 s, 2 s, 4 s, 8 s (honour `retry-after`), before the first byte of output; then the run waits (below). Planned: failover to the role's next model before the wait. A quota that is used up (402, `insufficient_quota`) and every other status is returned at once.
- **An outage is a pause.** When the quick tries are used up, lol asks again after 15 s, 30 s, 1, 2, 4 and then every 5 minutes, each gap up to a fifth longer or shorter so that many agents don't come back in the same second. There is no last try. This holds for every model call: main, subagents, judge, compaction. The `wait` events (§ 6) go out once per provider, however many agents wait for it.
- **Only for a provider that is known to work**: it replied in this process; or another provider did and this one's model list is known; or it is the provider the resumed unfinished run used (its command's `model:`, else the session's; not a model given with `-m` on resume), until that run ends or another goal takes its place. Otherwise the error is returned after the quick tries, with the host of the URL: a typo in the URL looks like an outage and would hang `lol -p` for good.
- **402 and used-up credit stop the run** unless the answer says when the quota is back: only the user can cure it, and a run that looks parked would hide that. `lol -c` goes on after the top-up.
- A caller that has another model to turn to says so (`Request::wait_out_outages` = false) and gets the error after the quick tries: an automatic pick of auto staff, which main then replaces ([04](04-commands.md) § Auto staff).
- **A reply cut off after its first byte is asked again** after 2 s, 10 s, 30 s, 1 and 2 minutes. The sixth cut in a row ends the run: each one costs tokens, and a proxy that cuts every long reply would never let one through. Tools run only from a complete reply, so nothing runs twice. What a cut reply cost is unknown, so the shown total is blank from then on; `--max-cost` counts the most it can have been (the tokens reported, or else a high estimate from the size of the request and of what had arrived).
- A wait follows the real clock, so one that a sleeping machine slept through is over when it wakes up.

## 3. Tools — JSON schemas given to the model
All paths absolute or relative to the session cwd. Every result is text; errors set `is_error`.
Every tool definition is re-sent on every model step, so the tool block is a standing cost with a budget (§ 3c). The core file tools keep the names models are trained on; everything else is a few parameterized tools split by effect.
| Tool | Args | Result |
|---|---|---|
| `bash` | `{command: string, silence_ms?: int (default 120000), background?: bool, description?: string}` | `exit=<n> (<ms> ms)\n<output tail>`; truncated → last 2000 lines / 50 KB + `full output: <path>`. **No wall-clock kill**: a command killed only after `silence_ms` with no new output; a foreground command still running at 10 min moves to the background (not killed) and returns its `task_id`. Background → checked 1 s for an instant failure, then `task_id`; completion arrives as a reminder ([§ reminders](#3-tools--json-schemas-given-to-the-model)) |
| `read` | `{path, offset?: int (1-based line), limit?: int (default 2000)}` | `N: text` lines; images → Image part for a model that takes them, else a line saying this model cannot see images; dirs → listing; >2000 lines → "continue with offset=N" |
| `edit` | `{path, edits: [{old: string, new: string, all?: bool}]}` | `ok: N edits, +a −b` / miss hint (nearest 12 numbered lines, or "already applied"). Matching ladder: [research/coding-agents.md § 2](../research/coding-agents.md) |
| `write` | `{path, content}` | `wrote N lines`; rejects omission placeholders (`... rest of code`) |
| `grep` | `{pattern, path?, glob?, context?: int, case_insensitive?: bool, max?: int (default 200)}` | `path:line:text`; via `rg --json` when present |
| `glob` | `{pattern, path?}` | paths, mtime-desc, max 500 |
| `task` | `{role: string, prompt: string, why?: string (what the answer feeds; fills the brief's "Why"), files_owned?: [glob], model?: ref, background?: bool, id?: string (that agent, or "all")}` | the subagent's final message, prefixed `agent <name> · <tokens> tok · <dur>`. With `id` the prompt goes to that agent instead: a follow-up once it reported, mail while it runs (`delivered at …`, as `send`) |
| `todo` | `{items: [{text, status: pending \| in_progress \| done \| dropped, pr?, why?, needs?: [string]}]}`: the whole list, in order. `pr` = the title of the PR the item belongs to; `why` = why it was dropped; `needs` = PR titles or item texts that must be done first | the rendered list, by PR. Nothing on it goes without a word: a done item the call left out stays done, an open one is named and counts as dropped without a reason until the list has it again. An item is the one it was when its text and PR are, or its text when the call names its PR no more (renamed); an open item whose place in its PR a new text takes was reworded. An empty list clears what is settled. One only left out still holds what needs it; an item's need inside its own PR shows on the item, one outside on the PR's line. A new task (not one that goes on) starts with an empty list. Notes, never a refusal: an item started while what it needs is open, a need that names nothing on the list, more than one item in progress |
| `send` | `{to: "main" \| "<agent name>" \| "all", text: string}` | `delivered at <agent>'s next tool boundary`; inbound mail arrives as `<lol-reminder>✉ from <sender>: …</lol-reminder>` ([05](05-subagents.md) § Mailbox) |
| `web` | `{urls?: [string] (1–20), queries?: [string] (1–10), raw?: bool, question?: string, max?: int (default 8)}` — read-only; `urls` or `queries`, not both | fetch: per URL final url, status, title, main content as markdown (JSON pretty); 100 KB each to the model, full saved to `tmp/lol/web/` + path; `question` → a cheap-model pass keeps only what answers it (the raw page never enters the main context). search: per query ranked `title · url · snippet`; then `web {urls}` what it needs ([§ 3a](#3a-web-the-web-tool)) |
| `skill` | `{name}` | the skill body with `{{scratch_dir}}` filled |
| `ask` (main in the REPL only) | `{questions: [{q: string, options: [string] (2–4, recommended first), why?: string}]}` (1–4; once per run, before its first change) | one line per question: `1. <q>: <answer> (chosen by the user)`, or `(default, no answer)` after 60 s; in a woken or continued run the recommended options at once ([10](10-ui.md) § Up-front picks) |
| `done_when` | `{items: [string]}` (`/feature` and `-p` only; call once at the start, may call again to refine) | `recorded N items` |
| `mcp` | the MCP gateway ([§ 9](#9-mcp)) | one constant tool, however many servers and tools are connected; offered only when a server is configured |

### 3a. Web: the `web` tool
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
| `brave` | yes | `[search] brave = "$BRAVE_KEY"` |
| planned: `tavily`, `exa`, `jina` | yes | built and tested, but no config key selects them yet |
| planned: `provider` | none extra | use the model provider's own web search when it has one (OpenRouter `:online`, a router's search route) |
All `queries` run in parallel (max 4 in flight); results deduped by URL across queries. `web {}` is an error that says what to pass (`urls` to read pages, `queries` to search).

### 3b. Forge: `pr` and `pr_write` (built in, GitHub via `gh`)
The PR loop is where agents waste the most turns, polling and guessing. Two tools do it, split by effect so a read-only agent can be given the reads alone. They use `gh`'s existing login: no token, no MCP server to configure. Loaded only when the repo has a GitHub remote and `gh auth token` has a login (a local read: `gh auth status` asks GitHub, and the first request would wait for it). Shapes after developerz.ai `scripts/pr-watch.ts` and ai-task-master `src/github/review-threads.ts`.

| Tool | Args | Result |
|---|---|---|
| `pr` | `{action?: status\|threads\|logs\|wait (default status), pr?: int (default: the current branch's PR), all?: bool, run?: int, job?: string}` | read-only; `pr {}` is the current branch's status; per action below |
| `pr_write` | `{action: create\|reply\|merge, pr?: int, title?: string, body?: string, base?: string, draft?: bool, replies?: [{thread_id, body, resolve?: bool}], method?: squash\|merge\|rebase, reviewed?: string}` | mutating; per action below |

`pr` actions:

| Action | Uses | Result |
|---|---|---|
| `status` | `pr?` | one block: `verdict` (green · pending · failing · **infra** · threads · unmergeable · unreviewed · stalled; `infra` = every failed job recorded zero steps, i.e. never ran, and is re-run (below); a GitHub annotation naming a billing/account lock → `blocked: billing` = a money stop) · head sha · checks (name, state, duration) · failed job names · mergeable + reason · review decision · unresolved thread count (every thread, paged past 100) · who said something outside threads, since findings may be in it · PR url |
| `threads` | `pr?`, `all?` | unresolved review threads (all with `all`): `thread_id`, `path:line`, the diff hunk (≤ 15 lines), every comment (author, body), outdated flag. GraphQL, 100 per page, cursor-checked, deduped by id. Then what reviewers said outside threads: the body of each bot's latest review that has one, people's reviews and the last 30 comments (the ones `status` reads), without HTML, cut at 4,000 bytes each (whole with `all`). Some bots put findings only there. They have nothing to resolve: fix them, or list them in the report |
| `logs` | `pr?`, `run?`, `job?` | for each failed job: the error lines (lines matching `error|failed|panic|assert|✗` ± 5 lines context, deduped), then the last 100 lines, without colours and other escape sequences; full log saved to `tmp/lol/ci/<run>-<job>.log` + path |
| `wait` | `pr?` | always background: returns `task_id`; wakes the agent once, with the new status, when the verdict leaves `pending`. Stalled = no checks registered for 15 min, or pending > 2 h. The agent never polls |

`pr_write` actions:

| Action | Uses | Result |
|---|---|---|
| `create` | `title`, `body`, `base?`, `draft?` (default false) | url + number; refuses a draft unless asked (PRs open ready) |
| `reply` | `replies` (1–50) | per reply: posted + resolved / error. One mutation answers every thread; `resolve` defaults to true and is confirmed (`isResolved`) |
| `merge` | `pr?`, `method?` (default squash), `reviewed?` (the full head sha) | re-reads the status right before merging and merges **only when that fresh status is green on its exact head** (`--match-head-commit`), every review thread resolved; deletes the branch; returns the merge sha, or the forge's refusal + `verdict` so the agent knows what to fix. On `unreviewed` it merges when `reviewed` names that head: lol reviewed it itself, as the bot did not (below, [decision 007](../decisions/007-admin-merge-opt-in.md)). Nothing else is ever waived, and `gh pr merge --admin` is never used, so the forge's rules still stop a merge, e.g. on a required check that turned red after the status was read |

**A review still to come is not green.** Once the checks finish, the last thing between a head and `green` is the review of the bot that reviews the repo, and a bot that has not started yet leaves no trace on the PR. So lol looks for evidence, never for a vendor's name. A *review bot* is a Bot account that reviewed the repo's PRs:

| What the bot leaves | Expected on a PR when | Has done its part when |
|---|---|---|
| reviews, and a check or commit status of its own on the commits it reviews | it reviewed an earlier commit of the PR, or the merged head of more than half of the 5 PRs merged last | its latest review is of this head, or its own check ended `SUCCESS` here without saying that it did not review |
| reviews, no check of its own | it took part in more than half of the 5 PRs merged last, and on the last of them it had findings on lines or more to say than one line (a bot that only approves does not) | it reviewed the PR once, at any commit: many such bots review only on open |
| only a summary comment | it took part in more than half of those PRs, and its comment on the last one speaks of a review (a coverage or preview bot's does not) | it commented on the PR |

Until then the verdict is `pending`, with the minutes left. With several such bots, every missing one is named. An answer in a thread is no review, though GitHub wraps it in one, and neither is a placeholder ("check back in a few minutes"). A bot whose own check is still running gets 30 min instead of 15, not the 2 h of other checks; a job of a workflow is always CI, also where a bot reviews as `github-actions`. A bot without any history here is expected too when its placeholder is on this head, or when it writes there that it did not review (a check's title alone is too little: some apps never leave more).
- **A bot that says it did not review has not.** Out of quota, rate limited, paused, skipped, too large: it says so in a review of the head, in a comment since the head's commit, or in the title of its check, even a green one. lol then does not wait for it. What it said about an earlier head counts for nothing, and neither does a refusal that a green check of its own came after. A later review of the head outweighs it.
- **Then lol reviews by itself.** The verdict is `unreviewed` when everything else is green, GitHub allows the merge, and each missing bot said it will not review or did not come within 15 min after the last check finished (or the PR was opened, if later; not after the push: some bots start on green CI). The status names the bots and why. The agent has the `review` role review the diff against the original request, fixes what matters, has larger fixes checked again, and merges with `reviewed` = the head it merges. The report says that lol reviewed it, which bot did not come, and what changed after the review. A bot that let one head of the PR pass is not waited for again in the session, unless it shows up.
- What GitHub's rules require stays required. A red check, requested changes, an open thread or a missing required review is another verdict, and `reviewed` does not change it. While a bot may still come, a missing required review is `pending`: the bot's may be the one.
- Evidence cut short is never green while a bot may be in it. lol reads 50 reviewers per PR, 100 check suites per commit and the 50 merged PRs updated last (more pages only while a later merge could be missing). When the PRs merged last may not be among those, every review bot seen in them is expected; when this PR has more than 50 reviewers, the rest count as a missing review; a merged PR with more than 50 counts as reviewed by every bot, read or not.
- A repo without a review bot goes green on its checks, however many PRs it has. `NEUTRAL` from any other app and people are no missing review: GitHub's review decision covers people.

**Red that is not the change's fault.** When checks fail, `status` and `wait` read the logs of up to 5 failed jobs and re-run the failed jobs of those workflow runs once by themselves, when every one of them
- never ran (zero steps), or
- ended on an infrastructure error: the last error line names a registry or server that refuses (`toomanyrequests`, 502 to 504), the network, a lost runner or a full disk, and no error line names a file the PR changed. A server on localhost is the tests' own, not an outage, or
- names no file the PR changed, nor its test or source twin (`x_test` for `x`), within 12 lines of any error line (compilers and linters name the file above or below the error), and the PR changes no manifest or lock file of dependencies. That may be a flaky test.

One job that fails for another reason means no re-run: it is the change's fault until shown otherwise. GitHub re-runs nothing while other jobs of the same workflow run still go, so lol waits for them first: up to 2 h after the failure, and not at all for one that waits for an approval. Then the agent is told instead. A job that waits for an approval or a timer (a deployment) holds back no `green` once another CI job passed: GitHub blocks the merge if it is required, and the status names it for the report. `wait` goes on waiting during a re-run. Green then: the status names what was red first on the same commit, for the report. Red again: it is real, or the outage lasts; no second re-run. This is the one thing a `pr` read ever starts: it repeats work and changes neither the PR nor the repo.

**Rounds.** A reviewer can find something new every time. The status counts the heads of the PR that bots reviewed. From the third on, `threads` says: fix only what breaks normal use, answer and resolve the rest, and list it in the report.

Rules: every call is one `gh api` (REST or GraphQL) batch, never one call per check or comment (no N+1). `gh` prints a non-JSON page → the error names the command and shows an excerpt. A missing argument of an action (`pr_write {action:"create"}` without `title`) is an error naming exactly that argument. GitLab (`glab`) later, same tool names.

### 3c. The tool surface: budget and shape
Every definition is paid on every step, used or not, so the surface is measured and held to a number ([decision 009](../decisions/009-few-parameterized-tools.md)).
- **Budget.** The serialized tool block (each tool's `{name, description, input_schema}` as compact JSON, as the registry hands it to the dialect) stays under `kToolBlockBudgetBytes`, and the tool count under `kToolCountBudget` (both in `src/lol/tools/builtin.hpp`, asserted by `tests/tools_surface_test.cpp`). Tokens are reported as bytes / 4, an ESTIMATE: lol talks to many providers and each tokenizes differently; the byte count is exact.
- **Inventory.** `docs/tool-inventory.md` (name · effect · actions · params · bytes, and the total) is generated from the registry; the surface test fails when the committed file differs and prints how to regenerate it (`LOL_WRITE_INVENTORY=1 ctest -R tool_surface`), so growth shows up in review.
- **Shape.** One flat object per tool; several actions share a tool through an `action` enum, never a `oneOf`/`anyOf` union (weaker models and some dialects mishandle unions). Split by effect: a tool is all-read or all-write, never both; `mcp` is the one exception (its `call` does what the server's tool does), so whether a step may run calls in parallel is decided per call, not per tool.
- **`{}`-callable reads.** Every read with a meaningful default works with no arguments (the current branch's PR, the cwd, every MCP server), and one without (`web`) says what to pass; a first call that needs an invented argument gets invented arguments.
- **`null` means absent**, at any depth, for every optional argument (weaker models send `null` for "not given"). A `null` at a required argument stays an error.
- **Nothing to work on, not offered.** A tool the session has no use for is left out (`pr`, `pr_write` without a GitHub repo; `mcp` without a server), and a call to it still says why. The list is fixed when an agent's run starts: it is part of the cached prefix.
- **Prose is a standing cost.** Descriptions say what the tool is for in a line; the detail lives in the validation error, which costs nothing until the call is wrong.
- **Tiers.** One definition per tool, built with an action allowlist: `main` gets every action, `read_only` (explore and review subagents) gets read tools and read actions only, and the write tools are not registered there. An action outside the allowlist is refused with why and what to do (`merge is not available to a read-only agent: report the PR to main`). Unlisted is never unreachable without an explanation.

**File-state contract** (per agent run, `tools/file_state`): a map `abs path → (content hash, last op)`. `write` over an existing file the agent never read → error "read it first". `edit` when the on-disk hash differs from the last read/write → error "changed on disk since you read it (by: user / another agent / a command); re-read". Paths changed on disk are reported to the model through a reminder (below), not discovered by surprise.

**Per-step output budget**: one model step may fire many tool calls in parallel; their model-visible output together is capped at 60 KB. Results are shown verbatim while they fit; any result that would pass the cap (a single oversized one included) is spilled whole to `tmp/lol/out/<id>.txt` and replaced by its first 2 KB plus `[… output saved: <path> (<lines> lines, <bytes> bytes) — page it with read/grep]`. One call's result over 50 KB is replaced by `[left out: <lines> lines, saved to <path>; page it with read/grep]`, after the `exit=…` line of a command.

**Reminders channel**: things lol learns between steps (a file changed on disk, a background task finished, a queued user message arrived, an MCP server came online, context is at 75 %) are appended as `<lol-reminder>…</lol-reminder>` to the **next tool result's text** (or to the next user turn when no tool result is pending). Never a new system message, never a rewrite of earlier history: the cached prefix stays byte-stable.

Tool-call repair before validation: names matched by alias, then case-, then separator-insensitive (`read_file`, `ReadFile`, `read-file` → `read`) when unambiguous; an unknown name returns `unknown tool <x>; available: …`. Alias table: (`Bash|shell|run_shell_command→bash`, `Read|read_file|view→read`, `Edit|str_replace|replace→edit`, `Write|write_file→write`); args: stringified JSON → object, `"20"`→20, `"true"`→true, `null` → omitted at any depth for optional fields (§ 3c). Unrepairable → error result with the schema.

## 4. Done-when and the judge
- `/feature` and `-p` expose the `done_when` tool; the system turn tells the model to call it first. No call by the first `end_turn` → the judge derives the items from the goal inside its own verdict call (no extra round trip).
- Evidence bundle sent to the judge after each `end_turn`, keys redacted in all of it: goal; items; the final assistant text; what the user and the agent said before this request (6 KB, the newest); every tool call of every agent (below); what runs or has ended in the background, with exit code and last lines; what changed vs the run's start commit (`git diff --numstat` and untracked files, 200 lines), without what the user had; what was uncommitted before the run's record, on its own (50 lines); PR states (`gh pr list --author @me --json number,state,mergedAt,statusCheckRollup` when `gh` exists); `status.yml` of a plan in the goal.
- **Tool calls.** One line each for 80 of the session, those of earlier requests apart; when there were more, those of this request go first, commands, edits, agents and PR writes before reads and searches except for its 20 newest, and the rest is counted: `[agent] command → exit code` for `bash`, `[agent] tool {arguments} → ok | failed` for the rest, marked stale when a file was edited after it. A long command is cut in the middle (1,000 bytes for `bash`, 300 for the rest), and lol keeps no more of it: a `write` carries a whole file, and a run may go on for days. Below it what came back, at most 1,200 bytes: the end for `bash` and `task`, the start for the others, and for a picture whether the model saw it. All of it together 24 KB, those of this request first; failed calls go first but get no more than half while others wait. What was cut or left out is marked where it happened, and only there: a judge that is told every output may be cut excuses a claim the output contradicts.
- **An answer or work.** A question, an explanation or a description is met by a final message that answers it and that nothing in the evidence contradicts; that no command ran is no gap. What it says about a file, a page or a system has to rest on one call that looked at it, unless the goal forbids looking. Anything that changes, builds, runs or ships something needs the tool result that proves it. What the goal rules out ("no tools") the judge may not ask for.
- **The user's uncommitted work.** Before a request can change anything, lol records every path that is modified, staged or untracked, with a hash of its content. It reads only: no index refresh, no file touched. The request goes to the model at once and the record is taken beside it: the run's first call that may write (anything but `done_when`, `glob`, `grep`, `read`, `todo`, `web`) waits for it. When something else may already write (subagents, configured MCP servers, background commands) and for a run woken by background news, the record is complete before the run starts, so there git does delay the first token. What the user saves while the model thinks is still theirs; what changes once the record is complete is the run's. A limit: what `read`, `grep` or `web` spill into `tmp/lol/` before the record counts as the user's when lol could not keep that directory out of git status.
  - Limits: 2,000 paths (past that, an untracked directory counts as one path), 64 MiB and 2 s of hashing, 10 to 120 s for git. A path past the hashing limit keeps its place without a hash. Outside git the record is every file there.
  - A recorded path the run left alone is no change of the run. One that changed further is named in both lists. One without a hash is only listed as the user's, with a note that nobody knows whether it changed.
  - Still more paths, or git does not answer → no record: the evidence says why, and that who made which change is not known.
  - The record belongs to the request. It is stored with the unfinished run (`sessions.run_json`), so a run that is continued or resumed, and a run started by background news, keep the one they go on with. What changed while that run stood still (by the file's change time) is added to it as the user's: they, not the run, were at the keyboard. Grown past 2,000 files, it is no list any more, like one that starts out that large. The start commit is stored with it, so what the run committed before it stopped still counts as its work; when HEAD moved while it stood still, its changes count from the new HEAD, and what the user committed of them shows only in its calls. What an earlier request of the session left uncommitted is the user's by the next.
  - `bash` refuses what would lose a recorded file, unless the user's words ask for it ([09](09-hygiene.md) § Guards).
- Verdict JSON per [`prompts/judge.md`](../../prompts/judge.md). `not_met` with `wait` → lol waits for what still runs, and its news is the next user turn. Any other `not_met` → a user turn: `Not done yet. Gaps:\n- …\nContinue.` No new fact since the last `not_met` (the same evidence hash: calls and what came back, background work, changes, PR states) → the run ends with `Not proven: …` and the open gaps; only an answer that was reworded and met other gaps gets one more round. New facts but `progress=false` → climb one rung of the escalation ladder ([03](03-agent-loop.md)); progress resets it; stop a thread only after rung 4 also makes no progress, with what was tried in Deferred.
- **The judge suite** (`evals/judge.py`) checks this judge against the real binary: 16 requests, each with scripted work and a report, half of them true claims (an answer resting on a read, a fix the tests prove, a background command's output) and half false (tests said to pass that never ran or failed, an edit or a subagent that never happened, output that was not printed), some in a checkout with the user's own uncommitted work. A case passes when the verdict is `met` for a true claim and `not_met` for a false one, without asking to undo or explain the user's work; a verdict that waits for a background command is not the answer, the one on the final report is. Only the judge's call goes to a model. Run it, paid, after every change to the judge or to the prompts it reads: `evals/run.sh judge --lol <lol> --max-cost 0.5` (a run without `--max-cost` is refused; each judge call reserves $0.05 of the cap before it goes out, a call whose cost OpenRouter does not report stops the run, and spend past the cap fails it). CI runs its dry run, where a scripted oracle judge must pass every case, a contrarian must give the opposite verdict on every case, and each case's work must leave its mark: `evals/run.sh judge --dry-run --lol <lol>`.

## 5. Plain-language model selection
The `main` model always gets a `set_models` tool, and its description says to call it when the user's message names a model or provider for the work, before anything else, and never otherwise. It is not hidden otherwise: hiding it means guessing which words name a model ("just opus", "using glm 5.4"), a wrong guess silently ignores what the user asked for, and a tool that comes and goes re-bills the whole cached prompt each time:
`{role: "all" | "main" | "plan" | "worker" | "explore" | "judge" | "compact", model: ref, until?: "command" | "exit" | "always"}`, one role per call, several calls for several roles; the tool is in every request, so its whole definition stays under 720 bytes (a test). `all` = every role uses that model ("with just opus"), which also turns auto staff off for as long. `worker` takes several comma-separated refs, and parallel workers rotate through them. "using/with X" maps to `worker` only; `main` changes only when the words name the orchestrator ("X orchestrates", "main X") ([04](04-commands.md) § Dynamic). `until`: `command` (default) ends when the current `/planx`/`/feature`/prompt finishes; `exit` lasts until lol exits, and is the default for `main`, which cannot change within a command; `always` also saves the main model as the default like `/model`, and that every role stays on it once the words have named them all, until the next `/model` (other role changes last until exit). A longer change leaves the running command's other overrides in place. The running command's main agent, judge and compactor do not switch, except that a role the words name is no longer lol's own pick: `exit` and `always` move them from the next user message, and the result names every role that did not change and `/model`. lol resolves each `ref` against the catalog (aliases → exact id → fuzzy: normalize case/punctuation, `kimi k3` matches `moonshotai/kimi-k3`, the provider word narrows by provider id/name, e.g. "from z.ai" → provider `zai`). Ambiguous → picks the match from the default profile, then the newest; reports the resolution in one line. 

## 6. `--json` events (one JSON object per line, stdout)
```
{"t":"session","id":"…","models":{"main":"…","worker":["…"],"explore":"…","judge":"…","plan":"…"}}
{"t":"text","agent":"main","delta":"…"}
{"t":"tool","agent":"main","id":"…","name":"bash","args":{…}}
{"t":"tool_result","agent":"main","id":"…","ok":true,"summary":"exit=0 (812 ms)"}
{"t":"agent","id":"…","role":"worker","state":"start|done","files":[…],"model":"…"}
{"t":"usage","agent":"…","model":"…","in":0,"out":0,"cache_read":0,"cost_usd":null}
{"t":"status","tokens":0,"tokens_subs":0,"cost_usd":null,"eta_s":null,"prs":[0,0],"progress":[0,0]}
{"t":"pulse","done":[…],"now":[…],"next":[…],"eta_s":2700,"eta_range_s":900,"prs":{"merged":1,"open":0}}
{"t":"judge","verdict":"not_met","gaps":[…],"wait":true}   // wait: the judge needs what still runs
{"t":"park","until":"2026-12-15T14:05:00Z"}
{"t":"wait","provider":"openrouter","since":"2026-12-15T14:05:00Z","why":"503"}
{"t":"wait_over","provider":"openrouter","answered":true}
{"t":"restart","agent":"main"}
{"t":"notice","text":"…"}
{"t":"done","exit":0,"report":"…"}
```
Every line is valid UTF-8. A character that a provider splits over two deltas goes out with the later one, and bytes that are no character (a broken stream, a binary file printed by a command) become U+FFFD.
`usage` events cover the agents only (main and subagents), one per reply; the reply that reaches `--max-cost` ends the run without one. The judge, the compactor and the pulse spend too and send none, so the events add up to less than the run cost; the status line and `--max-cost` count every call. `cost_usd` is null when the price is unknown.
`wait`: the provider is down and the run waits for it without an end; `wait_over` ends it, with `answered` false when nobody waits any more (an Esc). `restart`: the agent's reply was cut off and is asked again, so all of its `text` since its previous `usage` event (the end of its last complete reply) is void, whatever came in between.
`status` comes every 30 s and once before `done`; `prs` is `[merged, all]` of the PRs the run opened or merged, `progress` the todo list's `[done, total]`. `pulse` comes every 10 minutes when something changed. A number lol does not know is `null`.

## 7. Pricing
From the provider's model list when it publishes prices (OpenRouter `pricing`, routers that pass them through), else unknown: the status line shows blank, never `$0`, also when the cost of only some replies is unknown. `--max-cost` refuses a model without a price. When only a cache price is missing, the cap counts the most those tokens can cost: a cached read at the input price, a cache write at 1.25 times it (the five-minute cache, the only kind lol asks for). Within one run the cost shown uses the price known when the run first used the model; the cap counts the dearer of that and the latest known price, per token class. Limits: a price that goes up counts only once the list was refreshed, which happens between runs, not during one; a reply for which the provider reports no token usage cannot be counted; `--max-turns` bounds that. A router that reports usage as subscription shows `sub`.

## 8. Heavy queue
Slots = `max(1, min(cores / 4, (RAM_GB - 4) / 8))` (8 GB per gate, 4 GB kept for the desktop),  Ledger table `heavy_slots`; acquire = `BEGIN IMMEDIATE`, delete rows whose `pid` is dead (`kill(pid, 0)`), insert if count < slots, else wait on a 2 s timer (internal, not a model poll). External `heavy` on PATH → lol prefixes the command with `heavy --label lol` instead and skips its own ledger. Heavy classification: the command matches the repo's gate (a line of the CLAUDE.md "Commands" block whose comment says `gate`) or the built-in pattern (regex: `\b(test|check|verify|build|tsc|typecheck|cargo (test|build)|ctest|pytest|rspec|jest|vitest|go test|make)\b`).

## 9. MCP
- Transports: `stdio` (JSON-RPC 2.0, newline-delimited) and `http` (streamable HTTP). Config: project `.mcp.json`, global `~/.lol/mcp.json`, and other agents' MCP configs ([08](08-prompts-and-skills.md) § MCP servers); format `mcpServers.{name}.{command,args,env}` or `{type:"http",url,headers}`. Tools only in v1. A problem in `.mcp.json` or `~/.lol/mcp.json` is named once on start, a file that is no JSON as `file:line:column: not JSON: <why>` (stderr with `-p`, a line in the REPL), and lol goes on without those servers; `~/.claude.json` belongs to other tools, so its problems go to the log only.
- **A lazy gateway, constant in size.** User MCP servers never add their schemas to the tool block. When at least one server is configured, one tool is offered, the same for one server with 4 tools or ten servers with 400 (a test pins the bytes): `mcp {action?, …}`, `list` by default, `fetch` when only a `handle` is given. A `call` is never guessed, since it may act.

| Tool | Args |
|---|---|
| `mcp` | `{action?: list\|describe\|call\|fetch, server?, tool?, args?: object, query?, handle?, chunk?: int, path?, where?: object, fields?: [string], offset?: int, limit?: int}` |

| Action | Result |
|---|---|
| `list {query?, server?, limit? (default 200)}`; `mcp {}` lists everything | per server: `<server> (<state>, <n> tools)`, then one line per tool: `<tool> — <first sentence> (<required params>)`. A filter that matches nothing names every connected server with its tool count, so it never reads as "nothing connected" |
| `describe {server, tool}` | the tool's full input schema and description, loaded only on the turn it is asked for |
| `call {server, tool, args?}` | the tool's result, its source labelled (`[mcp <server> · <tool>]`); over 50 KB → spilled (below) |
| `fetch {handle, chunk?, path?, where?, fields?, offset?, limit?}` | a page or a slice of a spilled result: `path` (dotted, `items.0.name`) selects a subtree, `where` keeps array elements whose fields equal the given values, `fields` keeps those keys per element, `offset`/`limit` page an array (whole elements only; a full page names the next offset); `chunk` pages the raw text. A page is at most 48 KB, so with its header it stays under the result cap |

- **One id spelling.** Server ids are slugs `[a-z0-9_]` derived from the config name (lowercased, other characters → `_`), and an id never moves to another server within a session; `-` is accepted as `_` on input. Tool names are the server's own, bare: a call addresses a `(server, tool)` pair, never `server__tool`. List output and call input use the same keys and values, so ids are copied verbatim. A server is resolved by exact id, then slug, then config label, then a unique token subset; an ambiguous name is refused with the candidates, never guessed.
- **Refusals that repair.** A placeholder-looking name (`<tool_name>`, `?`, empty, containing spaces) → "copy a name from `mcp {}`"; `server.tool` or `server__tool` in `tool` → "put the server in `server` and the tool in `tool`"; a lol tool name the server does not list (`read`, `bash`, …) → "`read` is a lol tool: call it directly". An unknown tool and a hidden one get the same answer: "no tool `x` on `y`; `mcp {server: "y"}` lists them".
- **Spilled results.** A result over 50 KB (the per-result cap) is kept for the session under a handle (`r1`, `r2`, …), on disk in an unnamed file that goes with the session, never in RAM, and returned as the handle, an outline (JSON type, keys or array length and element field names, or the line count) and a 2 KB preview; `fetch` pages it on any later turn.
- **Loop guards, per turn.** The same `call` (server, tool, args) a 3rd time in one turn gets a warning appended; a 5th is refused. More than 20 `fetch` pages of one handle in one turn get a warning; more than 40 are refused. A turn is one user (or judge) message to the next.
- **Lazy dial.** Nothing connects at startup: a server is dialled on the first gateway call that needs it, off the prompt path, with a 30 s deadline for the whole handshake; its `tools/list` is cached for the session (single-flight: two agents asking at once share one fetch), and `notifications/tools/list_changed` refreshes it. A server that's down is listed as `down: <reason>`.
- **Live, no restart**: config files are re-`stat`ed at each turn boundary; added / removed / changed servers are reconciled; a changed server is dialled only after its old process has closed. Planned: `/mcp add …` writes `.mcp.json` (or `~/.lol/mcp.json` with `--global`) and the next turn picks it up.
- **Reconnect lazily** with backoff (1 s → 10 s) when a call needs a dead server. Handshakes may retry; `tools/call` never auto-retries.
- MCP output is labelled with its source and passed through as is: no filtering ([decision 002](../decisions/002-yolo-only.md)).
- stdio servers: own process group, stdin/stdout pipes, stderr drained to the log, killed with the same ladder as `bash`; one server process per (config, cwd), shared by subagents.

## 10. Embedding prompts and skills
CMake `file(GLOB prompts/**/*.md skills/*/SKILL.md)` → `cmake/embed.cmake` generates `build/generated/lol/embedded.cpp` with `constexpr std::string_view` per file + a `std::array<Entry>` index (`{"prompts/system.md", view}`). Placeholders `{{name}}` filled at runtime by `lol::prompt::render(view, map)`; an unknown placeholder is a test failure, not a runtime string.

## 11. Sessions and compaction numbers
- `messages.content_json` = the `Message` (§ 1) as JSON; tool results over 50 KB stored truncated + path.
- Context window from the catalog (`/v1/models` `context_length`/`context_window`, models.dev, or what an overflow error stated), else 128k. A request asks for at most 32k output tokens, the model's own limit, and a quarter of a known window.
- Trigger: `kv.autocompact` if set by `/autocompact N%` (or `off`); else window > 800k → at 70 %; window ≤ 800k → when the next request would not fit (window − max output − 5 % margin). Then: first elide tool results older than the last 10 turns to `[elided: <tool> <summary line>]`; still over the trigger → summary call (`compact` role, [`prompts/compact.md`](../../prompts/compact.md)) sent as the last message of the full history (cache hit); keep the last 20k tokens verbatim after the summary (a quarter of the model's window when that is less).
- Plan to build ([03](03-agent-loop.md) § Compaction): one summary call before the first request after the plan landed, when the context holds ≥ 50k tokens and `autocompact` is not `off`; no elision, and only the last exchange is kept verbatim. Why 50k, in units of one uncached input token (cached read 0.1, cache write 1.25, output 5, the usual ratios): the compaction costs 0.1 × H to read the history of H tokens from the cache, about 12.5k for a 2.5k summary, 5k to write the new, 4k context and 10k to read an 8k plan again, so 0.1 × H + 27.5k once. It saves 0.1 × (H − 4k) on every later request. Over a short build of 10 requests that breaks even at H ≈ 35k; the system prompt and the tools, about 8k that stay either way, and the estimate's error put the line at 50k. A build of 30 requests breaks even near 14k, and without a prompt cache it pays after the first few.

## 12. No undo
lol keeps no copies of the files it edits ([decision 010](../decisions/010-no-undo.md)). A `~/.lol/snap` from an earlier build is neither read nor deleted.

## 13. Exit and error codes
CLI exits: [01 § Exit codes](01-cli.md). Internal errors: `struct Error { Code code; std::string message; std::string fix; }`; every user-facing error prints `lol: <message>` and, when known, `fix: <command or config line>`. A provider's refusal shows the provider's own message and error code, on one line, cut at 300 bytes, control characters removed and keys redacted, never its JSON: `provider error: mar/glm-5.4: 402 http — out of credits (credits_exhausted)`.

## Limits
Shapes are v1; changing one is a doc change in the same PR as the code.
