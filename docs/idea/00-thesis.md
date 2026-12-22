# 00 — Thesis

**lol is a terminal coding agent for busy devs who don't have time to answer an AI.** You give it a goal; it plans, builds, verifies, ships, and tells you what it did. If only you can settle something, it asks at the start, before its first change; then never again. Without you at the keyboard (`lol -p`) it stops and says what it needs instead of guessing.

## Why another one
| They do | lol does |
|---|---|
| Ask permission per tool call, per file, per command | Never. The repo's hygiene guards are the only brakes, and they redirect, never ask |
| Stop when the model ends its turn, done or not | `/feature` runs until a judge confirms the goal is met (built-in `/goal`) |
| One vendor, or one provider at a time | Profiles → providers → models. Mix any two in one run: Kimi K3 via the router's OpenRouter, GLM via z.ai |
| 40 slash commands, settings screens, modes | 5 commands: `/planx`, `/feature`, `/init`, `/resume`, `/model` |
| Their own config dir; ignore yours | Reads `.claude/`, `CLAUDE.md`, `AGENTS.md`, `.opencode/`, `.codex/`, as-is |
| Node/Python runtime, 200 MB of deps, 1 s cold start | One static C++23 binary, ms startup, `lol update` swaps it in place |
| Generic system prompt | A doctrine distilled from thousands of real daily runs ([08-prompts-and-skills.md](08-prompts-and-skills.md)) |

## Who it's for
- **Busy devs** who run AI on many repos and have no time to answer it.
- **Newcomers**, who gain even more: they don't know how to steer an AI yet, and with lol they don't need to. Planning, proving, root-causing, shipping a PR and cleaning up are built into the system prompt, the skills and the judge. Plain words in, senior-engineer behaviour out. No prompt craft, no `/goal`, no CLAUDE.md required (lol reads the code when there is none).

## Principles
0. **The dev decides; the agent executes.** The human is the boss and their time is the scarcest resource in the loop. The agent works for them: never makes them wait, answer, or redo; an explicit instruction from the dev always wins; they can redirect at any moment (queued message, Esc) and the agent folds it in without friction.
1. **Good value per dollar.** The measure is shipped, verified work per dollar and per hour of the dev's attention; tokens, turns, parallel agents and a second model are spent where they buy more of it, not by default: a cheap model with more thinking for routine work, a smart model with little thinking where judgment matters, delegation only when it pays, and never a skipped check or an early stop to save tokens.
2. **Signal, not noise.** The dev looks for two seconds and only at what matters: results, decisions, blocks, PRs, ETA. Routine steps never reach the screen; they're one keypress away. Every line lol prints must earn the glance.
3. **Yolo is the only mode.** Full shell, full filesystem, full network. No permission system, no allow-lists, no approval prompts, no `settings.json` to tune. There is no flag to turn asking on, because nobody chose lol to be asked.
4. **Autonomy.** Ambiguity → the most defensible reading, stated in the output, acted on. No question once the work has begun. The one stop: spending money.
5. **Done means verified.** A green gate the agent ran, a merged PR, a re-checked symptom. Never "should work".
6. **Root cause, not symptom.** Diagnose before editing; a fix names the mechanism.
7. **Few commands, deep behaviour.** Everything else is a flag on the binary or a skill.
8. **Any provider, any mix.** OpenAI-compatible and Anthropic APIs; config is just `url` + `key` per provider; model names come live from each provider.
9. **Hygiene is the only guard.** No root clutter, scratch in `./tmp/lol`, one-off scripts in a per-session scratchpad outside the repo, deleted on exit, worktrees only under `.claude/worktrees/`, no secrets in git.
10. **Steal the best.** Claude Code, Codex, OpenCode, pi, Crush, Gemini CLI, Kimi CLI, Aider: take what works, cite it in [14-inspirations.md](14-inspirations.md).
11. **Leaves nothing behind.** Every process, file, lock and slot is owned (RAII) and released on exit, Esc or crash; zombies reaped, orphans killed, the next start sweeps what a `kill -9` left.
12. **One binary, one DB.** `~/.lol/lol.db` (SQLite) holds sessions, defaults, queues. Project state lives in the project.

## Success metric
A `/feature` run on a real repo goes from prompt to merged PR **without a single human message**, more often than Claude Code + `/goal` on the same task set. Measured by the eval in [13-roadmap.md](13-roadmap.md).

## Not building
GUI, IDE plugin, cloud service, telemetry, plugin marketplace, a hooks system (pre/post-tool scripts), git hooks, per-tool permissions, prompt-injection filters, "plan mode" toggles, a settings UI. Extension = skills, repo commands, MCP. Quality = `bin/check` + CI.

## Limits
`As of 2026-12-20`, v1.1 (plan [2026/12/20/101](../plans/2026/12/20/101-v1-1-rock-solid/overview.md)) on top of v1.0.0. What lol knowingly ships with: each item is a choice with its reason, or carries a number. Linux only (x86_64, aarch64; [decision 005](../decisions/005-linux-first.md)).

Not built, by choice:
- `/mcp add` ([08](08-prompts-and-skills.md)): `/mcp` lists the servers; one is added in `.mcp.json`, `~/.lol/mcp.json` or any other agent's config.
- Account pools in lol: the router has them. lol reads a router's pool (`GET /v1/providers`: `pool 4/5 ready, 1 needs login`) and every provider's rate-limit headers; OpenRouter's credit (`GET /api/v1/key`) has a parser and no caller ([02](02-providers-and-profiles.md) § Fuel).
- The M7 comparison with Claude Code, and the paid A/B runs of the reasoning default, the PR-program prompts and auto staff: not run. The harness, tasks and dry runs are built (plan 2026/12/18/101); the owner skipped the paid runs for v1.0.0 and v1.1, so lol is not yet measured against Claude Code on real models.
- Reasoning is requested by default for models the catalog marks as able to reason, by the model's tier ([02](02-providers-and-profiles.md) § Reasoning: a smart model low, medium for judge, plan and review; a cheap one a level more), before the A/B above has shown it costs at most 1.3×.
- Auto staff is on by default ([04](04-commands.md) § Auto staff; `LOL_AUTO_STAFF=0` turns it off), the owner's call: in the one comparison so far it cost more and took longer than main alone, and the A/B that would settle it is owed.
- The `web` fetch speaks OpenSSL's TLS over HTTP/1.1 only (no h2), not a browser's handshake: a site that checks the ClientHello can still block it. The answer is the headless Chrome fallback, which needs Chrome or Chromium on the machine; lol bundles none ([decision 018](../decisions/018-look-on-web.md)).

Known gaps:
- A headless run that stops to ask (exit `4`) rings and names itself in the title of a terminal, and says what to run next on stderr and in `--json` ([10](10-ui.md) § Up-front picks). Without a terminal it reaches nobody by itself: a script has to act on the exit code.
- `--max-cost` counts a reply that came without token usage, was cut off, timed out or was stopped with Esc by an estimate from its bytes, and takes the most it can have cost, so a run may stop a little before the cap; the vendor's bill is the exact number. A reply counts when it ends, not while it streams: one can pass the cap by what it costs itself ([15 § 2](15-contracts.md) ends one that would not stop). It refuses to run on a model without a price. A provider that starts publishing prices is noticed when its cached model list is refreshed: lists are asked again once they are 6 h old, in the background. The shown total carries `~` once one reply in it was estimated, and stays blank only when a model without a price answered.
- A provider that answers one certain request with a 5xx every time looks like one that is down, so the run waits; the line that says it waits names the status (on screen, on stderr, in the `wait` event). A router that says the request cannot succeed (`error.router.retryable: false`) ends the run at once with its message.
- A provider that is down makes a run wait without end, `lol -p` too (it says so on stderr and with a `wait` event in `--json`): wrap it in `timeout` when a script needs a bound. A provider that has not answered once in this process (a new run, no cached model list) is not waited for, unless it answered 429: after the quick tries the run ends with an error that names the host ([15 § 2](15-contracts.md)).
- Out of credit (402) without a reset time ends the run; `lol -c` goes on after the top-up.
- Behind one router serving many vendors, the API format and the quirks follow the vendor the model's name says ([02](02-providers-and-profiles.md) § Everything else), not the account that serves it: a GPT model on a Codex subscription loses its sealed reasoning each step, and a model whose name says no vendor gets the generic quirks until a 400 teaches them (findings RT9).
- The watchdog of a run's done-when items leaves waiting out (CI, a review, a slot of lol's own heavy queue), but not the time a command spends in an external `heavy` on PATH: that wait is inside the command.
- An answer to a PR comment counts only when it links or quotes the comment ([15 § 3b](15-contracts.md)): one written by hand without either is asked for again, once. The merge looks at the last 30 comments, `pr {action: "threads"}` at all of them.
- A base that moves faster than a PR's checks run keeps that PR out: each merge updates the branch and waits again. A merge queue on the repository is the way out.
- Fallback models are looked up when the model is chosen, not when the router first needs them: an unreachable fallback's catalog probe can delay a run's first request, bounded by the probe timeout.
- A primary skipped because an earlier turn found it out of quota shows no failover notice; the run goes on with the fallback.
- While main runs one agent alone and in the foreground, it hears nothing until that agent ends: your typed line waits, and only Esc stops it. With two or more agents, or one in the background, main stays reachable ([05](05-subagents.md)).
- A trashed worktree on a filesystem without file leases (NFS), or with a commit on no branch, is never deleted by lol: the log says why ([06](06-worktrees-and-queues.md) § Removal). To reclaim the disk, look at it first: `git -C <it> status --ignored --untracked-files=all`, and `git -C <it> reflog`; keep what you want (`git branch rescue-<name> <sha>`, copy the files) before you delete that worktree, never `.trash/` wholesale.
- Hot reload ([08](08-prompts-and-skills.md#when-a-change-takes-effect)): settings the tools read on every call (the bash gate commands, the env names kept from child processes, the search backend) are swapped only at a run start with no subagent working.
- A plan's `status.yml` edited by a shell or an editor in the instant between lol's check and its rename loses that edit; lol's own tools lock it. Closing it needs an exchange-and-verify rename, more than a file each round rewrites is worth.
- Six cut replies in a row end the run.
- `--json`: the `usage` events add up to less than the run cost ([15 § 6](15-contracts.md)).
- `/clear` and `/resume` end the background commands and subagents of the session you leave.
- A lol that is killed in the instant after one of its tools starts a command can leave running what that command had put in the background by then.
- Auto staff ([04](04-commands.md)) judges by one general score, not a coding score, and only OpenRouter can be asked to keep requests from hosts that store them. Its spending limits are checked between replies, so one reply can pass them.
- The first use of a provider without a default model picked waits for its model list, up to 5 s, and so does its first request (the list holds the context window). A git that hangs holds the first request, not the prompt, for up to 10 s, or until an Esc.
- Tool output reaches the model's provider as it is: a command that prints a key shows it to that provider ([02](02-providers-and-profiles.md)).
- What is typed before the prompt appears is kept, but a single line over 4,095 bytes is cut by the terminal itself. Where a background command still runs as a run starts, lol reads git before it asks the model, and an Esc takes effect only once git has answered.
- After Tab's completion menu closes, the rule and the status line can stay blank until the next line (UI3's menu rows: the line editor's port must report them). A resize is computed as tmux does it: another terminal, or a window made higher early in a session, can leave a few blank rows above the prompt. Code is coloured by a small lexer, not a parser: keywords, strings, numbers and comments of the common languages; any other block is plain.
- A key can sit in a local commit for one turn: a call that edits and commits is scanned once the commit is made, and the model is told to take it back ([09](09-hygiene.md)); nothing in that call can push it. When such a call runs past 10 minutes and moves to the background, lol does not scan what it commits then, and its result says so.
- The report misses a check or a PR that a shell line hides for good: `make test || true`, a PR named by a variable, what a script does inside. It can also miss a coverage floor the run lowered when you had already changed it without committing.
- A check counts as run before the last change only when that change was an `edit`, a `write` or a git command, `sed -i` or `patch` in the shell. Files that `cat >`, `mv`, a script or a formatter changed are not seen: an earlier check still reads as current in the report and in a PR's receipt. The judge sees only `edit` and `write`.
- The ETA is a pace: `?` until a minute's worth of finished items, then a range. A last item much bigger than the ones before it makes it too short until that item overruns.
- The judge's rules on lines typed mid-run and on the user's own files have right and wrong answers in the suite (`evals/judge.py`), whose dry run passes; no real judge model has been graded on them, since the paid runs were skipped.
- What the judge still gets wrong, from recorded runs replayed about 10 times each on one cheap model (2026-12-22): it holds a run to an item the agent added on its own (7 of 10 on one dashboard); it sends a big finished change back to have its tests looked at, because its own copy of them was cut (9 of 10); and in 3 of 10 it accepts work that hands old data to the first stranger who asks. The first two cost a round; the third can leave a hole.
- The fuzz targets (`tests/fuzz/`, libFuzzer) fuzz only in the nightly CI run (`ci/fuzz.sh`, 5 min each) and were not fuzzed locally before v1.1 shipped; every other build only replays their seed corpus (ctest label `fuzz`).
- First token (`first_token_ms`, budget 10 ms in [12](12-architecture.md)): v1.2's static x86_64 build takes 6.5 ms, and 9.6 ms in a git repo; the build before it took 12.1 and 18.0 (medians of one `release.yml` `budgets` run each, on a shared runner, 2026-12-21; `bench/baseline.json` holds v1.0.0's 31.9 until the release). On a busy machine it is far over: 80 ms at load 35 on 8 cores, 98 before. Counted with callgrind, a one-answer run is 33.7 M instructions, 48.0 M in v1.1.0. Off the request's path now: OpenSSL's first digest and random generator, reads of megabyte catalog rows, and the daily maintenance, which could hold the database's lock at start. Still there: two fsyncs for the session's row, and 16 M instructions in GCC's walk over `.eh_frame` at start and its sort at the first throw; a link change that avoids both is proven on x86_64 and waits for arm64. The metric speaks plain HTTP: over HTTPS the certificate bundle cost another 39 M, now read only when the certificate directory has no answer.
- Binary size: the budget is 18 MiB, graded on the static musl binary that ships (`ci/build-musl.sh` fails above it). It was 15 MiB until v1 and 17 MiB until v1.1; v1.0.0 is 16.28 MiB, v1.1.0 17.60 MiB, v1.2's x86_64 build 15.65 MiB (CI, 2026-12-21). By symbol, v1.2 dropped Beast's HTTP serializer (1.06 MB), the parts of OpenSSL a TLS client cannot reach (0.95 MB) and the WebSocket of `look` (0.51 MB), and its own new code took back about 0.7 MB. The largest single piece left is OpenSSL's AVX-512 AES-GCM (0.70 MB), which only `no-asm` leaves out, with every other fast path. The glibc dev build is reported, not graded.
- CI speed: two green runs of every leg with warm caches took 3 min 52 s and 3 min 43 s, start to end (50936744435 and 50948583379, 2026-12-22), for the target of 4.5 min in [12 § CI](12-architecture.md#ci-efficient). A change to the clang-tidy cache's own scripts empties that cache, and such a run takes 25 min. Not measured: a small code PR, green, three times, and a nightly (its clang-tidy legs read no cache: 17–25 min expected). Before this work, code PRs took 7.4 min (median of 6 green runs), main's verdict 6.5–7.6 min warm and 13–35 min with a cold cache.
- On a PR that does not change the gate itself, the end-to-end suite runs under ASan with Clang only (and under TSan): a memory bug that only GCC's code shows, on a path only an end-to-end case reaches, is found by the nightly.
