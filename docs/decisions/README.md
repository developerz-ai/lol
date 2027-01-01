# Decisions

One record per one-way door: what was decided, why, and what follows. A new argument reopens one, in an issue; a change of course is a new record that names the old one.

| # | Decision |
|---|---|
| [001](001-cpp23-single-binary.md) | C++23, one static binary |
| [002](002-yolo-only.md) | Yolo is the only mode: no permission system |
| [003](003-five-commands.md) | Original five commands (`/planx`, `/feature`, `/init`, `/resume`, `/model`), amended by 025 and 027 |
| [004](004-claude-dir-is-home.md) | `.claude/` is the project dir; `~/.lol/lol.db` is the user state |
| [005](005-linux-first.md) | Linux first; macOS after v1 (superseded by [022](022-macos-arm64.md)) |
| [006](006-site-generator.md) | The Pages site is a dependency-free Bun script, not an Ultimate app |
| [007](007-admin-merge-opt-in.md) | lol merges when CI is green and every review thread is answered and resolved, no approval required; `--admin` only past a remaining rule (a required approval) and only for an admin user, never past a red or pending check or an open thread |
| [008](008-dev-scripts-in-bun.md) | The bin/ scripts' logic is Bun TypeScript (scripts/), tested and type-checked; bin/ stays thin |
| [009](009-few-parameterized-tools.md) | Few parameterized tools split by effect (`pr`/`pr_write`, `web`, one `mcp` tool) behind a byte budget |
| [010](010-no-undo.md) | No `/undo` and no copies of edited files: git, branches and PRs protect the work |
| [011](011-bug-report.md) | `/bug` and `lol bug` write a report from an allowlist; the user sends it, lol never does |
| [012](012-auto-staff-on-an-open-index.md) | Auto staff picks models on Epoch's open index (CC BY 4.0): quality is the floor, cost is optimised above it; on by default since v1.1 |
| [013](013-multi-file-edit.md) | `edit` takes several files in one call (`paths`): one tool, a param rather than a new verb |
| [014](014-v1-stability.md) | What v1 promises: flags and exit codes, `--json` events, config keys, `lol.db` upgrades and the `.claude/` paths lol reads; prompts, tools and the screen stay free to change |
| [015](015-worktree-workers.md) | Worktree workers, one PR each, spawned only by main: `task {worktree}`, a param, not a new tool or role |
| [016](016-provider-failover-words.md) | Failover: a model ref takes fallbacks in words (`, then`) or a `[fallback]` config table; every switch is told |
| [017](017-ask-at-the-start.md) | `ask` before main's first change, as many rounds as needed; with no user at the keyboard it ends the run with exit 4; workers never ask; `task {thinking}` |
| [018](018-look-on-web.md) | `look` is a param of `web`, with the machine's browser: the outline first, then the picture |
| [019](019-until-on-bash.md) | `until` on `bash`: a command that says it is ready wakes the agent |
| [020](020-session-retention.md) | Sessions kept: every one used in the last 7 days, then the latest 4 per repo |
| [021](021-stop-an-agent.md) | `task {id, stop: true}`: main can end one agent; its files are free and it can be followed up |
| [022](022-macos-arm64.md) | macOS on Apple silicon is a released platform: macOS 15 or newer, LLVM's libc++ linked in, one platform seam (`src/lol/os/`), the release signed for `ssh-keygen` too |
| [023](023-github-action.md) | `developerz-ai/lol@v1`, a GitHub Action around `lol -p`: started only by people with write access, the label `lol` on an issue is a task; `v1` is a branch that moves after a verified release |
| [024](024-lol-use.md) | `lol use <profile>` switches the one default model to another profile, for every repo; the repo's org decides nothing |
| [025](025-effort.md) | Sixth command: `/effort` sets how much main and the workers think, at once and until lol exits |
| [026](026-init-url.md) | `lol init <url>` signs in to a router with the OAuth device grant, from a machine without a browser; anywhere else it asks for a key |
| [027](027-plain-line-is-a-message.md) | A plain line at the prompt is a message, done and answered without a judge; `/goal` and `/feature` run until the judge confirms, and so does `lol -p` |
| [028](028-connect-and-mix.md) | `lol connect <url> [profile]` signs in to a router and asks nothing; several routers mix by words, and lol by itself never leaves the profile in use |
| [029](029-web-and-relay.md) | lol on the web: `lol.developerz.ai` signs in and lists, a relay the user runs reaches the servers over SSH; the hub holds no key |
| [030](030-link.md) | `LOL_LINK=<dir>`: events, state and an input FIFO beside a lol, for a program that shows it elsewhere |
| [031](031-openrouter-sort.md) | OpenRouter: `sort = "price"` by default, `throughput`, `latency` or `balanced` in `config.toml`, `cheapest` and `fastest` in words |
| [032](032-updates-itself.md) | lol updates itself: the REPL's daily check installs the new release through `lol update`, within the major version; the next start has it |
| [033](033-files-beside-the-work.md) | lol on the web has two sidebars, the right one with the repository of what is in front; the page itself compares files with the last commit; files are made, moved and deleted there; one theme, dark |
| [034](034-who-can-release.md) | the signing key is readable by a `v*` tag's signing job alone; lol trusts a spare key too; rulesets hold `main`, `v1` and the tags; a release is immutable |
