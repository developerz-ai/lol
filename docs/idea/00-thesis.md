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
9. **Hygiene is the only guard.** No root clutter, scratch in `./tmp/lol`, worktrees only under `.claude/worktrees/`, no secrets in git.
10. **Steal the best.** Claude Code, Codex, OpenCode, pi, Crush, Gemini CLI, Kimi CLI, Aider: take what works, cite it in [14-inspirations.md](14-inspirations.md).
11. **Leaves nothing behind.** Every process, file, lock and slot is owned (RAII) and released on exit, Esc or crash; zombies reaped, orphans killed, the next start sweeps what a `kill -9` left.
12. **One binary, one DB.** `~/.lol/lol.db` (SQLite) holds sessions, defaults, queues. Project state lives in the project.

## Success metric
A `/feature` run on a real repo goes from prompt to merged PR **without a single human message**, more often than Claude Code + `/goal` on the same task set. Measured by the eval in [13-roadmap.md](13-roadmap.md).

## Not building
GUI, IDE plugin, cloud service, telemetry, plugin marketplace, a hooks system (pre/post-tool scripts), git hooks, per-tool permissions, prompt-injection filters, "plan mode" toggles, a settings UI. Extension = skills, repo commands, MCP. Quality = `bin/check` + CI.

## Limits
`As of 2026-12-19`, v1.0.0 released. What v1 knowingly ships with: each item is a choice with its reason, or carries a number. Linux only (x86_64, aarch64; [decision 005](../decisions/005-linux-first.md)).

Not built, by choice for v1:
- Fuel pools and provider credit ([02](02-providers-and-profiles.md)): failover covers a provider that is down; pooled accounts wait for a plan of their own.
- `[search]` backends other than `url` and `brave` ([15 § 3a](15-contracts.md)): the others are written and tested, but no config key selects them yet.
- MCP servers from other agents' configs ([08](08-prompts-and-skills.md)) and `/mcp add`: servers come from `.mcp.json`, `~/.lol/mcp.json` and Claude Code's config; `/mcp` lists them.
- The M7 comparison with Claude Code, and the paid A/B runs of the reasoning default and the PR-program prompts: not run. The harness, tasks and dry runs are built (plan 2026/12/18/101); the owner skipped the paid runs for v1.0.0, so lol is not yet measured against Claude Code on real models.
- Reasoning is requested by default for models the catalog marks as able to reason, by the model's tier ([02](02-providers-and-profiles.md) § Reasoning: a smart model low, medium for judge, plan and review; a cheap one a level more), before the A/B above has shown it costs at most 1.3×.

Known gaps:
- Auto staff ([04](04-commands.md)) is off unless `LOL_AUTO_STAFF=1`: in the one comparison so far it cost more and took longer than main alone.
- A headless run that stops to ask (exit `4`) waits for `lol -c -p '<answers>'`: nothing notifies anyone, so a script has to act on the exit code ([10](10-ui.md) § Up-front picks).
- `--max-cost` can't count a reply that comes without token usage or one that you stop with Esc, and refuses to run on a model without a price. A provider that starts publishing prices is noticed when its cached model list is refreshed: lists are asked again once they are 6 h old, in the background. If the cost of any reply is unknown, the total stays blank.
- A provider that answers one certain request with a 5xx every time looks like one that is down, so the run waits; the line that says it waits names the status (on screen, on stderr, in the `wait` event).
- A provider that is down makes a run wait without end, `lol -p` too (it says so on stderr and with a `wait` event in `--json`): wrap it in `timeout` when a script needs a bound. A provider that has not answered once in this process (a new run, no cached model list) is not waited for, unless it answered 429: after the quick tries the run ends with an error that names the host ([15 § 2](15-contracts.md)).
- Out of credit (402) without a reset time ends the run; `lol -c` goes on after the top-up.
- PR conversation comments (outside review threads) carry no resolved state on GitHub, so the merge gate cannot prove they were answered: `pr` lists them and the land skill answers them.
- `pr_write reply` re-reads every thread for each batch of replies; past ~100 threads that is wasted reads (capped at 50 pages). Fetching only the named threads is not built.
- Fallback models are looked up when the model is chosen, not when the router first needs them: an unreachable fallback's catalog probe can delay a run's first request, bounded by the probe timeout.
- A child branch stacked on an earlier head of its parent is left as it is, not restacked, when the parent gains commits before it lands; nothing is lost, the child's PR shows the older base.
- A primary skipped because an earlier turn found it out of quota shows no failover notice; the run goes on with the fallback.
- Trashed worktrees are deleted only when a scan of every process, of any user, finds none holding them; a process whose `/proc` entries can't be read (another user's, gpg-agent, sshd, a browser sandbox) makes the scan inconclusive, so on a typical machine the trash is not emptied automatically. Nothing is lost. To reclaim the disk, look at each trashed worktree first: `git -C <it> status --ignored --untracked-files=all` lists the files git does not hold, and `git -C <it> log --oneline HEAD --not --branches --remotes` lists commits only that worktree's HEAD reaches (a detached HEAD's work); keep what you want (`git branch rescue-<name> <sha>`, copy the files) before you delete that worktree, never `.trash/` wholesale.
- Hot reload ([08](08-prompts-and-skills.md#when-a-change-takes-effect)): settings the tools read on every call (the bash gate commands, the env names kept from child processes, the search backend) are swapped only at a run start with no subagent working, and a worktree's setup script keeps the env-name list from when the session opened, so a provider key env var added by a reload is not stripped from it until lol restarts.
- A plan's `status.yml` edited by a shell or an editor in the instant between lol's check and its rename loses that edit; lol's own tools lock it. Closing it needs an exchange-and-verify rename, more than a file each round rewrites is worth.
- Once a reply was cut off, the shown cost stays blank for the run; `--max-cost` counts the most the cut reply can have cost. Six cuts in a row end the run.
- `--json`: the `usage` events add up to less than the run cost ([15 § 6](15-contracts.md)).
- `/clear` and `/resume` end the background commands and subagents of the session you leave.
- A lol that is killed in the instant after one of its tools starts a command can leave running what that command had put in the background by then.
- Signed URLs in tool output and logs are not recognised as secrets.
- Auto staff ([04](04-commands.md)) judges by one general score, not a coding score, and only OpenRouter can be asked to keep requests from hosts that store them. Its spending limits are checked between replies, so one reply can pass them.
- The first use of a provider loads its model list, up to 5 s, and the first run with auto staff the scores, up to 5 s more; a git that hangs can hold the REPL's start for 10 s.
- Tool output reaches the model's provider as it is: a command that prints a key shows it to that provider ([02](02-providers-and-profiles.md)).
- `lol -w <name>` names the branch after `<name>`: a key in the name is published when the branch is pushed.
- Keys typed before the prompt appears can be lost. When git is slow to answer as a run starts, Esc takes effect only once it has. A line typed just before an Esc can reach the model twice.
- The report can miss or misname a check or a PR when a shell line hides it: `make test | tail`, `make test || true`, `gh pr merge` without a number, `NOTE="gh pr merge 7" true`. It can also miss a coverage floor the run lowered when you had already changed it without committing.
- A loosely written `model:` in a `.claude/agents` file falls back to the default model.
- The ETA is a rough estimate.
- First token (`first_token_ms`) is over the 10 ms budget of [12](12-architecture.md): 31.9 ms in `bench/baseline.json` (median, the v1.0.0 musl binary, no program on PATH, 2026-12-19). lol's own part is the process and its threads, opening `lol.db` and writing the session row (two fsyncs) and TLS, with no single large wait; the connection pre-warm hides TLS in the REPL.
- Binary size: the budget is 17 MiB, graded on the static musl binary that ships (`ci/build-musl.sh` fails above it). It was 15 MiB until v1: the musl binary is 16.08 MiB (2026-12-18), the cost of failover, the symbol index, mmap paging, multi-file edit, worktree workers and forge paging. The glibc dev build is reported, not graded.
- CI speed, over the last 10 green runs (2026-12-19): main's verdict is met warm (6.5–7.6 min against ≤ 10; cold-cache runs take 13–35 min), a PR's long pole is not: median 7.7 min against ≤ 7.
