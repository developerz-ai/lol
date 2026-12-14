# MCP client and FS/OS tool tricks for `lol`

As of 2026-12-14. Distilled from the owner's production agent platform, its MCP servers and standards docs, the
codegraph MCP server, the machine-provisioning repo, and 8 open-source agents (opencode, codex, gemini-cli, pi-mono,
crush, kimi-cli, qwen-code, aider). Every trick says **what to do**, **why** (the incident or measurement behind it),
and **where it was seen**. A trick marked *(derived)* has no direct source; it follows from the ones around it.

Source prefixes:
- `dz/` = the owner's production agent platform (private; cited by path only)
- `gs/` = https://github.com/developerz-ai/gold-standards-in-ai (`docs/`)
- `ssh/` = https://github.com/developerz-ai/mcp-ssh
- `cg/` = https://github.com/sebyx07/codegraph (the MCP server lol will most often host)
- `pc/` = the owner's machine-provisioning repo (private; cited by path only)
- `cl/` = shallow clones of opencode, codex, gemini-cli, crush, pi-mono, kimi-cli, qwen-code

Fits into: `docs/idea/03-agent-loop.md` (tools table, waiting), `12-architecture.md` (RAII, bounded buffers),
`15-contracts.md` §3 (tool schemas) and §9 (MCP). A list of the doc changes these imply is at the end.

---

## Section MCP

### Startup and lifecycle

1. **Connect every server in parallel, off the REPL thread; the REPL prompt shows immediately.** Each server gets its
   own deadline covering the whole handshake (spawn → `initialize` → every `tools/list` page). Do not put one timeout
   on each request. The first model request waits only for servers still connecting, up to a short cap (for example
   3 s). A server that misses it joins later (see trick 6). **Why:** N servers then cost one deadline, not N. A
   per-request timeout leaves the sum unbounded: a slow resolver plus three slow round trips each stays under it.
   kimi-cli does the same: MCP loads in the background and it waits once, before the first model call.
   — `dz/packages/agent/src/mcp/client.ts` (`MCP_CONNECT_DEADLINE_MS`, `connectMcpServers`);
   `cl/kimi-cli/src/kimi_cli/soul/toolset.py` (`defer_mcp_tool_loading`, `wait_for_mcp_tools`)

2. **A failed server never fails the session, and it is never silently absent.** Keep it as `failed{reason}`. Show
   it in the banner, and have the tool catalog name it (for example `github: down (connect_timeout)`). **Why:** if
   the agent cannot see a down server, it reads the smaller tool surface as "this capability does not exist" and
   invents a workaround instead of reporting a broken connector. The two places disagree on fail-loud vs continue.
   The answer that satisfies both is to continue but to name the server in the agent's own context.
   — `dz/packages/agent/src/mcp/mount.ts` header ("Unreachable is reported, never absent"); `gs/ai-agents/tools-and-mcp.md`

3. **Cache the last good `tools/list` per server on disk. Use it at startup, before the server answers.** Key the
   cache by a hash of only the fields that change which tools come back (command, args, env names, URL). Leave out
   timeouts and app version. Use a 30-day TTL. Write the cached definitions with the same key order as live ones so
   the switch from cache to live keeps the prompt prefix byte-identical. **Why:** startup no longer waits on slow
   servers, and the cached prompt prefix survives the reconnect. codex keeps a process-wide LRU of 32 catalogs with
   a 30 min TTL for the same reason.
   — `cl/opencode/packages/core/src/mcp/resilience.ts` (`SAVED_PREFIX`, `SAVED_TTL_MS`), `client.ts:908`;
   `cl/codex/codex-rs/codex-mcp/src/tool_catalog_cache.rs`

4. **Read every page of `tools/list` (`nextCursor`), and refuse a cursor the server already sent.** **Why:** reading
   only page one quietly dropped tools from paging servers, so an allow-list entry on a later page matched nothing.
   A repeated cursor is a pagination cycle. The connect deadline bounds a server that keeps minting new cursors.
   — `dz/packages/agent/src/mcp/client.ts` (`listAllTools`)

5. **Always call `tools/list`, even when the `tools` capability is `{}`. Skip `resources/list` and `prompts/list`
   unless their capability is advertised.** **Why:** an empty `tools` object is valid in the spec and still has tools.
   Listing an unadvertised capability makes some SDKs print debug noise to stdout on every catalog load.
   — `cl/crush/internal/agent/tools/mcp/tools.go` (`getTools`); `cl/opencode/packages/core/src/mcp/client.ts:681`

6. **Reconnect lazily, on demand, with backoff. Keep the server's last tools visible while it is down.** Use
   `retryAt = now + min(1 s·2^(n-1), 10 s)` after a server was connected. For a server that has never connected, use
   `2 s·4^(n-1)` for 6 tries, then stop. Reconnect only when a call needs the server, and under a per-server lock, so
   concurrent calls share one attempt. Retry `initialize`/`tools/list` at 250 ms and then 1 s on transient errors
   (ECONNRESET, 502/503, TypeError from fetch), within the deadline. Never retry `tools/call`. **Why:** most
   overloaded or restarting servers recover within a second. Retrying a call that may already have taken effect
   repeats the side effect. This matches lol's rule "never retry a tool by itself".
   — `cl/opencode/packages/core/src/mcp/resilience.ts` (`nextRetry`, `nextColdStartRetry`), `index.ts:694` (`revive`),
   `client.ts:422`

7. **Hot add/remove/restart without a restart: reconcile config against the running servers, single-flighted.** On a
   config change, diff the desired set against the running set:
   - remove servers that are gone;
   - start new ones;
   - restart a connected server only if its config differs from the one it connected with;
   - leave a server that is still starting alone if it started with the current config;
   - retry failed servers on every config write (this is the recovery path).

   Run one reconcile at a time. A write that lands mid-reconcile sets a dirty flag, and the running reconcile loops
   once more. **Why:** a burst of saves from an editor would otherwise stack overlapping init goroutines.
   — `cl/crush/internal/agent/tools/mcp/lifecycle.go` (`reconcile`, `Reinitialize`)

8. **Detect config changes by `stat()`, at turn boundaries and on `/mcp`, not with a watcher thread** *(derived, for
   low RAM)*. Before each model turn, compare `(mtime_ns, size, inode)` of `.mcp.json`, `~/.lol/config.toml` and any
   `[mcp]` include. Do the same when the REPL becomes idle. **Why:** it costs no thread, no inotify watch and no
   kqueue fd, and it works the same on Linux and macOS. codex uses a coalescing file-watcher crate. Doc 12's budget
   (idle RSS < 25 MB) favours polling at turn boundaries, because nobody needs a change to apply mid-stream.
   — pattern from `cl/codex/codex-rs/file-watcher/src/lib.rs` (coalesced notifications), adapted

9. **Handle `notifications/tools/list_changed` even when `listChanged` was not declared, and coalesce refreshes.**
   One refresh runs at a time. A notification that arrives during a refresh sets `pending`, and the loop runs once
   more. Swap in the complete new map atomically. **Why:** servers send it without declaring the capability. Two
   back-to-back notifications must not interleave half-built catalogs.
   — `cl/gemini-cli/packages/core/src/tools/mcp-client.ts:403-480` ("Listening anyway for robustness",
   `pendingResourceRefresh`); `cl/opencode/packages/core/src/mcp/client.ts:1071`

10. **A catalog change must not change the tool array sent to the model mid-session.** With the gateway (trick 11),
    `list_changed` updates only the catalog behind `mcp_search`. The tool definitions stay byte-identical, so the
    cached prompt prefix survives. Without a gateway, apply the new tools at the next user turn, never between two
    tool calls of one turn, and tell the model in one line (`[mcp] github: +2 tools`). **Why:** tool definitions sit
    at the front of the cached prefix. dz froze the catalog per session precisely "so the descriptors the model sees
    cannot shift mid-run (which would evict the prompt cache on every call)".
    — `dz/packages/agent/src/mcp/client.ts` (`McpClient.tools` docblock); `gs/ai-agents/context-budget.md`

### Context cost: deferred tools

11. **Above a threshold, mount MCP as a constant-size gateway instead of one tool per MCP tool.** Use three tools:
    - `mcp_search {query?, server?}`: every reachable tool as name, server and a one-line summary. `{}` lists
      everything. A query that matches nothing still lists every server with its tool count.
    - `mcp_describe {names[]}`: the full schemas, batched.
    - `mcp_call {name, args}`.

    Turn it on when MCP schemas exceed ~8 KB or ~25 tools; below that, mount directly. **Why (measured):** descriptor
    sizes differ by 50× (0.35 KB to 17.9 KB), so capping the tool count does not cap bytes. Name-only stubs were 24 KB
    of a 34 KB mount and grew with every server added. A first-party block was measured at ~38k tokens per step
    against ~800 for a gateway over a 47-tool connector. codex does the same (`ToolExposure::Deferred` plus a BM25
    `tool_search`).
    — `dz/packages/agent/src/mcp/mount.ts` header; `gs/ai-agents/context-budget.md`;
    `cl/codex/codex-rs/core/src/mcp_tool_exposure.rs`, `core/src/tools/handlers/tool_search.rs`

12. **`mcp_call` refuses a tool whose schema the model has not yet been shown in this run.** Return
    `call mcp_describe {names:["x"]} first`. **Why:** a lazy catalog otherwise invites calls built on invented
    arguments, and for a tool with side effects that means a real change made from a guess.
    — `dz/packages/agent/src/mcp/wrap.ts` (four properties, "a tool cannot be called blind")

13. **Rank `mcp_search` with BM25 over name, description and parameter names, cached until the catalog changes.**
    **Why:** this is cheap, deterministic and needs no embeddings. codex rebuilds the index only when its sources
    change.
    — `cl/codex/codex-rs/core/src/tools/handlers/tool_search.rs`

14. **Cap each server's schema bytes, and keep a total.** codex uses 8 KB per spec and 64 KB in total for plugin MCP
    tools; past that the tool goes behind search. **Why:** one oversized schema (a 17.9 KB verb) can cost more than
    twenty small tools. Bound the bytes, not the count.
    — `cl/codex/codex-rs/core/src/mcp_tool_exposure.rs` (`MAX_AGENT_PLUGIN_MCP_SPEC_BYTES`)

### Names and collisions

15. **Name rule: `mcp__<server>__<tool>`, limited to `[A-Za-z0-9_-]`, at most 64 chars. When cleaning changed a
    segment or the name had to be shortened, add `__<6-hex sha1(server\0tool)>`.** Clean each segment like this:
    - replace a disallowed character with `_`;
    - collapse runs of `_`, so a segment never contains `__`;
    - cap the server segment at 32 chars;
    - use `x` for a segment that cleans down to nothing.

    A clean name then has two `__` delimiters and a hashed name has three, so the two can never collide. **Why:** 64
    chars is the strictest limit among providers (Gemini wants `^[a-zA-Z_][a-zA-Z0-9_.:-]{0,63}$`; gemini-cli uses 63
    because of off-by-one behaviour). Hashing the raw identity keeps a name stable across restarts. Keep a reverse map
    from the wire name to `(server, raw tool)`. Never parse the wire name back.
    — `cl/crush/internal/mcpname/mcpname.go`; `cl/codex/codex-rs/codex-mcp/src/tools.rs`
    (`unique_callable_parts`, `CALLABLE_NAME_HASH_LEN=12`); `cl/gemini-cli/packages/core/src/tools/mcp-tool.ts`
    (`generateValidName`)

16. **When collisions remain, suffix them deterministically and never overwrite.** This covers a server that lists
    the same name twice, and a server name containing the delimiter. **Why:** the name the model is given must always
    be the name that resolves. An overwrite makes one tool unreachable without any error.
    — `dz/packages/agent/src/mcp/wrap.ts` (`planMcpMount` docblock)

17. **Name servers for what they reach (`db`, `browser`, `errors`), not for the vendor.** Use per-server
    `include_tools`/`exclude_tools`, where exclude wins. **Why:** the server name is prompt real estate in every tool
    name. Filters drop tools nobody uses from the standing context.
    — `gs/writing-for-agents/mcp-json.md`; `cl/gemini-cli/packages/core/src/tools/mcp-client.ts:2693`

### Calls, timeouts and results

18. **Two timeouts: a startup one (30 s, the whole handshake) and a per-call one (default 300 s).** The call timeout
    is `min(server's tool_timeout, the caller's requested timeout)`. Progress notifications reset an idle timer, but
    a hard cap stays. On timeout or Ctrl-C, send `notifications/cancelled {requestId}` and then drop the waiter.
    **Why:** codex defaults are 30 s and 300 s, and gemini-cli uses 10 min. A progress stream can keep a proxy alive
    forever without a hard wall. Cancelling a stdio server stops it from computing a long `explore` that nobody will
    read.
    — `cl/codex/codex-rs/codex-mcp/src/rmcp_client.rs:127` (`DEFAULT_STARTUP_TIMEOUT`, `DEFAULT_TOOL_TIMEOUT`),
    `connection_manager.rs:1673`; `cl/opencode/packages/core/src/mcp/client.ts:981`;
    `dz/packages/agent/src/mcp/stdio-transport.ts` (cancel notification)

19. **A large result goes to a file with a pointer, never in full and never silently cut.** If the serialized content
    is over the cap (use lol's 50 KB tool cap), write the full text to `tmp/lol/mcp/<id>.txt`. Return head + tail
    plus `full result: <path> (N bytes); read it with read offset=…`. Measure the result **serialized** (part overhead
    and escaping included), not the sum of the text: 100,000 empty parts measure zero by text. The hint depends on the
    tool:
    - read-only tool: "narrow the query";
    - tool with side effects: "this already ran; do NOT call again to see the rest, read the resource back".

    **Why:** a 3 MB search result overflowed the next request and stayed in every later request, because tool results
    are never rewritten. Re-asking a tool with side effects repeats the change.
    — `dz/packages/agent/src/mcp/result-bound.ts`; `cl/crush/internal/agent/tools/mcp/tools.go` (`capResult` →
    `shell.TruncateForPersist`)

20. **Cap a single JSON-RPC message at 16 MiB in the reader. Past that, fail the connection with "server is not
    framing its stream".** **Why:** an unframed or runaway server otherwise grows the line buffer without bound. That
    is the one MCP path that can blow lol's RSS.
    — `dz/packages/agent/src/mcp/transport.ts` (`MCP_MESSAGE_MAX_BYTES`)

21. **Do not validate results against `outputSchema`. Validate each listed tool on its own, and drop only the bad
    one.** **Why:** servers return results that break their own schema (one answers a 204 with nothing). Failing the
    call reports a completed action as failed. One malformed tool must not fail the whole list.
    — `cl/opencode/packages/core/src/mcp/client.ts:894,986`

22. **Keep at most one image and one audio part per result. Base64-decode only when the data is not already raw.**
    **Why:** some servers send raw bytes where the spec says base64, and decoding twice corrupts them. Every image is
    expensive context.
    — `cl/crush/internal/agent/tools/mcp/tools.go` (`toolResultFromCall`, `ensureRawBytes`)

### stdio transport and process hygiene

23. **Spawn a stdio server in its own process group (`setsid`/`setpgid`). On Linux set `PR_SET_PDEATHSIG`. Drain
    stderr continuously into the log ring.** **Why:** servers launch children (`npx` → node, wrappers → the real
    binary). Killing only the direct child orphaned 15+ processes in two days in one agent. A full stderr pipe stalls
    a chatty server. Keep the stderr tail: an unexpected exit is reported as `exit N` plus the last stderr lines,
    which usually name the cause (missing env var, bad path).
    — `cl/crush/internal/agent/tools/mcp/process_unix.go`; `dz/packages/agent/src/mcp/stdio-transport.ts`
    (`spawnStdioProcess`); `cl/opencode/packages/core/src/mcp/stdio.ts:17,178`

24. **Shut down in the spec order, then verify.** Close stdin, wait up to 2 s for the server to exit, send SIGTERM to
    the group, wait 2 s, send SIGKILL to the group, then poll `kill(-pgid,0)` until the group is gone. Report
    `survived` if it is not. Never trust `kill()` returning. Bound `wait()` too (Go's `WaitDelay=5s`): a descendant
    holding the pipe blocks `wait` forever. **Why:** one `proc.kill()` skipped the protocol step, missed
    grandchildren and never checked. A disposer cancelled the SIGKILL timer once the function returned, so members
    that ignored SIGTERM lived for days.
    — `dz/packages/agent/src/mcp/stdio-transport.ts` (`STDIO_SHUTDOWN_GRACE_MS`, `STDIO_KILL_GRACE_MS`);
    `dz/packages/kit/src/reap.ts` header

25. **Skip non-JSON lines on stdout and log them instead of dying.** Match responses by id, and ignore
    notifications you do not handle. Reject a line that never terminates past the 16 MiB cap. **Why:** many servers
    `print()` a banner or log line to stdout. Treating that as a fatal framing error kills a server that otherwise
    works.
    — `dz/packages/agent/src/mcp/stdio-transport.ts` ("the server may interleave notifications/log lines; both are
    ignored")

26. **Share one server process per (config hash, cwd) across the main agent and all subagents.** Pool connections by
    a key built from everything that changes behaviour (command, args, resolved cwd, env fingerprints). Close the
    connection when the last holder releases it. **Why:** lol runs up to 6 subagents. Six copies of a node-based MCP
    server is ~300-600 MB and breaks the 80 MB budget. opencode pools by an exhaustive key; codegraph runs one daemon
    per project root with an idle linger so it does not leak.
    — `cl/opencode/packages/core/src/mcp/pool.ts:68`; `cg/src/mcp/daemon.ts` header

### Env, secrets, auth, transports

27. **A stdio server gets a closed env floor plus its declared `env`, never all of lol's env.** The floor is `PATH
    HOME USER LANG LC_ALL TZ TMPDIR` plus proxy/CA variables. Expand `${VAR}` and `${VAR:-default}` in one forward
    pass, not with a regex. A plain `${VAR}` that is unset is **missing**: skip that server and name the variable
    (`fix: export VAR=…`); do not connect with an empty hole. **Why:** inheriting the env hands every third-party
    `npx` package lol's provider keys. A backtracking regex over `${x:-${x:-…` was quadratic on repo-authored text.
    An empty token produced confusing 401s instead of a named fix.
    — `dz/packages/agent/src/mcp/stdio-transport.ts` (`STDIO_ENV_FLOOR_NAMES`), `placeholders.ts`;
    `gs/writing-for-agents/mcp-json.md`

28. **Treat `.mcp.json` in a repo as executable config.** On the first run in a repo, and whenever a `command`, `url`
    or `args` entry changes, print it once in the banner and record its hash in `lol.db`. This is not a prompt
    (lol is yolo), just visibility. Warn on an unpinned `npx -y pkg` or `@latest`. **Why:** a hijacked package
    version is code execution on every machine with every `${VAR}` in its env block. Changes to a committed
    `.mcp.json` are supply-chain changes.
    — `gs/writing-for-agents/mcp-json.md` ("Pin every stdio package"); `dz/packages/agent/src/mcp/stdio-transport.ts`
    (why `.maintainer.yml` cannot name stdio)

29. **HTTP: Streamable HTTP first.** Echo `Mcp-Session-Id`. Treat 404 (or a 400 from a just-restarted server) on a
    session request as expiry: reconnect once and retry the list (not the call). Treat 405 on the GET leg as "no
    server push", not as an error. Send `DELETE` to terminate the session on close. **Why:** that is how stateless
    servers signal POST-only. A restart forgets sessions, and without the DELETE the server keeps the session until
    it expires it.
    — `dz/docs/idea/mcp.md` (405 decision); `cl/opencode/packages/core/src/mcp/client.ts:534,649`

30. **OAuth for HTTP servers.** On a 401, read `WWW-Authenticate` for the resource-metadata URL and the scopes
    (RFC 9728) instead of guessing well-known paths. Then:
    - use PKCE with a loopback redirect; register both `127.0.0.1` and `localhost`, because some servers rewrite one
      to the other;
    - reuse the earlier registered client and port, and fall back to an ephemeral port plus a new registration if
      that port is taken;
    - ignore callback hits that carry no OAuth parameters (prefetches, reloads);
    - refresh ahead of expiry, but only a refresh after a 401 signs the user out;
    - refresh only if the stored token is still the one you sent, because another process may already have
      refreshed it;
    - never show a token endpoint's response body (it can quote secrets);
    - store tokens in `lol.db` encrypted, or in the OS keychain.

    **Why:** each item is a production failure in one of the clones.
    — `cl/opencode/packages/core/src/mcp/oauth.ts` (lines 40-683)

31. **Describing tools for agents.** Every read tool is callable with `{}`. Error results carry `cause`, `retry`
    (`same call` / `after re-auth` / `never`) and `next` (the exact follow-up call). Descriptions are the routing
    signal: cut schema examples before you cut the "use this when…" sentence. Give side-effect tools honest
    `readOnlyHint`/`destructiveHint`. Prefer a skill plus a CLI over an MCP server for stateless jobs (`gh` instead
    of a GitHub MCP with dozens of schemas). **Why:** the result is the agent's only view. Required arguments the
    model cannot guess cost a describe round trip.
    — `gs/ai-agents/tools-and-mcp.md`, `gs/ai-agents/context-budget.md`, `gs/ai-agents/mcp-write-safety.md`,
    `gs/writing-for-agents/mcp-json.md`

32. **If lol is ever an MCP *server* (`lol mcp serve`), protect against orphaning.** Exit on stdin `end`, `close` **or
    `error`**, and destroy the stream. Take the ppid baseline at the very first instruction, and exit when `getppid()`
    changes. Exit if no `initialize` arrives within N s. **Why:** with socketpair stdin a dead client shows up as
    `error`, not `close`. The handler that ignored it pinned a core at 100% on a POLLHUP fd forever. A launcher
    killed in the first 100 ms reparented the server to init before it took its baseline, which blinded the
    watchdog.
    — `cg/src/mcp/stdin-teardown.ts`, `early-ppid.ts`, `ppid-watchdog.ts`, `startup-handshake.ts`

---

## Section FS/OS

### Spawning commands (`bash`)

1. **stdin = `/dev/null` for every shell command, always.** **Why:** commands that wait on a prompt otherwise hang
   until the timeout. ripgrep even guesses whether to search stdin from whether stdin is a pipe or a tty, so a
   leftover pipe makes `rg pattern` with no path read stdin and hang.
   — `cl/codex/codex-rs/core/src/spawn.rs:136-141`; `dz/apps/runner/src/git-spawn.ts` ("stdin is ignored unless
   explicit input is supplied")

2. **Force a non-interactive environment and apply it LAST, so neither the user's env nor the command can turn
   prompts back on.** The set (merged from codex, crush and gemini-cli):
   ```
   PAGER=cat GIT_PAGER=cat GH_PAGER=cat JJ_PAGER=cat MANPAGER=cat SYSTEMD_PAGER=  LESS=-FRX
   GIT_EDITOR=false EDITOR=false VISUAL=false JJ_EDITOR=false
   GIT_TERMINAL_PROMPT=0 GIT_ASKPASS= SSH_ASKPASS= GCM_INTERACTIVE=never GH_PROMPT_DISABLED=1
   DEBIAN_FRONTEND=noninteractive CI=1 (opt-out per config: some tests behave differently under CI)
   NO_COLOR=1 TERM=dumb COLORTERM=   (or TERM=xterm-256color + strip ANSI; pick one, see trick 14)
   PIP_NO_INPUT=1 NPM_CONFIG_YES=true HOMEBREW_NO_AUTO_UPDATE=1 (derived: same failure class)
   ```
   **Why:** with no tty, a credential prompt does not fail. It hangs until the run's ceiling kills it. With
   `GIT_TERMINAL_PROMPT=0`, git prints `terminal prompts disabled`, which the model can act on. `EDITOR=false` makes
   `git commit` without `-m` and `git rebase --continue` fail at once instead of hanging in vim.
   — `cl/codex/codex-rs/core/src/unified_exec/process_manager.rs:92` (`UNIFIED_EXEC_ENV`);
   `cl/crush/internal/shell/run.go:270` (`nonInteractiveEnvVars`); `cl/gemini-cli/packages/core/src/services/shellExecutionService.ts:603-663`;
   `dz/apps/runner/src/git-spawn.ts` (`NO_PROMPT_ENV`, "spread LAST")

3. **Neutralise git config that executes or prompts, through `GIT_CONFIG_COUNT`/`KEY_n`/`VALUE_n`.** Append to any
   existing count; do not reset it. Pin `core.pager=cat`, `core.editor=`, `sequence.editor=`, and optionally
   `core.fsmonitor=`. Also set `GIT_NO_LAZY_FETCH=1`. Leave the user's `credential.helper` and hooks alone by default
   (yolo means the user's own git), but offer `[bash] harden_git=true`. **Why:** a repo's `core.fsmonitor`,
   `core.sshCommand` or `filter.*.clean` is a command git runs on `git status`. A cloned partial repo can trigger
   lazy fetches.
   — `cl/gemini-cli/packages/core/src/services/shellExecutionService.ts:625-655`; `cl/crush/internal/shell/gitconfig.go`

4. **`GIT_OPTIONAL_LOCKS=0` on every git command lol itself runs for context** (branch, status summary, snapshot
   probes). **Why:** `git status` takes `index.lock` to refresh stat info. lol's background probe then makes the
   user's or the agent's concurrent `git commit` fail with "index.lock exists".
   — `dz/apps/runner/src/repo-serviceability.ts:166`

5. **`LC_ALL=C` when lol parses a tool's message. Keep the user's locale (or `C.UTF-8`) for the model's commands.**
   **Why:** parsing `git`'s English error text breaks under a German locale. A missing or POSIX locale mangles
   non-ASCII in python, ruby and perl pipelines, so do not force `C` on the agent's commands.
   — `dz/apps/runner/src/worktree-store.ts:424`; `dz/packages/tools/src/code/shell-env.ts` (locale rationale);
   codex forces `LC_ALL=C.UTF-8`

6. **Strip lol's own secrets and session plumbing from child env. Add an identification variable.** Remove the
   provider API keys lol read from `~/.lol/config.toml` or env (`ANTHROPIC_API_KEY`, `OPENAI_API_KEY`,
   `OPENROUTER_API_KEY`, …) unless the user lists them in `[bash] pass_env`. Remove `LOL_*` internal sockets. Set
   `LOL_AGENT=1`, `LOL_SESSION_ID` and `LOL_TOOL_CALL_ID`. **Why:** yolo means the user's own credentials for
   gh/git/cloud, but lol's provider key is lol's. A nested `lol` must know it is nested (no REPL, no second judge),
   and hooks and `heavy --label` can correlate. codex scrubs its launch context and injects `CODEX_TOOL_CALL_ID`.
   crush strips its multiplexer variables so a child does not attach to the parent's pane. gemini-cli sets
   `GEMINI_CLI=1`.
   — `cl/codex/codex-rs/protocol/src/shell_environment.rs` (`scrub_non_inheritable_env_vars`,
   `set_tool_call_id_env_var`); `cl/crush/internal/shell/run.go` (`withoutHerdrEnv`);
   `dz/packages/tools/src/code/shell-env.ts` (why a prefix denylist is not enough)

7. **Clear `DISPLAY` and `DBUS_SESSION_BUS_ADDRESS` for model commands (configurable).** **Why:** on a desktop
   session, `git` credential helpers, `gpg` pinentry and `xdg-open` otherwise pop GUI dialogs that block the command
   off-screen until the timeout.
   — `cl/gemini-cli/packages/core/src/services/shellExecutionService.ts:661`

8. **Every command runs in its own process group / session (`setsid`), with `PR_SET_PDEATHSIG(SIGTERM)` on Linux.**
   Re-check `getppid()` after `prctl` to close the fork/exec race. Boost.Process v2 needs a custom initializer for
   `setsid` plus the prctl in the child (`on_exec_setup`). **Why:**
   - a tree kill needs `kill(-pgid)`;
   - zsh/bash job control in sourced rc files can send SIGINT to the parent's group and crash lol;
   - `setsid` also drops the controlling tty, so `ssh`/`sudo` cannot open `/dev/tty` to prompt;
   - pdeathsig means a SIGKILLed lol does not leave builds running.
   — `cl/codex/codex-rs/utils/pty/src/process_group.rs`, `core/src/spawn.rs:107-133`; `cl/crush/internal/shell/run.go`
   (`execHandlerOption` comment)

9. **The kill ladder is shared by bash, background tasks and MCP stdio, and it is verified.**
   1. SIGTERM the group and the direct child (the child covers the window before `setsid` runs).
   2. Keep SIGKILL armed on a timer that outlives the function's scope.
   3. Poll liveness every ~50 ms during the grace.
   4. SIGKILL any survivor.
   5. Return `gone | killed | survived`.

   Use a 2 s grace for short commands and 5 s for anything that might be writing a commit. On **macOS**, send
   `SIGSTOP` to the group before SIGKILL, and retry a denied group signal against each member. **Why:** a disposer
   that cancelled the SIGKILL timer leaked one process per timeout for days. macOS signals group members one by one
   after releasing the group lock, so a killed child can wake its shell, and `a; b` starts `b` during cancellation.
   Linux holds `tasklist_lock` and does not have this race.
   — `dz/packages/kit/src/reap.ts`; `cl/pi-mono/packages/coding-agent/src/utils/shell.ts:326-341`;
   `cl/codex/codex-rs/utils/pty/src/process_group.rs` (macOS retry)

10. **Wait for process exit, not for pipe EOF. After exit, give the pipes ≤ 2 s (codex: 50 ms) and then close the read
    end.** Say so in the result: `[output cut: a process outside the command's group still holds stdout]`. **Why:**
    `cmd &` and daemons inherit stdout. Waiting for EOF hangs the tool call for as long as the daemon lives. Closing
    the read end means the holder gets SIGPIPE at its next write, so say that too.
    — `dz/packages/tools/src/code/foreground-exec.ts:116-127`; `cl/pi-mono/packages/coding-agent/src/core/tools/bash.ts:181`;
    `cl/codex/codex-rs/core/src/unified_exec/process_manager.rs` (`POST_EXIT_CLOSE_WAIT_CAP`)

11. **Timeout = silence plus novelty, not wall clock.** Kill a foreground command after 120 s without **new** output,
    where a line counts as new only if its 64-bit hash is not among the last ~256 lines. Keep the explicit
    `timeout_ms` as a wall clock only when the model passes one. **Why:** an 11-minute build was SIGKILLed at 120 s
    while it was still printing. `until curl …; do echo waiting; sleep 2; done` printed forever and was never killed
    by a byte counter. lol's current 10 min wall default both kills slow builds and waits too long on hung ones.
    — `dz/packages/tools/src/code/foreground-exec.ts:22-37`, `output-novelty.ts`

12. **Auto-background instead of timing out.** If a foreground command is still running at its foreground window
    (opencode 2 min, crush 60 s, mcp-ssh 2 s inline), move it to a background task (`bg_N`) instead of killing it.
    Return the head + tail so far and "still running as bg_3; you will be woken when it exits". **Why:** the model
    cannot know in advance whether `bun install` takes 5 s or 5 min. Killing it wastes the work, and blocking wastes
    the turn. This fits lol's existing `background` and wake semantics.
    — `cl/opencode/packages/core/src/tool/plugin/shell.ts:35,95`; `cl/crush/internal/agent/tools/bash.go:60`
    (`DefaultAutoBackgroundAfter`); `ssh/docs/architecture.md` ("inline, then background")

13. **Background tasks are watched for 1 s for a fast failure before the call returns. Waits have filters that
    always settle on exit.**
    - `background:true` waits ~1 s. If the command already exited (bad flag, port in use), return the exit code and
      output now, not a task id.
    - Waiting on a long-running task takes `{match?: regex, wait_ms ≤ 300000}`, but process **exit always settles
      the wait whatever the filter says**, and the result reports `filtered_out: N`.
    - Cap running tasks (crush: global and per-session caps). Keep finished output under a byte budget, oldest
      evicted first.
    - Kill every task on session exit, and record pgids in `lol.db` so the next start can reap orphans (FS/OS
      trick 37).

    **Why:** a filter that matches only "ready" stays silent through a crash loop, and silence looks like still
    running. Without the 1 s check, the model polls a task that died at once.
    — `cl/crush/internal/agent/tools/bash.go:65` (`backgroundFastFailWait`), `cl/crush/internal/shell/background.go`;
    `dz/packages/tools/src/code/background.ts` header

14. **Output capture: head + tail in RAM, the whole stream spilled to a file only once it overflows.**
    - Drain both pipes to the end, so the child never blocks on a full pipe.
    - Open the spill file at the **first overflow** and write the buffered head + tail into it; a command that never
      overflows never touches disk.
    - Await each write inside the read loop, so a slow disk back-pressures the pipe instead of buffering in memory.
    - The marker names the file and the line where the gap starts: `… 18,233 lines elided; read tmp/lol/out/7.log offset=2001`.
    - Strip ANSI before cutting. A cut in the middle of an escape sequence bleeds styling, and colour bytes alone must
      not push output over the cap.

    **Why:** the tail is where compilers and test runners print the failure. Head-only clipping made exactly that
    unreachable. A gigabyte of build spew stays O(cap) in memory.
    — `dz/packages/tools/src/code/exec-capture.ts`, `spill.ts`; `cl/crush/internal/shell/truncate.go`
    (`TruncateForPersist`)

15. **Bound the spill directory by age and by total size. Sweep it once per process, not once per command.** crush
    keeps files for a few days with a directory cap and drops the oldest early. dz uses a per-workspace budget and
    then keeps head + tail only. Exclude the spill directory from grep and glob walks. **Why:** a busy afternoon of
    large output fills the disk well inside any retention window. A later search must not match text in old logs.
    — `cl/crush/internal/shell/truncate.go:27-47`; `dz/packages/tools/src/code/spill.ts`

16. **Collapse `\r` progress redraws to the final segment of each line before counting lines and bytes**
    *(derived)*. Also drop control bytes other than `\t\n\r` and U+FFF9..U+FFFB. **Why:** `pip`, `cargo`, `curl`
    and `docker pull` redraw one line thousands of times, which eats the cap with progress bars and fakes "new
    output" for the silence detector. Stray control bytes break terminal width calculations.
    — `cl/pi-mono/packages/coding-agent/src/utils/shell.ts:259` (`sanitizeBinaryOutput`); the `\r` collapse is derived

17. **Binary output from a command: sniff the first 8 KB (with a NUL byte → binary). Stop decoding and report
    `[binary output, N bytes]`.** Decode text as UTF-8 with replacement. **Why:** `cat a.png` or a `curl` of a tarball
    otherwise puts megabytes of mojibake into context. gemini-cli sniffs the streamed chunks.
    — `cl/gemini-cli/packages/core/src/services/shellExecutionService.ts:811-823`; `dz/packages/tools/src/code/text-file.ts`

18. **Exit status: report `128+signo` for a signal death, never a flat 1 or a 0.** When a SIGKILL arrives that lol did
    not send, add `(killed by SIGKILL; not by lol: likely the OOM killer)`. **Why:** without the note the model reads
    an OOM kill as a test that chose to fail, and debugs the repo.
    — `dz/packages/tools/src/code/foreground-exec.ts:102-115`; `cl/pi-mono/packages/coding-agent/src/core/tools/bash.ts:186`

19. **Persist cwd without a long-lived shell.** Run each command as `bash -c '<cmd>\n__rc=$?; pwd -P >&3; exit $__rc'`
    with fd 3 as a private pipe. If the reported dir exists, it becomes the session cwd. Do not use an interactive
    shell by default; offer `[bash] login_shell=true` for `bash -lc` (mise/nvm/rbenv). **Why:** a persistent PTY
    shell costs a process plus a PTY and breaks on `exit`. A bare `sh -c` is fast and has no rc files. Without opt-in
    rc sourcing, version managers do not resolve. The fd-3 trick keeps `pwd` out of the model-visible output.
    — `ssh/src/jobs/shell.rs` (bare `sh -c` default, `interactive` opt-in); the cwd-via-fd-3 detail is derived

20. **Avoid a PTY unless the command needs one.** On macOS a PTY library leaked one `/dev/ptmx` master per spawn
    until `kern.tty.ptmx_max` (511) ran out, after which nothing could open a terminal. If colour is wanted, set
    `FORCE_COLOR=1 CLICOLOR_FORCE=1` on a pipe instead of using a PTY. **Why:** PTYs cost fds and kernel slots, and on
    macOS they are capped.
    — `cl/gemini-cli/packages/core/src/services/shellExecutionService.ts:1066-1090`; `cl/crush/internal/shell/run.go:203-226`

21. **On macOS, close inherited fds in the child** (`closefrom(3)` on Linux ≥ 5.9/glibc 2.34, or iterate on macOS).
    Open every fd in lol with `O_CLOEXEC`. **Why:** a leaked socket or SQLite fd in a long-lived child (a dev server)
    keeps lol's resources alive after lol exits, and holds the database lock.
    — `cl/codex/codex-rs/core/src/spawn.rs:128` (`close_inherited_fds_except`)

### Reading files

22. **Binary sniff: NUL in the first 8 KiB → binary.** This is git's own `buffer_is_binary` rule, so lol agrees with
    `git diff`. Use the same function for `read`, `grep` fallback and `edit`. **Why:** grep that `.text()`-ed every
    file returned junk hits on PNGs while `read` refused the same file. Two binary checks drift.
    — `dz/packages/tools/src/code/text-file.ts` (`BINARY_SNIFF_BYTES`)

23. **Strict UTF-8 decode that keeps the BOM.** Not UTF-8 → try the locale encoding, then report
    `encoding: latin1 (lossy)`, or refuse editing. **Why:** a decoder that strips the BOM made every read → replace →
    write delete it. For bytes that are not UTF-8, the system code page beats statistical detection, which
    misclassifies legacy code pages.
    — `dz/packages/tools/src/code/text-file.ts`; `cl/qwen-code/packages/core/src/utils/systemEncoding.ts`

24. **Size caps by purpose: read whole up to 5 MiB, page bigger files by line through mmap, and refuse `edit`/`write`
    above 5 MiB.** Cap one line at ~2,000 chars in the numbered view. Offer `char_offset` to read a single giant line
    in 60k slices. **Why:** a multi-GB log read whole was the process's memory limit. A minified bundle is one
    50 MB line that a line-based pager cannot split.
    — `dz/packages/tools/src/code/text-file.ts` (`TEXT_WHOLE_MAX_BYTES`), `dz/docs/idea/tools.md`
    (`gh.repo.read_file` `char_offset`); `12-architecture.md` already plans mmap

25. **A missing path gets "did you mean" with ≤ 5 similar siblings. A directory gets a capped listing (≤ 200 entries
    plus "N more; use glob")** **Why:** a short name matches everything and turns the hint into a directory dump.
    A vendored directory with 50k entries inside an error message eats the context window.
    — `dz/packages/tools/src/code/text-file.ts` (`MISSING_FILE_HINT_MAX`, directory-error cap)

26. **macOS filename spellings: on ENOENT, retry with these variants.**
    - U+202F/U+00A0 (narrow no-break space, no-break space) ↔ a plain space, for screenshot names like
      `Screenshot … at 10.15.32 AM`;
    - NFC ↔ NFD (decomposed accents from HFS+ and older APFS tools);
    - a straight ↔ a curly apostrophe;
    - `~` expansion.

    **Why:** the model types plain ASCII and the file name is not ASCII, so the read fails and the model concludes
    the file does not exist.
    — `cl/pi-mono/packages/coding-agent/src/core/tools/path-utils.ts:36-95`

### Editing and writing

27. **Stale-read guard.** Record `(mtime_ns, size)` when the model reads a file. Have `edit`/`write` refuse if the file
    changed since then: `modified since you read it at …; read it again`. `edit` on a file never read is allowed for
    a unique exact match (lol's edit already fails loudly on a miss), but `write` over an existing unread file is
    refused. **Why:** formatters, the user's editor or a parallel subagent changed the file. Writing a whole file
    from a stale view silently reverts their change.
    — `cl/crush/internal/agent/tools/write.go:79`, `edit.go:305-312`; `cl/gemini-cli/packages/core/src/tools/edit.ts:578`

28. **Serialise mutations per real path; let different files run in parallel.** Key the lock on
    `realpath(deepest existing ancestor) + leaf`, case-folded on case-insensitive volumes (macOS default). **Why:**
    lol runs tool calls in parallel. Two `edit`s to one file in one turn otherwise race read → modify → write, and
    one is lost. A file that does not exist yet has no realpath, so `a.txt` and `A.txt` would get separate queues
    on macOS.
    — `cl/pi-mono/packages/coding-agent/src/core/tools/file-mutation-queue.ts`

29. **Atomic, durable write.** Write `.<name>.lol-<rand>` in the **same directory** with `O_CREAT|O_EXCL|O_CLOEXEC`,
    then `fchmod` it to the original mode (and `fchown` if lol is root). Write, `fsync`, then `rename`. Skip the
    directory fsync. If the target is a symlink, write through to `realpath(target)` so the link survives. If the
    target has hard links (`st_nlink > 1`), write in place instead of renaming, so the other links see the change.
    **Why:**
    - temp + rename gives readers all or nothing;
    - without the `fsync` a power loss leaves the new name pointing at zero bytes (eight state files had this bug);
    - renaming over a symlink replaces the link with a regular file;
    - a temp file in `/tmp` fails with EXDEV across filesystems.
    — `dz/apps/runner/src/durable-write.ts`; mode/symlink/hard-link handling is *(derived)* from
    `dz/apps/runner/src/confined-write.ts` (hard-link notes)

30. **Keep the file's conventions.** Keep the BOM if the old file had one, and keep the dominant line ending (match
    on LF-normalised text, then map offsets back by counting CRLFs). Keep the trailing-newline state. **Why:** the
    model never reproduces an invisible BOM. A write that drops it flips the encoding signature for every later
    tool. Normalising CRLF turns the whole file into a diff.
    — `dz/packages/tools/src/code/write.ts` (G8); `cl/pi-mono/packages/coding-agent/src/core/tools/edit-diff.ts:22-41,726`;
    `cl/qwen-code/packages/core/src/tools/write-file.ts:384-615`

31. **Refuse writes that are corrupt or the model's mistake.** Each refusal names the fix:
    - **Pasted read prefixes:** a run of `12: text` lines lol's `read` added, unless the old file already had such a
      run.
    - **Escaped breaks:** a literal `\n` followed by a comment continuation on a comment line, or `&#10;`.
    - **XML-escaped arguments:** when an edit's `old` matches nothing, retry it XML-unescaped. One model failed
      21.7% of edits from sending `&#10;`/`&quot;`.
    - **Hand-edited lockfiles:** `package-lock.json`, `bun.lock`, `Cargo.lock`, etc. Name the regenerate command.
      Only a pure deletion that resolves conflict markers is allowed. 138 hand edits in 72 h, 75 never followed by
      an install.
    - **Omission placeholders:** `// ... rest of code` (already in lol's contracts).

    **Why:** every one of these leaves a success result over a corrupted file that no gate catches.
    — `dz/packages/tools/src/code/write.ts`, `escaped-break.ts`, `xml-escapes.ts`, `lockfile-guard.ts`

32. **Fuzzy edit rungs must refuse a match that is too large.** Refuse when the matched span is ≥ max(old + 3, 2×old)
    lines or > max(old + 500, 4×old) chars. Fold typographic punctuation one char to one char (quotes, dashes,
    NBSP → space), so a match is always a literal slice of the file. **Why:** a loosened comparison landed a short
    quote on a region the model never saw whole, and the replacement deleted the rest while reporting success.
    — `dz/packages/tools/src/code/edit-match-guards.ts` (after opencode's thresholds)

33. **Never write inside `.git/` with `edit`/`write`.** `bash` stays open. **Why:** everything under `.git` is
    configuration git **executes** (hooks, `core.fsmonitor`, `filter.*`). For a yolo agent the risk is less an attack
    than a model "fixing" a hook and breaking every later commit. lol's `/undo` snapshot store also lives outside the
    repo for this reason.
    — `dz/packages/tools/src/code/git-dir-guard.ts`

### Search and walk (`grep`, `glob`)

34. **Walk with prune-on-descend, `.gitignore` scopes loaded as you descend, and never follow symlinks.** Use a git-
    exact ignore matcher (`**`, anchoring, `dir/`, `!`). The deepest scope wins, and an ignored directory is never
    entered. Fixed prunes: `.git node_modules .venv target dist build .next coverage __pycache__` plus credential
    directories (`.ssh .aws .gnupg .kube .docker`). Open `.gitignore` with `O_NOFOLLOW` and skip one over 5 MiB
    (log it). **Why:** walk-then-filter visited ~51k entries per call only to drop them. A hand-written matcher that
    dropped `!` and `**` got real repos wrong. Following symlinks loops (`a -> b -> a`) or escapes the repo.
    — `dz/packages/tools/src/code/walk.ts`, `gitignore.ts`

35. **Start the walk at the glob's longest literal directory prefix.** `src/api/**/*.ts` walks only `src/api`.
    **Why:** measured 2 ms against 267 ms on a 6.7k-file checkout.
    — `dz/packages/tools/src/code/walk.ts:114-124`

36. **Grep: use `rg --json` when it exists, and spawn it with stdin=/dev/null and an explicit path (`.`).** In the
    Boost.Regex fallback, refuse nested quantifiers (`(a+)+`, star height ≥ 2) before compiling, with a message
    naming what to write instead. Skip files over 5 MiB and binaries (FS/OS trick 22). **Why:** a backtracking engine
    cannot be interrupted mid-match, so one `(a+)+$` pins a core forever. rg is linear-time. The fallback needs the
    guard; rg does not.
    — `dz/packages/tools/src/code/regex-guard.ts`; `cl/codex/codex-rs/core/src/spawn.rs:136`

### Process bookkeeping across crashes

37. **Keep a pgid ledger in `lol.db`, and reap at startup.** Store `(pgid, pid_start_time, session, cmd_hash)` for
    every spawned group. At startup, signal groups whose leader is still alive **and** whose start time matches
    (`/proc/<pid>/stat` field 22 on Linux, `proc_pidinfo(PROC_PIDTBSDINFO).pbi_start_tvsec` on macOS). Mark rows
    whose process is gone as `failed: lol restarted`. On Linux ≥ 5.3, prefer `pidfd_open` + `pidfd_send_signal` to
    close the pid-reuse race. **Why:** macOS has no `PR_SET_PDEATHSIG`, so a crashed lol leaves dev servers and builds
    running. A bare pid can be reused, so check the start time before you signal. mcp-ssh's reaper reconciles
    "running" rows after a restart the same way.
    — `dz/apps/runner/src/git-spawn.ts` (`PgidSink`), `dz/packages/kit/src/reap.ts` (the pidfd note);
    `ssh/docs/architecture.md` (reaper, restart reconcile)

38. **Don't put command text in task ids, filenames or listings.** Use `bg_<seq>` or `job-HH-MM-SS` with an optional
    model-given title. **Why:** a command line can carry a pasted secret (`curl -H "Authorization: …"`), which would
    then leak into ids, log names and `task list` output.
    — `ssh/docs/architecture.md` (job ids)

39. **Scrub known secret values from output before the cap, as a stream.** Scrub every value lol knows is secret and
    at least 8 chars long (its provider keys and env values marked secret in config). Match each value in every
    spelling it can appear in: literal, base64 (also wrapped across lines), hex, and percent-encoded in either hex
    case. Merge overlapping matches into one `[REDACTED:NAME]`. **Why:** capping first cut a value in half, and the
    other half survived in the tail. `echo $KEY | base64` carried a value out untouched.
    — `dz/packages/tools/src/code/secret-scrub.ts`, `exec-capture.ts` (scrub before cap)

---

## Section Other (low RAM, robustness)

1. **Bound the primitive, not the call site.** For every cache, registry or table lol keeps, ask what its unit of
   work is and what its real lifetime is. A per-turn object owned by a session-long structure is the leak. Every
   confirmed leak found in one production sweep had exactly this shape. Put idle TTL plus a hard cap **inside** the
   primitive. Applied to lol: the background task table, MCP result spill index, edit stale-read map, and the
   interned path pool.
   — `dz/docs/standards/long-running-resources.md`

2. **Drain or close every HTTP body you discard (MCP over HTTP, `fetch` tool, provider errors).** An unread body holds
   its socket until it is destroyed. With Beast, read the body to the limit or close the stream on the error path.
   — `dz/docs/standards/long-running-resources.md` rule 6

3. **Liveness watchdog in a separate process, not a thread** (only if lol ever runs as a daemon or MCP server). A
   main thread wedged in a non-yielding loop starves timers and signal handlers. A child that gets a heartbeat byte
   on stdin and SIGKILLs the parent after N s of silence is the only reliable recovery.
   — `cg/src/mcp/liveness-watchdog.ts`

4. **The heavy queue fails open.** If the ledger is unusable, run the command directly, but print why and the fix
   on stderr. The queue must never block work. Run bun-based wrappers with `--no-env-file`, because bun otherwise
   loads the current repo's `.env` into the wrapper and its child. lol itself must never auto-load a `.env` from cwd
   into its own env.
   — `pc/bin/heavy`

5. **Refuse secrets in the user's prompt before they reach the model or the transcript.** Match a known prefix only
   when a key-shaped body follows it, scan the raw input, and never echo the value. A lol `UserPromptSubmit`-style
   guard: tokens pasted because a session asked for one ended up in plaintext history.
   — `pc/scripts/hooks/secret-guard.ts`

6. **Keep worktrees under `<repo>/.claude/worktrees/` (for lol: `<repo>/.lol/worktrees/`), never as siblings.**
   Sibling `../repo-x` checkouts were invisible to cleanup and reached 3 GB with stale branches.
   — `pc/scripts/hooks/worktree-guard.ts` (fits lol's 06-worktrees doc)

7. **Order the prompt by what changes, and pin prefix stability with a test.** Sort keys when serialising tool
   schemas and MCP catalogs. Put no timestamp or counter before the history. A test asserts the first N bytes are
   identical across two builds with different per-turn state. A map serialised in non-deterministic order is a silent
   cache-buster.
   — `gs/ai-agents/context-budget.md`

8. **Measure the standing tool surface in CI.** A test serialises the tool array (built-ins plus the gateway) and
   fails above a byte budget. Generate the numbers in the docs; do not hand-copy them.
   — `gs/ai-agents/context-budget.md`; `dz/packages/agent/src/mcp/mount.ts` (`scripts/docs/tool-surface-inventory.ts --check`)

9. **Batch tools need a total output budget, not just a per-entry cap.** `read_many` of 20 × 60k or `multi_bash` of
   50 × 2 streams was 1.2M-4M chars in one result, past any window. Keep every entry's slot and replace content past
   the budget with a one-line "omitted; call X". Size it at ≤ ¼ of the smallest supported window.
   — `dz/packages/tools/src/code/output-bounds.ts`

10. **Glob paging reuses a snapshot only while a mutation counter has not moved.** Bump it at the end of every
    write/edit/bash and on background start/exit. Page 0 always walks fresh. Re-walking per page was
    O(pages × tree).
    — `dz/packages/tools/src/code/glob-cache.ts`

11. **Inject time into tests, never wall clock.** Silence kills, wait deadlines and backoff read an injected clock.
    Tests assert what was *armed*, not how long it took, because wall-clock tests failed on a starved CI box. With
    Asio, pass the executor's timer type through, or wrap `steady_clock` behind an interface.
    — `dz/packages/tools/src/code/foreground-exec.ts:133-147`

12. **Exit codes and kill reasons are part of the result text.** Say why lol killed a command (`silence 120s`,
    `wall 600s`, `user Esc`) under its stderr tail, on one line. Pressure warnings (RAM, disk) get one line per
    episode, not one per poll.
    — `dz/packages/tools/src/code/foreground-exec.ts:45-100`

---

## Implied doc changes (for folding)

- **03 tools table / 15 §3 `bash`:**
  - `timeout_ms` becomes a silence window (default 120 s, with novelty) plus an optional wall clock;
  - a foreground command auto-backgrounds at its window instead of being killed (FS/OS 11, 12);
  - `background:true` checks for a fast failure for 1 s (FS/OS 13);
  - a wait filter always settles on exit (FS/OS 13);
  - stdin=/dev/null (FS/OS 1);
  - the env block (FS/OS 2-7) and cwd via fd 3 (FS/OS 19).
- **03 / 15 §3 `read`:** BOM kept, git binary rule, a 5 MiB whole-file cap with mmap paging, `char_offset` for giant
  lines, macOS name variants on ENOENT (FS/OS 22-26).
- **15 §3 `edit`/`write`:** stale-read guard, per-path mutation lock, atomic and durable write keeping mode, symlinks
  and hard links, the refusal list (FS/OS 27-33).
- **15 §3 `grep`/`glob`:** walk rules and the regex guard (FS/OS 34-36).
- **15 §9 MCP:** replace "`initialize` → `tools/list` at session start (parallel, 10 s timeout each)" with the whole
  handshake under one 30 s deadline per server, running off the REPL path, using the cached catalog, a 3 s
  first-turn wait, and lazy reconnect with backoff (MCP 1-6). Add:
  - hot reload: stat at turn boundaries plus a reconcile (MCP 7-10);
  - the gateway above ~8 KB / 25 tools (MCP 11-14);
  - the name rule (MCP 15-16);
  - timeouts, cancellation and the large-result spill (MCP 18-22);
  - stdio process rules and the env floor (MCP 23-27);
  - HTTP session and OAuth notes (MCP 29-30);
  - one pooled server per (config, cwd) shared by subagents (MCP 26).
- **12 RAII:** one shared, verified kill ladder for bash, tasks and MCP (FS/OS 8-10), plus the pgid ledger and
  startup reaping (FS/OS 37). The `heavy_slots` ledger already uses the same pattern.
- **Conflict to settle:** 03 says "lol never retries a tool by itself". Keep that for `tools/call`, but allow
  transport-level retries of `initialize`/`tools/list` (MCP 6). They are read-only handshakes, not tool calls.
