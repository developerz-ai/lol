# Upgrading from 0.1 to 1.0

## How
```bash
lol update
```
That is all. `lol update` checks the release signature, replaces the binary in place, and keeps everything else. You do not need to change your config, your repos or your sessions:

- `~/.lol/config.toml` is read as before, with one exception: a provider named `fallback` must be renamed, because 1.0 uses that name for the table below (`search` was already taken the same way).
- `~/.lol/lol.db` is upgraded the first time 1.0 opens it. Sessions, usage and the cached model lists stay, and `lol -c` goes on with a 0.1 session.
- Your repos' `.claude/` is read as before.

Once 1.0 has opened `lol.db`, keep using 1.0 or newer: the database only moves forward, and an older lol is not promised to read a newer one.

## What 1.0 promises
From 1.0, these only break in a major version (2.0), never in a 1.x update ([decision 014](../decisions/014-v1-stability.md)):

- every flag and exit code of `lol` (`0` done and verified, `1` stopped with a reason, `2` config or provider error, `3` budget exhausted, `4` needs input);
- the `--json` events and their fields; new events and fields may appear, so a script should skip what it does not know;
- the keys of `~/.lol/config.toml`;
- `lol.db`: every 1.x opens what an earlier one wrote;
- the paths under `.claude/` that lol reads.

Free to change in any release: the prompts, the tools the model is given, the screen (status line, panel, messages), and which model a role picks by default. A script that wants a stable surface reads `--json` and the exit code, not the transcript.

## A model that stands in when one goes down
In 0.1 a provider that went down stopped the run until it came back. In 1.0 a model can have fallbacks, tried in order when it fails ([decision 016](../decisions/016-provider-failover-words.md)). Say it in words; the first model is the one used, the rest stand in:
```
/model glm 5.1, then openrouter/z-ai/glm-5.1
```
The comma is optional and each part is any name `/model` takes; a command file's `model:` line takes the same words. To keep fallbacks, add a table to `~/.lol/config.toml`, with full names:
```toml
[fallback]
"zai/glm-5.1" = ["openrouter/z-ai/glm-5.1"]
```
A fallback in another profile is refused, so a work key never pays for a personal account. Each switch is shown as one line, `▶ failover: zai/glm-5.1 → openrouter/z-ai/glm-5.1 (503)`, and the run's `models:` line ends with how many there were (`· 1 failover`).

## What the model can do now
You do not call tools yourself, but you will see them in transcripts (Ctrl-O) and may name them in your own skills. Each is a new parameter on a tool that was there, not a new tool ([decision 009](../decisions/009-few-parameterized-tools.md)):

| Tool | New in 1.0 | Use |
|---|---|---|
| `grep` | `def`, `refs` | where a symbol is defined, and where it is used; `pattern` is no longer required with them |
| `edit` | `paths`, `dry_run`, `regex` | the same edits over every file a glob matches, in one call, all or nothing ([decision 013](../decisions/013-multi-file-edit.md)); `dry_run` counts the matches and writes nothing; `regex` makes `old` a pattern, with `$1` in `new` |
| `read` | `diff` | a range of commits, `base..head`: the files it changed, most churn first; with `path`, that file's hunks |
| `task` | `worktree`, `topic` | run a worker on its own branch `lol/<name>` in `.claude/worktrees/<name>`, where it owns one pull request and lands it ([decision 015](../decisions/015-worktree-workers.md)); `topic` names what a read-only agent looks into |

With worktree workers, a big goal can keep several pull requests in flight at once, one per worktree, instead of landing them one after another. How many agents run at once is set by the machine (its cores and heavy slots, 6 to 32) instead of a fixed 6.

## Smaller things
- Each subcommand has its own help: `lol update -h`, likewise for `init`, `models` and `bug`.
- Models that can reason are asked to: medium effort for most work, high for judging, planning and review. Expect somewhat more output tokens per step on those models.
- `ANTHROPIC_AUTH_TOKEN` (or a config `key = "$ANTHROPIC_AUTH_TOKEN"`) is sent as `Authorization: Bearer`, as the gateways that hand out such tokens expect, instead of `x-api-key`.
- A model name may start with its profile: `personal/zai/glm-5.1`.
- A tool call with a wrong argument gets the fix in its error: it ends with `Try:` and a call that works.
- `grep` and `glob` say which directories they skipped (untracked build output or vendored code) and search one when you name it as the path; a `build/` or `vendor/` that git tracks is searched like any other.

## Something wrong after the update
[When something goes wrong](trouble.md) covers errors and logs. A problem the update caused is a bug: `/bug` writes the report.
