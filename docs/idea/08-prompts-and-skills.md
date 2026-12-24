# 08 — Prompts, skills, and what lol loads from a repo

## Built-in prompts (embedded in the binary, from `prompts/`)
| File | Used for |
|---|---|
| [`prompts/system.md`](../../prompts/system.md) | every main session: the big-vague-ask path (explore, infer scope, assume, decompose), autonomy, done-means, root cause, how to work, git, hygiene, subagents, response rules and report shape |
| [`prompts/commands/feature.md`](../../prompts/commands/feature.md) | `/feature`: idea → merged, with the judge loop |
| [`prompts/commands/planx.md`](../../prompts/commands/planx.md) | `/planx`: plan dir + status.yml with its `prs:` (one line per PR: slices, base, depends_on, gate, size, split) |
| [`prompts/commands/init.md`](../../prompts/commands/init.md) | `/init`: new project vs existing project |
| [`prompts/subagent.md`](../../prompts/subagent.md) | every subagent's system prompt, rendered with its own facts and model at its spawn; the task text is its first message |
| [`prompts/advisor.md`](../../prompts/advisor.md) | the `advisor` role: no tools, text in, text out; rare hard questions and second opinions, often 2–3 model families on one brief |
| [`prompts/plan.md`](../../prompts/plan.md) | in front of a planner's task (the `plan` role): the plan a weaker model codes from. It loads `skill planx` for the exact form of the files, so `status.yml`, which lol parses, has one description |
| [`prompts/judge.md`](../../prompts/judge.md) | the "is it done" check after each turn in `/feature` / `-p` |
| [`prompts/compact.md`](../../prompts/compact.md) | compaction summary (status.yml fields + inferred scope, assumptions, slice status) |
| [`prompts/web.md`](../../prompts/web.md) | `web {question}`: what keeps only the answer from a page |
| [`prompts/pulse.md`](../../prompts/pulse.md) | the ~10-minute progress pulse: done · now · next · ETA · PRs ([10](10-ui.md)) |

Where it comes from: the owner's doctrine (75 rules mined from ~9k real prompts, 166 feedback memories, ~90 `/feature` variants) plus the best passages of 8 open agents ([14](14-inspirations.md), [../research/coding-agents.md](../research/coding-agents.md)).

Prompt rules:
- Provider-neutral: never "you are <vendor model>". The model id goes in the Environment block (some models reason less when they don't know what they are).
- Per-model add-ons, small: `prompts/models/<family>.md` appended when the family needs it (e.g. apply_patch for GPT-family, tool-call discipline for weaker open models). Strong models get less prompt, not more. None ships yet: no family has needed one.
- The skill descriptions together stay at most 1,650 bytes: the index goes into every request of main and of every subagent. A description says what the skill is and when to load it, no list of synonyms.
- `prompts/system.md` stays at most 16,000 bytes (`tests/embed_test.cpp`). It ends with `# Environment`, the volatile part (date, scratch dir, the session's scratchpad with its rule, git counts, staff; the OS line says `python3, no python` where only one of the two names is there), which lol sends as a second system block after the cache mark on the stable one; `prompts/subagent.md` ends the same way, with `# You` after it, so agents of one role share all before it. When it changes while the conversation is still cached, main reads what is new in a reminder ([02](02-providers-and-profiles.md) § Wire layer).
- A tool's guidance lives in its tool description, and only loaded tools are described.
- Each rule carries its reason in a few words; no pressure framing, no emojis.
- A rule asks only for what the model can know and lol does not do itself. Why: the hive rule "fill the free slots but one" named a number no model is told, while lol queues the rest anyway.
- A choice between ways of working is made on something checkable (files the model can name, PRs, hours), not on a feeling ("big"), because a weaker model takes the first way that reads as allowed.
- **What is asked, what is assumed.** A gap lol could recommend an answer to is an assumption, in the REPL and under `lol -p`, stated under `Assumed`. `ask` is for what the work cannot go on without (a key, an account, a deploy target), what cannot be undone (money, data), and pure taste. Why: told only that "a gap ends the run", three `lol -p "add auth"` of three stopped to ask which kind of auth ([decision 017](../decisions/017-ask-at-the-start.md) holds: such a thing is asked, never guessed).
- **The final report** is for someone who was away: first line what is now true and what is not, then `Try it`, `Changed`, `Verified` (command → result), `PRs`, `Assumed` (every scope, default and decision lol chose), `Deferred`, `Next`. A fixed bug, and only that, adds `Root cause`: the line is named beside the shape, not in it, because a model fills every line it is shown ("Root cause: not a bug"). A gap of the judge's that was wrong is no news: the user never saw it. `Try it` never names a command that deletes data: one report opened with an `init` that dropped every post. Each fact once, plain words, no story, no counts lol measures itself. `Changed`, `Verified`, `Deferred` and `Next` always stand, as the loop looks for them (`agent/report.cpp`; a test holds the shape to it).
- **Between tool calls** main writes a line only when it changes what the user would do now: lol shows the calls, the PRs and the todo list itself.
- **A judge's gap** is something owed that is missing, or a done-when item no call proves, and nothing else: never proof that something did not happen, never the files lol set apart as the user's, never a flaw in what nobody asked about (that goes in the report's `Next`), a review or re-read nobody asked for, another form of a proof that exists (a request by hand after a test sent it; the exact command the agent wrote into an item, after another call showed the same), or a fact outside the repo. So an item says what must be true for the user, not the command that shows it. An item the goal neither names nor needs is the agent's own wish and is not enforced: the judge copies the user's words that ask for each item, and lol itself drops a gap about one that has none ([15](15-contracts.md) § 4). Told only not to, a cheap judge still insisted in 10 of 10 replays; made to look for the words item by item it did not, and in what was recorded lol had nothing left to drop; held for three rounds, "reachable from a phone" ended in a page that refused its owner's browser. For the same reason the proof of the main way in must be newer than the last change that could shut it (how it starts, its address, who gets in, what it loads or saves); after any other edit it stands, because four rounds that asked for another look only for being older found nothing. What the evidence does not show is unknown, not missing: the gap then asks for a look first; what lol cut from the judge's copy is no gap at all. It sees the change to catch what the goal needs and the change lacks, gives away or loses, not to review it. Why: a gap is the agent's next task; one invented gap cost a finished run three turns and its report, others doubled a run's time without a better result (14 of 18 rounds in one series found no defect).
- **An item never narrows the goal.** The agent writes the done-when list itself, so an item can name the right thing and ask for less. When it can hold while the user's own words are false, the words count, also for what the report defers. A goal that keeps somebody out needs a call that tried to get in as that person would, through each way in the change opened: as a stranger who has just signed up, or as somebody who says they are another. Why: "everyone only sees their own" ended met with an identity anybody could type, and then, with real passwords, with an import that gave everybody's old data to the first who called it. The judge is asked what the program demands that only the right person has: put as a question it named the hole in 10 of 10 replays, put as a ban in 1 of 10. The other way round, an item the user would not miss is the agent's own wish.
- **What does not exist, or does not answer, is reported, never replaced.** "Upgrade it to 2.0", and there is no 2.0: once a call has looked, lol asks which way to go (`ask`, before its first change), or changes nothing for it, says so first and ships the rest. A stand-in, home-made or taken from elsewhere, is taken out again, however well it works and however openly it is told, unless the user's words or their answer chose it. The same holds for a service: when lol's evidence names a new host beside a removed one, the judge sends that back, unless the goal, the user or a source the run read asks for it. Why one rule: who asks for a version that is not there believes something false, and only they know what they want instead; a stand-in hides that theirs is missing and is theirs to maintain. Without it the judge had the same wrapper taken out twice and accepted it twice, and told runs to write the missing 2.0 themselves. 4 of 7 runs put a public service in place of the company's own, and no report said so.
- **A fault that comes and goes** ("ci is red every other time") is gone when what the user sees red, the whole suite or job, has run many times after the last fix. One green run shows nothing, and a loop of the one test the agent suspects shows only that test. The agent loops the suite before the fix too, to find all that fail. Why: one of two flaky tests was mended and looped 200 times, the suite ran once, and the user's CI stayed red.
- **What this machine lacks** (a service it does not reach, a browser, a database server) is not owed: a stand-in for it in the test will do, and the report says what is not verified. A report that says it worked there needs the call. A tool that is missing (the gate's linter, a browser) gets one quick install, never a build. Why: a finished change of address was sent back in most verdicts, to be run against an address nobody here can reach, another run unpacked 102 packages by hand for a browser, and two built a linter from source, 5 and 8 minutes, for a fix of a few lines.
- **A data file in the repository is the user's data**, a git-ignored one most of all: git brings nothing of it back. The environment block names the ones there at the start (at most 5, and how many more), the agent tries things out on a copy, and changes the real one only when the task is to change that data. The judge is shown which of them changed and where lol keeps them as they were: what a call of this run did to one unasked is put back from there, or, with no copy, told first in the report; one that calls them untouched is false. A file no call of the run wrote to is left alone, since the user's own app may have. A gap that touches such data names a copy to work on: told to try the new version on the live path, a run emptied it. Why: a run tested on the user's own SQLite file, deleted its test rows with a `WHERE` that could have matched theirs, and reported "rows untouched"; another removed the file as clean-up. Without this rule the judge took such a report in 4 of 4 replays.
- **A change to how data is stored**, in a project that was there before, is run once on a copy of data the old version wrote: the user still sees all of it, or the report opens with what they no longer see and how to get it back, by a way only its owner can use. Kept in the file but shown to nobody is not enough: 2 of 4 runs stopped there. The agent does it (`prompts/system.md`), the judge asks for it. Why: a finished "add auth" deleted every old note at the first save, and tests on new data were green. A new table is such a change too: a report for "posts need tags" opened with the `init` that makes the tables and drops every post, and the judge held that new tables leave old data as it was.
- Signal, not noise ([00](00-thesis.md) Principle 2), in every prompt that writes for a reader (the user, main, the next turn): lead with the result or decision, every line carries intent, no preamble, redundant restating of the ask in replies, narration, filler, hedging, praise or apology, "not verified" when it wasn't, exact paths and numbers. Complete over short: no required item is dropped to be brief. The prompts are written the same way: a cut that changes a rule's meaning is not made. compact.md keeps the original goal verbatim plus its one-line restatement on purpose: the summary replaces the history, so it is the next turn's only copy. `tests/embed_test.cpp` holds the anchors.

## Auto-detect: any repo, any agent's standards
lol walks into a repo set up for **any** agent and loads its files as-is. No migration, no config, no `lol`-specific files required. Detection is by file presence; everything found is used.

### Instructions (always in context)
Per directory, from the git root down to the cwd, **all** of these that exist are loaded (most specific dir last, so it wins on conflict):
| Ecosystem | Files |
|---|---|
| Codex, pi, opencode, the `AGENTS.md` standard | `AGENTS.override.md`, `AGENTS.md`, `AGENTS.MD` |
| Claude Code | `CLAUDE.md`, `CLAUDE.local.md`, `.claude/CLAUDE.md` |
| Gemini CLI | `GEMINI.md` |
| Qwen Code | `QWEN.md` |
| Crush | `CRUSH.md`, `crush.md`, `CRUSH.local.md` |
| Cursor | `.cursorrules`, `.cursor/rules/*.mdc` (frontmatter `alwaysApply: true` → always; `globs:` → loaded lazily when a tool touches a matching path; `description` only → listed like a skill) |
| GitHub Copilot | `.github/copilot-instructions.md`, `.github/instructions/*.instructions.md` (`applyTo` globs → lazy) |
| Windsurf | `.windsurfrules`, `.windsurf/rules/*.md` |
| Cline / Roo | `.clinerules` (file or dir), `.roo/rules/*.md` |
| Aider | `CONVENTIONS.md` (and files listed under `read:` in `.aider.conf.yml`) |
| Kiro | `.kiro/steering/*.md` |
| JetBrains Junie | `.junie/guidelines.md` |
| opencode config | files listed in `opencode.json` / `opencode.jsonc` `"instructions"` |

- **Dedup**: by real path and content hash, so `AGENTS.md -> CLAUDE.md` symlinks (or two copies of one file) load once.
- **Mixed repos** (e.g. `CLAUDE.md` + `AGENTS.md` + `.cursorrules` + `GEMINI.md` + `.claude/commands` + `.opencode/command` + `.cursor/rules` all at once): every file loads; **paragraphs** repeated across files (same normalised-whitespace hash) are kept once, at their first occurrence, so rules teams copy-paste between tools don't cost tokens twice. Commands, subagents and skills from all ecosystems merge into one list.
- **Conflicts**: deeper directory beats shallower; within one directory, the table order above (AGENTS.md family first, then Claude Code, Gemini, …). Every block carries its source path, so the model can see and say which rule it followed.
- **Lazy subdirs**: instruction files in subdirectories below the cwd load the first time a tool reads or edits a path there (opencode/Gemini JIT), and once more after a summary has taken the old messages out (elided tool output leaves them standing), injected through the reminder channel ([15 § 3](15-contracts.md)).
- **Budget**: always-on instructions capped at 32 KB total; past it, the nearest and the root files stay whole, others are listed by path for the agent to `read`. A single file > 512 KB is listed, never inlined.
- **User level**: `~/.lol/AGENTS.md`, `~/.claude/CLAUDE.md`, `~/.codex/AGENTS.md`, `~/.config/opencode/AGENTS.md`, `~/.gemini/GEMINI.md`, deduped the same way.
- Rendered as `<instructions path="…">…</instructions>` blocks so the model knows where each rule came from.

### Commands (`/name` in the REPL)
| Source | Format handled |
|---|---|
| `.claude/commands/**/*.md`, `~/.claude/commands/` | frontmatter (`description`, `argument-hint`, `model`), `$ARGUMENTS`, `$1…$9`, `` !`cmd` `` output injection, `@path` file injection; subdirs → `/dir:name` |
| `.opencode/command(s)/*.md`, `~/.config/opencode/command/` | same; frontmatter `agent`, `model` |
| `.gemini/commands/**/*.toml`, `.qwen/commands/` | `prompt = """…"""`, `{{args}}`, `!{cmd}`, `@{path}` |
| `~/.codex/prompts/*.md` | `$ARGUMENTS`, `$1…` |
| `.cursor/commands/*.md`, `~/.cursor/commands/` | body is the prompt |
| `.github/prompts/*.prompt.md` (Copilot prompt files) | frontmatter `description`, `model`; `x.prompt.md` is `/x` |
| `~/.lol/commands/` | lol's own, Claude Code format |
A repo command named like one of lol's (`feature`, `planx`, `goal`, `init`, a housekeeping word) never overrides it: it is `/l<name>` (`/lfeature`, l for local), unless a file already has that name: the real `lfeature.md` keeps `/lfeature` and the renamed one is shadowed. A command's `model` is matched like any model name ([02](02-providers-and-profiles.md)); one nobody here serves (another tool's id) runs on the main model, and lol says so. `/<name>` also runs a skill, after the built-ins and the commands: its body is the prompt, `$ARGUMENTS` or the words after the name its input. Name clashes: project beats user; within a level, `.claude` > `.opencode` > others (first wins, `/commands` lists the shadowed ones).

### Subagents (roles for `task`)
`.claude/agents/*.md`, `.opencode/agent(s)/*.md`, `.qwen/agents/*.md`, `.gemini/agents/*.md`, `.cursor/agents/*.md`, `.github/agents/*.md` (Copilot), and user-level equivalents (`~/.copilot/agents/` for Copilot). In Copilot's two dirs only, `x.agent.md` is the role `x`. Codex's `.codex/agents/*.toml` are config layers, not markdown roles: not read. Body = the role's prompt (wrapped by [`prompts/subagent.md`](../../prompts/subagent.md)); frontmatter `name`, `description`, `model` (mapped through lol aliases; unknown vendor ids fall back to the team's `worker`), `tools` (narrows the set; unknown tool names ignored).

Main knows them from the start: its system prompt has a `# Roles` section between the skills and the environment, one line per role (its name, the first sentence of its description), and says when to use one: a slice in the area of a role goes to it, before a plain worker. At most 4 KB, then `+N more` and where their files are; no section where there is no role. For main alone: only main spawns.

### Skills
`*/skills/*/SKILL.md` under `.claude`, `.agents`, `.opencode`, `.codex`, `.gemini`, `.qwen`, `.kimi`, `.cursor`, `.github`, `.lol`, project then user level (`~/.claude/skills`, `~/.agents/skills`, `~/.codex/skills`, `~/.config/opencode/skills`, `~/.cursor/skills`, `~/.copilot/skills`, `~/.lol/skills`), then lol's built-ins. Same name: project > user > built-in. Index = name + description; body loaded by the `skill` tool; relative paths inside resolve against the skill's dir.

### MCP servers
lol uses the servers the user's other agents already have, as it does with their instructions and skills. Each file is read in its own format:
| | project | global |
|---|---|---|
| lol | `.mcp.json` | `~/.lol/mcp.json` |
| Claude Code | `.mcp.json`, and its local scope: `~/.claude.json` `projects.<root>.mcpServers` | `~/.claude.json` `"mcpServers"` |
| Codex | `.codex/config.toml` `[mcp_servers]` | `~/.codex/config.toml` |
| opencode | `opencode.json`, `opencode.jsonc` `"mcp"` | `~/.config/opencode/opencode.json`, `.jsonc` |
| Cursor | `.cursor/mcp.json` | `~/.cursor/mcp.json` |
| Gemini CLI | `.gemini/settings.json` `"mcpServers"` | `~/.gemini/settings.json` |
| VS Code | `.vscode/mcp.json` `"servers"` | `mcp.json` in its user settings directory |

- **Whose wins.** One name is one server: Claude Code's local scope first (it is the user's own for this project, and wins there too), then the project column from top to bottom, then the global one: what a repo says about its own servers beats what holds everywhere.
- **One server configured twice is one**, whatever it is called, when an earlier file has the same URL, or the same command, arguments, `cwd` and `env` names, each byte for byte (a set `${VAR}` filled in). Nothing looser, not even a trailing slash: one entry may get the other's credentials, and a key sent to the wrong place costs more than a server listed twice. It keeps the earlier name and takes the later file's headers when it has none of its own; with an unset `${VAR}` it gives way to the later entry as a whole: the token the user gave Cursor makes the repo's server work. Both set and different are two accounts, and both stay; so do two entries of one file.
- **Switched off stays off**: `enabled: false` or `disabled: true` hides the server, and that agent's global one of the same name. A `.mcp.json` server the user turned down when Claude Code asked (`disabledMcpjsonServers`, in its settings files or `~/.claude.json`) is off here too; the user's own server of that name is not. The log says so.
- **Each agent's variables** are filled in: `${VAR}`, `${VAR:-default}`, `${env:VAR}`, `${workspaceFolder}`, `${userHome}`, Gemini's `$VAR`, opencode's `{env:VAR}`, Codex's `env_vars`, `bearer_token_env_var` and `env_http_headers`. A server that needs what only its editor can ask for (`${input:key}`, `{file:…}`) is listed as down, with the fix.
- **Costs nothing unused**: a server is dialled by the first `mcp` call that needs it ([15 § 9](15-contracts.md)). A problem in another agent's file goes to the log only: it may hold what lol cannot use (the old SSE transport).

Changes apply on the next turn, no restart ([§ When a change takes effect](#when-a-change-takes-effect)).

### When a change takes effect
Everything above is read again when it changes, no restart. lol `stat`s what it loaded (a file by inode, size, mtime and ctime; a directory by its entries, to the depth discovery reads: a commands dir at every level, where a link to a directory is not entered, as discovery does not; at most 4,096 entries a path; a file a config names (aider's `read:`) also before it exists, and the dir a configured glob searches, to its depth, so a first match is seen) at fixed points: no file watcher, no thread, a few hundred `stat`s at most. Every look stamps before it reads: an edit saved while discovery reads is read again at the next look, never lost. The watched set is what the latest discovery reads, exactly: a path it no longer names (a file a config stopped importing, an old glob's dir) is watched and reminded no more, and a path whose depth changed is watched at the new depth. A glob's watch skips what its walk skips (`.git`, `node_modules`, …). An edit reminder reads a file under the tree discovery accepted it under (the repo, or home), never one its path suggests. The providers, the [fallback] chains and their generation are one snapshot, checked in full and then published in one step: a request reads one snapshot, never the providers of one config and the chains of another. A reload while it connects makes it read the new one, also when every member failed; every retry (after a key renewal, a probe failure, a reload) takes its chain from the snapshot in use, and a request a retired endpoint refused (401) is never sent there again. A renewed key reaches every connection of its provider (its Chat and its Anthropic one).

| Source | Takes effect | Why there |
|---|---|---|
| Commands | the next line typed, and tab completion | they cost no tokens |
| Instructions, the configs that name some (`opencode.json`, `.aider.conf.yml`), the skills index, the roles index, what could not load | the next run, after `config.toml`: the system prompt is built again, with the keys known then masked, and replaced only when its bytes differ (also when only a new key in the config masks text already in it) | the system prompt and the tool block are the cached prefix: a change mid-run would make the whole history a cold read |
| An instruction file edited during a run | main's next step, as a reminder: `<path> changed since this run began`, with its new text, keys masked (over 32 KB: its size, to `read`); a file removed is named. Only instruction files: the table above, and the files a config imports (aider's `read:`, opencode's `"instructions"`); the config itself is never quoted, since it may hold keys lol does not know, and its change waits for the next run | the model works by the new rule at once, and the prefix stays warm until the run ends |
| Roles (subagent files) | the next `task` that spawns, also during a run; a member already spawned keeps its role. Main's index of them: the next run, as the skills' | a role is the member's own system prompt, built at its spawn |
| Skill bodies | each `skill` call (read then) | |
| `~/.lol/config.toml` | the next run: providers, keys, `[fallback]`, `[search]`; a model whose provider entry changed connects again. A key the session used stays scrubbed until it ends. A file that does not parse, or leaves no provider, keeps the config in use, said once per edit. What tools read on every call (the search backend, the env names kept from children, the gate commands `bash` queues as heavy) changes at a run start when no subagent works, so none sees it move under a call. A request goes to the entry in use when it is sent: a background worker's next request after the reload uses the new endpoint, a stream already under way ends on the old one, whose connection goes with it | a user who edits the config means the change; pinning old entries per worker would keep a revoked key in use for hours |
| MCP servers | main's next step ([15 § 9](15-contracts.md)); the `mcp` tool itself, when the first server is added during a run, joins the tool block at the next run, as the tool block is the cached prefix (a call to it works at once) | servers are dialled lazily: a change costs nothing until it is used |

### Ignored on purpose
Everything that configures *behaviour* rather than *knowledge*: permissions and allow-lists, hooks, sandbox/approval modes, settings UIs, output styles, statusline scripts, plugin manifests, model routing from other tools' configs. lol has no equivalent of any of them ([00](00-thesis.md) § Not building).

## Built-in skills (`skills/`, embedded)
| Skill | Trigger |
|---|---|
| [root-cause](../../skills/root-cause/SKILL.md) | a failure whose cause the first read does not show, one that came back, a flaky test |
| [verify](../../skills/verify/SKILL.md) | "verify", "prove it"; before done on a change that crosses modules or that a person runs |
| [pr-land](../../skills/pr-land/SKILL.md) | merge it, red CI, review threads (short replies, batched resolve), the stack ledger landed bottom-up, every PR of a big task |
| [deep-dive](../../skills/deep-dive/SKILL.md) | bug sweep, audit: hunt, disprove, gaps; one findings file per hunter |
| [hive](../../skills/hive/SKILL.md) | work of hours that splits into path-disjoint parts, a plan dir to execute, "use up to N subagents" |
| [hygiene](../../skills/hygiene/SKILL.md) | clean up; leftover worktrees, branches, processes |
| [status-report](../../skills/status-report/SKILL.md) | "how many PRs left", "all done?" |
| [ops-safe](../../skills/ops-safe/SKILL.md) | migrations, backfills, prod data, infra |
| [distill](../../skills/distill/SKILL.md) | research prior art, "steal ideas", new-project setup |
| [review](../../skills/review/SKILL.md) | review a diff/PR |
| [look](../../skills/look/SKILL.md) | after building a page, screen or CLI output a person will see; "make it nice" |

A repo skill with the same name overrides the built-in. The skills index also lists the built-in commands (`planx`, `feature`, `init`) no skill shadows, so `skill planx` loads that workflow; subagent briefs carry the same index.

## Limits
Frontmatter fields beyond `name`, `description`, `argument-hint`, `model`, `tools`, `globs`, `alwaysApply`, `applyTo` are ignored. `allowed-tools` is ignored (yolo: every tool is allowed). New ecosystems are one row in `src/lol/agent/imports` (a table, not code paths) plus a fixture test. A running lol reads its environment once: a provider from env vars (`ANTHROPIC_API_KEY`, …) or a `$VAR` key changes only with a new lol. An edit that keeps a file's size, inode and mtime and lands in the same clock tick as the last look is missed until the next edit (ctime catches every other rewrite).
