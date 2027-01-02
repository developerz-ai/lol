# When something goes wrong

Most errors come with a `fix:` line. Try that first. For the rest, find what lol said: [installing](#installing), [the provider](#the-provider), [starting](#starting), [during a run](#during-a-run).

## Installing
| lol says | Do this |
|---|---|
| `lol: command not found` | the shell you installed from does not have the new `PATH` yet: open a new one, or run the `export PATH=…` line the installer printed last |
| `cannot write …` (install.sh) | mostly a `sudo` that left `~/.local/bin` to root: run the command after `fix:`, or set `LOL_INSTALL_DIR` to a directory of yours |
| `cannot write …: is the disk full?` (install.sh) | it needs 30 MB where it unpacks and 20 MB where it installs: make room, or run the line it prints, with `TMPDIR` in your home directory |
| `there is no …; the versions there are, and their builds: …` (install.sh) | `LOL_VERSION` names a version that does not exist, or one without a build for your system: the address behind it lists them |
| `another user can replace files in …; nothing was installed` (install.sh) | the installer works only where no other user can swap the file it just checked. If the directory it names is yours (0775 is what umask 002 makes; from v1.5 on that is fine below `$HOME` when the group is yours alone, as on Ubuntu), run the `chmod go-w …` in its `fix:` line and then the installer again: it names one directory at a time, the outermost first; else take another directory: `curl … \| TMPDIR=$HOME sh` |
| `the downloaded binary does not run on this machine` (install.sh) | the installer runs it from `$TMPDIR`, the system temp dir by default; where that is mounted noexec, run it again with `TMPDIR` set to a directory of yours |
| `your shell still starts …, as it comes before … on PATH` (install.sh) | there are two: remove the older one, the first path it names, or put the directory of the new one in front in your `PATH` |
| `… is a directory` (install.sh) | something else is called `lol` where the program goes: move it away, or install elsewhere with `LOL_INSTALL_DIR` |

## The provider
| lol says | Do this |
|---|---|
| `waiting for the key of …: its command in … has 30 s` | the `!command` that gets this key is slow, or waits for you: unlock your password manager. In a shell you see what it says. lol waits for the keys of all providers, as it has to know each one to keep it out of its report, its log and the saved session: take out a provider you no longer use (`lol init`) |
| `no provider configured` | a script and `lol models` cannot ask for one, as `lol` in a terminal does. The `fix:` line says both ways: `export OPENROUTER_API_KEY=…` (or another provider's key) in the shell, or `lol init` ([which key](start.md#give-it-a-key)) |
| `no provider answered: … 401 the key was refused` | the key is wrong, expired or revoked. Run the `lol connect <url>` of the `fix:` line: it signs you in again, or asks for a new key. If the key came from a variable, the line names it |
| `key $WORK_KEY is not set` | export the variable in the shell that starts lol, or let lol keep a key of its own: `lol connect <url> <profile>`, as the `fix:` line has it |
| `no provider answered: … Connection refused` | nothing answers at that URL. The `fix:` line names what lol tried: the proxy in `HTTPS_PROXY`, a local server that is not running, or a `curl` line that shows more |
| `TLS certificate of … rejected: …`, and then that the issuer is unknown or the certificate signed itself | mostly a company's proxy that opens the traffic and signs it with a root of its own, which lol does not know. On a Mac lol takes the roots that you or your administrator trust in the keychain: in Keychain Access open the company's root, under *Trust* set it to *Always Trust*, and start lol again. Trust for one host only does not count. Elsewhere, or if you would rather name it: `export SSL_CERT_FILE=…` with the root in a PEM file. lol then trusts what is in that file and nothing else, so for servers the proxy leaves alone put the system's certificates in it too |
| `… rejected: a certificate in its chain is set to Never Trust in the keychain` | you or your administrator set it so in Keychain Access, and lol keeps to it. If it was a mistake, set it back to *Use System Defaults* and start lol again. A run ends at once over it, unless a fallback at another host can go on: waiting changes nothing |
| `cannot load CA certificates from '…'` | `SSL_CERT_FILE` or `SSL_CERT_DIR` names something that is not there or holds no certificate. lol does not take the system's certificates instead, and a run ends at once: correct the path, or `unset` the variable |
| `… model list is not JSON`, `404 model list` | the URL is a web page, not an API: it often ends in `/v1` or `/api/v1` ([recipes](providers.md)) |
| `provider error: … 402 …`, `… credit balance is too low` | add credit, or go on with another model: the `fix:` line has the command, and the run is kept |
| `the code expired before anybody signed in`, `the sign-in was denied at …` | nothing was saved. Run `lol connect <url>` again and approve within the time it says; the code on the page must be the one in your terminal |
| `its sign-in is at https://…, not at https://…` | the router calls itself by another address than the one you typed. If you know it, run the command in the `fix:` line; else set the router's own public URL |
| `work.router is at https://…` | that profile already has a router, at another address. Give this one another profile: `lol connect <url> <profile>` |
| `/model` shows no accounts of a router | look under `not connected` at the end of the list: Enter on it says why and what to do |

## Starting
| lol says | Do this |
|---|---|
| `no command modles: did you mean lol models?` | one mistyped word is not sent to a model. If it is your prompt: `lol -- modles` |
| `no model matches "opsu": did you mean …?` | `lol models` lists the names |
| `unknown key "model" in [work] — only url and key are read` | delete that line from `~/.lol/config.toml` |
| `the REPL needs a terminal` | use `lol -p "…"` in scripts |
| `session 1 is live in pid 768` | it is open in another window. Use that one, or start a new session with `lol` |
| `git is not installed` | lol works, but makes no branches, commits or pull requests: install `git` |
| `git refuses …, as another user owns it` | mostly a project that is mounted into a container. git does nothing there until you have run the command in that line, in the container: `git config --global --add safe.directory <project>` |
| `[fallback] left out: …` | that row of `~/.lol/config.toml` is not used, so nothing stands in when its model goes down. It names a provider you do not have, or two of different profiles ([fallbacks](models-and-cost.md#a-model-that-stands-in-when-one-goes-down)) |
| `cannot create …/.lol` | lol keeps its state in your home directory, and cannot write there (common in containers): `export HOME=…` to a directory you can write |
| `database or disk is full` | free some space where `~/.lol` is: `df -h ~/.lol`. The system's own words for it, `No space left on device`, mean the same |
| `stopped before git: lol cannot write in …` | the disk with this directory is full, mostly the one of /tmp: `df -h /tmp`. lol reads a commit or a push before it goes, and needs a little room there for that, so none is made. Free some. Another `TMPDIR` does not help, as lol does not go by it |
| `its file system has no file locks` | `~/.lol` is on a network disk that cannot lock files: keep it on a local one, and link it |
| `cannot start a thread` | your user or container is at its limit of processes: end some, or raise it (`ulimit -u`, docker's `--pids-limit`) |
| `this session cannot be saved` | the work goes on, but a `lol -c` would begin at the last saved step. The line says why, mostly a full disk; lol tells you when it works again |
| `lol.db has schema v8, this lol knows up to v7` | a newer lol has used your `~/.lol`. The `fix:` line says what to do: `lol update`, or, when lol was updated while this window was open, leave it and start lol again. The session in the window goes on until then; only `/clear` and `/resume` are refused, and they name the command that does it in the new lol |
| `lol.db is damaged` | run the `fix:` line it prints: it moves `lol.db` with its `-wal` and `-shm` into a new `~/.lol/broken-lol.db.*` directory, and lol starts a fresh one. You lose your sessions and the usage history, not your code. Did you just put a backup back? Then a newer `lol.db-wal` lay beside it: [delete that and do it again](sessions.md#back-up-and-restore) |

## During a run
**It waits.** ``⏸ `make test` waits for a heavy slot: `bin/check` in api has it`` means that another build or test suite runs on this machine, of this lol or another one: lol runs only as many at once as it has room for, and yours starts by itself. `⏸ waiting for work since 14:05` means the provider is down: lol asks again every few minutes and goes on by itself, also overnight. Esc ends the wait. `work/glm-5.4: nothing but keep-alives for 17 min, so lol asks once more` means that the server holds the line open and says nothing. lol gives it twice as long the second time, then waits as above; a [fallback](models-and-cost.md) is asked at once instead. `⏸ work answers other requests, but not this one (500)` is another matter: lol asks for half an hour, then the run ends. When a run waits and when it ends instead: [When you walk away](long-runs.md#the-provider-is-down).

**It goes in the wrong direction.** Press Esc and write what is wrong. The run goes on from there.

**It seems stuck.** Look at the agent rows: they say what each agent does and since when, `bash make test · 3m`. A command that prints nothing for 2 minutes and does no work either is stopped; one that works without a word gets 30. `/status` prints where the run is.

**The provider refused the content.** `mar/claude-opus-5-5: refused the content — …` is no matter of your key or your credit: a filter of the provider, or the model itself, declined something in the conversation, mostly a page or a file lol had read. Anthropic's and OpenAI's filters for security work are two examples; lol treats every provider's the same. By then lol has tried the models you named in a chain and once without that text. A content refusal ends that step: lol does not restate what was declined, and does not pick another model or follow an automatic role-list fallback for it (an outage or a refused key still fails over as usual). The models you named yourself are still asked in order. Another model mostly takes it: `/model <name>`, then "go on"; in a script `lol -c -m <model>`. With [one that stands in](models-and-cost.md#a-model-that-stands-in-when-one-goes-down), `/model opus, then glm 5.4`, the run goes on by itself as long as one of them takes it; it ends when all refuse and the try without that text fails too.

**`it answers other requests, so this one alone fails`.** The provider works, but gives a 5xx to this one request each time: something in the conversation, or its length, breaks it there. By then any fallback of yours has failed too, and lol has asked without the newest tool output, with the conversation summed up, and then again and again for half an hour. Go on with another model: `/model <name>`, then "go on"; in a script `lol -c -m <model>`.

**It stopped and said why.** Fix what it names, then type "go on", or `lol -c` if you have left. Nothing that was finished is lost.

## There is no undo
lol keeps no copy of the files it changes. What git has, you can get back; the rest is gone.

That matters for **files you have changed but not committed**. lol refuses `git restore`, `git reset --hard`, `rm` and similar commands on them. But if the task needs an edit in such a file, it makes the edit: `edit` replaces the text it matched, `write` replaces the whole file. Scripts that lol runs can overwrite files too.

So commit before you start, or let lol work somewhere else with `lol -w <name>`.

## Limits you will notice
- **The judge is a model, and can be wrong.** It holds the report against what lol read, but a claim about something no command showed can pass. If a number or a name matters, check it, or ask lol to show where it comes from.
- **Your provider sees what lol sees.** If a command prints a password or a file contains one, it is sent to the model. lol only keeps your provider keys out of its own logs, database and screen.
- **The report can miss a check** that runs inside a script. One whose result the shell line hides (in a loop, behind an `if`) it names, but cannot say how it ended; a test runner that lol does not know it leaves out there.
- **Linux and macOS on Apple silicon only**, and pull requests only on GitHub.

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
`lol -v` prints the version you have. You rarely need the command: when you open lol, it looks for a new version, at most once a day, and installs it the same way. A line says so, and the session you are in goes on with the old one:
```
lol 1.12.0 installed · the next start has it
```
When the line is `lol 1.12.0 available · lol update` instead, the update is yours to run:

- a new major version (2.0), which may change what you rely on;
- a lol you built yourself, or a test version;
- a lol from a package manager, or in a directory you cannot write: `lol update` prints the command to run;
- lol tried and failed. Why is in `~/.lol/logs/lol.log`; it tries again a day later.

`LOL_NO_UPDATE_CHECK=1` turns all of this off. `lol -p` never looks for a new version. `lol update --pre` also takes test versions.

## Remove
```bash
rm ~/.local/bin/lol
rm -rf ~/.lol ~/.cache/lol   # your providers, keys, sessions and logs
```
The installer may have added a `PATH` line to your shell's startup file.
