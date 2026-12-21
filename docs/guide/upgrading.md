# Upgrading

## From 1.0 to 1.1
```bash
lol update
```
Your config, your repos' `.claude/` and your sessions are kept. `lol.db` gains columns the first time 1.1 opens it; a 1.0 still running in another window keeps working beside it.

### What you will notice
- **Helpers by default.** For bigger work the main agent hands out up to 4 workers at a time in the background, each on its own files, and stays free to read your lines; small work gets none. Each report comes in as its worker finishes. `--width` caps them, and "with 2 agents" in the task sets the number.
- **Each role on a model fit for it** (auto staff), now on by default: the plan on the strongest model of your profile, workers on a cheaper one, the judge on another family. Your `/model` still runs the main agent. To keep every role on it: "from now on just glm 5.4" ([Models and cost](models-and-cost.md#who-runs-on-what)).
- **Plain words pick the workflow.** "use planx", "like /feature", "plan it first" load that workflow; "with 4 agents" sets how many helpers; "workers on deepseek and gpt" names their models.
- **What you type while it works is part of the goal**: kept through every summary, shown to the judge, and where it differs from the task it wins. Each line gets a one-line answer.
- **Sessions are kept a week**, then the latest 4 per project ([Sessions](sessions.md)). `lol -r 7` opens the 7th; a number after `-r` is never a task.
- **`lol init`**: Enter keeps the key a provider has; `-` means no key; the old file stays as `config.toml.bak` ([Start](start.md#give-it-a-key)).
- **Routers**: every model call carries a session key, so a router keeps each agent on one account and its cache; lol shows the router's pool and ends at once on a refusal the router marks as final ([Providers](providers.md)).
- **Current Claude models on an Anthropic key**: reasoning is asked for in the form each model takes.
- **`lol -p`**: a closed stdout ends the run with exit 141; SIGTERM, SIGINT or SIGHUP stops it like Esc (exit 1, the report still written); provider errors go to stderr; text that is not UTF-8 is made so ([Scripts](scripts.md#exit-codes)).
- **`/feature`, `/planx` and `/goal` are always lol's own.** A repo's `.claude/commands/feature.md` or `planx.md` no longer replaces them: run it as `/lfeature` or `/lplanx` (`l` for local). `/init` no longer writes these files; if 1.0's `/init` wrote them and you never changed them, delete them.
- **Screen**: each agent's name keeps one colour, and Ctrl-L redraws lol's screen.

### What the model can do now
New parameters on the tools it had, no new tools ([decision 009](../decisions/009-few-parameterized-tools.md)):

| Tool | New in 1.1 | Use |
|---|---|---|
| `web` | `look` (`desktop`, `phone`) | open a page in the machine's headless Chrome or Chromium: its outline, console errors, failed requests, then a screenshot ([decision 018](../decisions/018-look-on-web.md)). A page that blocks plain fetches, or builds itself with JavaScript, is read through the same browser. Without Chrome or Chromium it says how to get one: `npx playwright install chromium` |
| `bash` | `until` | start a server or watcher and go on once it prints the line that says it is ready; it keeps running ([decision 019](../decisions/019-until-on-bash.md)) |
| `task` | role `advisor` | rarely: a hard question or a second opinion, to a strong model with no tools; text in, advice out |
| `skill` | `planx`, `feature`, `init` | load lol's own workflow by name, as "use planx" does |

## From 0.1 to 1.0
```bash
lol update
```
That is all. `lol update` checks the release signature, replaces the binary in place, and keeps everything else. You do not need to change your config, your repos or your sessions:

- `~/.lol/config.toml` is read as before. A provider named `fallback` still works, but rename it to use [fallbacks](models-and-cost.md#a-model-that-stands-in-when-one-goes-down): 1.0 uses that name for their table (`search` was already taken the same way).
- `~/.lol/lol.db` is upgraded the first time 1.0 opens it. Sessions, usage and the cached model lists stay, and `lol -c` goes on with a 0.1 session.
- Your repos' `.claude/` is read as before.

Once 1.0 has opened `lol.db`, keep using 1.0 or newer: the database only moves forward, and an older lol is not promised to read a newer one.

### What 1.0 promises
From 1.0, these only break in a major version (2.0), never in a 1.x update ([decision 014](../decisions/014-v1-stability.md)):

- every flag and exit code of `lol` (`0` done and verified, `1` stopped with a reason, `2` config or provider error, `3` budget exhausted, `4` needs input);
- the `--json` events and their fields; new events and fields may appear, so a script should skip what it does not know;
- the keys of `~/.lol/config.toml`;
- `lol.db`: every 1.x opens what an earlier one wrote;
- the paths under `.claude/` that lol reads.

Free to change in any release: the prompts, the tools the model is given, the screen (status line, panel, messages), and which model a role picks by default. A script that wants a stable surface reads `--json` and the exit code, not the transcript.

### A model that stands in when one goes down
In 0.1 a provider that went down stopped the run until it came back. From 1.0 a model can have fallbacks, tried in order when it fails: [Models and cost](models-and-cost.md#a-model-that-stands-in-when-one-goes-down).

### What the model can do now
You do not call tools yourself, but you will see them in transcripts (Ctrl-O) and may name them in your own skills. Each is a new parameter on a tool that was there, not a new tool ([decision 009](../decisions/009-few-parameterized-tools.md)):

| Tool | New in 1.0 | Use |
|---|---|---|
| `grep` | `def`, `refs` | where a symbol is defined, and where it is used; `pattern` is no longer required with them |
| `edit` | `paths`, `dry_run`, `regex` | the same edits over every file a glob matches, in one call, all or nothing ([decision 013](../decisions/013-multi-file-edit.md)); `dry_run` counts the matches and writes nothing; `regex` makes `old` a pattern, with `$1` in `new` |
| `read` | `diff` | a range of commits, `base..head`: the files it changed, most churn first; with `path`, that file's hunks |
| `task` | `worktree`, `topic` | run a worker on its own branch `lol/<name>` in `.claude/worktrees/<name>`, where it owns one pull request and lands it ([decision 015](../decisions/015-worktree-workers.md)); `topic` names what a read-only agent looks into |

With worktree workers, a big goal can keep several pull requests in flight at once, one per worktree, instead of landing them one after another. How many agents run at once is set by the machine (its cores and heavy slots, 6 to 32) instead of a fixed 6.

### Smaller things
- Each subcommand has its own help: `lol update -h`, likewise for `init`, `models` and `bug`.
- Models that can reason are asked to, by the model's tier: a strong model low effort for most work and medium for judging, planning and review; a cheaper one a level more. Expect somewhat more output tokens per step on those models.
- `ANTHROPIC_AUTH_TOKEN` (or a config `key = "$ANTHROPIC_AUTH_TOKEN"`) is sent as `Authorization: Bearer`, as the gateways that hand out such tokens expect, instead of `x-api-key`.
- A model name may start with its profile: `personal/zai/glm-5.1`.
- A tool call with a wrong argument gets the fix in its error: it ends with `Try:` and a call that works.
- `grep` and `glob` say which directories they skipped (untracked build output or vendored code) and search one when you name it as the path; a `build/` or `vendor/` that git tracks is searched like any other.

## Something wrong after the update
[When something goes wrong](trouble.md) covers errors and logs. A problem the update caused is a bug: `/bug` writes the report.
