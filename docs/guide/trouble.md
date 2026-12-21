# When something goes wrong

Most errors come with a `fix:` line. Try that first.

## Starting
| lol says | Do this |
|---|---|
| `no provider configured` | the `fix:` line under it says both ways: `export OPENROUTER_API_KEY=…` (or another provider's key) in the shell, or `lol init` ([Start](start.md#give-it-a-key)) |
| `no provider answered: … 401 the key was refused` | the key is wrong or expired: `lol init`, then `r <name>` |
| `no provider answered: … Connection refused` | the URL is wrong, or the provider or your proxy is down |
| `key $WORK_KEY is not set` | export the variable in the shell that starts lol |
| `unknown key "model" in [work] — only url and key are read` | delete that line from `~/.lol/config.toml` |
| `no model matches "nosuch"` | `lol models` lists the names |
| `lol.db is damaged` | run the `fix:` line it prints: it moves `lol.db` with its `-wal` and `-shm` into a new `~/.lol/broken-lol.db.*` directory, and lol starts a fresh one. You lose your sessions and the usage history, not your code |
| `another user can replace files in …` (install.sh) | the installer stages in `$TMPDIR` and installs to `~/.local/bin` only where no other user can swap the files, so a group-writable directory (made under umask 002) is refused too. If the named directory is yours, run the `chmod go-w` it prints; else run it again with `TMPDIR=$HOME/.cache` or `LOL_INSTALL_DIR=$HOME/.local/bin` |
| `the downloaded binary does not run on this machine` (install.sh) | the installer runs it from `$TMPDIR`, the system temp dir by default; where that is mounted noexec, run it again with `TMPDIR` set to a directory of yours |
| `session 1 is live in pid 768` | it is open in another window. Use that one, or start a new session with `lol` |
| `the REPL needs a terminal` | use `lol -p "…"` in scripts |

## During a run
**The provider goes down.** lol tries again for about 15 seconds. Then, for a provider that has answered before, the run waits: `⏸ waiting for work since 14:05`, asking again every few minutes, and goes on by itself when the provider is back, also overnight. Esc ends the wait. A provider that never answered in this lol ends the run after the quick tries, so a wrong URL doesn't hang it; a 429 is waited out even then. A router that says no wait can help (its accounts need a login) ends the run at once with its own message: do what it says. Nothing that was finished is lost; `lol -c` goes on with a stopped run. More in [Runs that last for days](long-runs.md).

**It goes in the wrong direction.** Press Esc and write what is wrong. The run goes on from there.

**It seems stuck.** Look at the agent rows: a long test run shows there with its time. A command that prints nothing for 2 minutes is stopped. `/status` prints where the run is.

**It stopped and said why.** Fix what it names, then "go on". Your next line always continues an unfinished run.

## There is no undo
lol keeps no copy of the files it changes. What git has, you can get back; the rest is gone.

That matters for **files you have changed but not committed**. lol refuses `git restore`, `git reset --hard`, `rm` and similar commands on them. But if the task needs an edit in such a file, it makes the edit: `edit` replaces the text it matched, `write` replaces the whole file. Scripts that lol runs can overwrite files too.

So commit before you start, or let lol work somewhere else with `lol -w <name>`.

## Limits you will notice
- **The judge is a model, and can be wrong.** It holds the report against what lol read, but a claim about something no command showed can pass. If a number or a name matters, check it, or ask lol to show where it comes from.
- **Your provider sees what lol sees.** If a command prints a password or a file contains one, it is sent to the model. lol only keeps your provider keys out of its own logs, database and screen.
- **The report can miss a check** that a shell line hides, such as `make test | tail`.
- **A branch is named after the worktree.** Don't put anything secret into `lol -w <name>`.
- **Linux only**, and pull requests only on GitHub.
- **`lol update` from a build older than v0.1.0** (`lol -v` says `0.0.0-ci…`) can fail with `corrupt download: need buffers`. Run the [install line](start.md#install) again; it installs the latest version. From v0.1.0 on, `lol update` works: every release is checked against the previous release's updater before it is published.

The full list: [known limits](../idea/00-thesis.md#limits).

## The log
`~/.lol/logs/lol.log` has what lol did and what failed, with a time and the process number. Older ones are `lol.1.log` to `lol.4.log`.
```
2026-12-16T23:40:11.716 690 warn listing work: work/: connect to 127.0.0.1 failed: Connection refused
```
Your provider keys are taken out of it. Paths, commands and error texts are not, so read it before you post it anywhere.

## Report a bug
```
❯ /bug the plan was merged twice
```
If lol crashed or does not start, run `lol bug "what went wrong"` in a shell instead. Both write a file to `~/.lol/reports/` and print its path and a link to a new [issue](https://github.com/developerz-ai/lol/issues). `lol bug` prints the link with the title and your text filled in; `/bug` shows the plain link, which fits on one line, and the filled one is at the top of the file. Read the file, attach it and submit.

**lol sends nothing itself, and issues are public.** The file holds your text as you wrote it (only keys and your home directory are taken out: read it before you submit), versions, how the last run ended, the names of the tools it called, and the log lines lol is known to write, with anything unknown replaced by `…`. What lol adds itself never has your prompts, the model's text, file contents, commands, paths, or the names of providers, repos or people. What is in it: [bug reports](../idea/01-cli.md#bug-reports).

## Update
```bash
lol update
```
`lol -v` prints the version you have. lol looks for a new version once a day and shows a line when there is one. It never installs it by itself. `LOL_NO_UPDATE_CHECK=1` turns the check off. `lol update --pre` also takes test versions.

## Remove
```bash
rm ~/.local/bin/lol
rm -rf ~/.lol ~/.cache/lol   # your providers, keys, sessions and logs
```
The installer may have added a `PATH` line to your shell's startup file.
