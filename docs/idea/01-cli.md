# 01 — CLI surface

Small on purpose. If it needs a manual, it's wrong.

## Binary
```
lol                         REPL in this dir (resumes nothing; new session)
lol "why is it slow?"       REPL, first line sent: a message, or a command (`"/goal …"`)
lol -p "…"                  headless: a goal, run to done (as /goal), print the final report (§ Exit codes)
lol -c                      continue the last session of this repo (outside one: of this dir) that no other lol has open
lol -r [n]                   resume a session kept here (the week's, then the latest 4; a number after -r is always an index); no number: the only one opens directly, several open the picker (with -p, several exit 2 and list them); same as /resume
lol --resume=id:<n>          resume exactly session <n>, whatever ran since: how a stopped run names itself
lol -m <ref>                model for this run: alias | profile/provider/model  (see 02)
lol -w <name>               run in worktree .claude/worktrees/<name> (created on demand, see 06)
lol --json                  with -p: stream events as JSON lines (for scripts / CI; 15 § 6)
lol --max-cost <usd>        stop at this spend (off unless passed)
lol --max-turns <n>         stop after n model turns (off unless passed)
lol --width <n>             at most n subagents at once (default: sized to the machine, 05)
lol -- <prompt…>            everything after -- is the prompt, also words that start with -
lol connect <url> [profile] sign in to a router, as that profile: one link to approve, nothing else asked (§ Install)
lol init [url]              set up lol: add providers (url + key), checks each, pick the default model; with a url: the one there, asking for its name and the default model (§ Install)
lol models [profile]        list models each provider serves (GET /v1/models; its age on stderr; on a terminal with prices, into a pipe the names alone)
lol use [profile]           new sessions start on this profile, in every repo; alone: the profiles, the one in use marked (02 § Profiles)
lol update [--pre]          self-update from GitHub Releases (signed SHA256SUMS checked, atomic rename; --pre: pre-releases too)
lol bug [text]              write a bug report and print the link to a new issue; sends nothing (§ Bug reports)
lol -v | --version          version (planned: commit + build date; a hash taken at configure time goes stale)
lol -h | --help             this table; lol <subcommand> -h: that subcommand's help
```
Long forms: `--print`, `--continue`, `--resume`, `--model`, `--worktree`. A subcommand given an argument it does not take exits 2 with its usage line; an unknown flag exits 2 (`unknown flag --x (lol -h)`), with the flag or command it is a typo or two from: `unknown flag --modle: did you mean --model? (lol -h)`. With `--json` the same text is in the `done` event too, as for any start that fails.

One word alone that is a typo from a subcommand, or what other CLIs call one (`help`, `version`, `login`, `upgrade`, `resume`, `continue`), exits 2 and names the command: `lol modles` would otherwise be a paid run on the goal "modles". A flag beside it changes nothing, and there a subcommand's own name is such a word too, as it has to come first: `lol -m opus models` names `lol models`. It is no new command: `lol -- modles`, `lol -p modles` and any second word are the prompt, as ever, and so is one word to a session taken up again (`lol -c continue`). `lol use` with more than one word after it is a prompt too: "use tabs in the Makefile" was one before the command came. So is `lol connect` with more than one word after it whose first is no address: "connect the form to the API".

`lol -h` starts with what a first run needs, then the flags by what they are for: sessions, scripts, set-up.
Stdin is input: `git diff | lol -p "review this"`. `lol -p` reads it to its end also when there is a prompt, as nothing tells a slow producer from a pipe nobody will write to. After 3 s without input it says so on stderr, once. In a CI job that leaves stdin open, start it with `</dev/null`. Stdin or a prompt that is not UTF-8 is made so (U+FFFD), and stderr says so.

## In the REPL
A line without a command is a message: lol answers it, or does what it says, and the turn is over ([04](04-commands.md) § A plain line).
| Command | Does |
|---|---|
| `/goal <text>` | sizes it, asks only at the start, and works until the judge confirms ([04](04-commands.md)) |
| `/planx <goal>` | plan only → `docs/plans/YYYY/MM/DD/1NN-slug/` ([04](04-commands.md)) |
| `/feature <goal>` | the same, straight to the build and the merged PR ([04](04-commands.md)). Alone it builds the plan this session wrote and has not built; with none, and for `/goal` and `/planx` alone, lol asks for a goal and starts nothing |
| `/init [idea]` | set up a repo for agents: new or existing ([04](04-commands.md)) |
| `/resume [n]` | back into a session kept here (the week's, then the latest 4); an unfinished `/goal` or `/feature` goes on by itself ([04](04-commands.md)) |
| `/model [ref]` | pick whose accounts (of every profile), then the model; typing searches every model (or name one: `/model opus`); becomes the persistent default for main; the other roles are staffed around it unless `LOL_AUTO_STAFF=0` ([04](04-commands.md)) |
| `/effort [level]` | how much main and the workers think, also in the run in flight: `off`, a level the model has (`low` to `max`), or `auto` for lol's own pick; alone a slider; until lol exits ([04](04-commands.md)) |
| `/<name>` | any command found in the repo's `.claude/commands`, `.opencode/command`, skills |

Housekeeping, not features: `/exit` (also as the first prompt: `lol "/exit"` quits as the line editor does), `/clear` (also `/reset` and `/new`, as other CLIs call it, unless the repo has a command of that name), `/compact` (now; refused once `--max-cost` is spent), `/autocompact [N% | auto | off]` (sets the threshold, persisted; `auto` = the default rule in [03](03-agent-loop.md): 70 % of a window over 500k tokens, else when full; alone a slider that says for each step at how many tokens that is), `/usage`, `/status` (progress pulse now; with no run working, what lol knows, without a model call), `/mcp` (list servers + state), `/bug [what went wrong]` (§ Bug reports). Tab completes all of them, and the words `/effort` and `/autocompact` take; `/help`, or `/` alone, lists every command with what it does: lol's own by what they are for (work, model, session), then the project's commands and the skills with the first sentence of their description, then the keys. lol answers these itself, also while a run works: none is ever sent to a model. `/clear`, `/resume`, `/compact`, `/autocompact` and `/model` need the session to themselves, so during a run they say so and change nothing. `/clear` starts a new session; the old one stays in `/resume`. Leaving a session (`/clear`, `/resume`, `/exit`) ends its background commands and subagents. What you type while lol starts is its first input: a line you ended with Enter is sent, the rest waits on the prompt. A line still queued at `/exit` is stored with the session, and the model reads it when `lol -c` goes on; a queued command is named and dropped. `--max-cost` covers the whole lol, across both.

**Planned, not built:** `/mcp add [--global] <name> <command…|url>` (today: edit `.mcp.json` or `~/.lol/mcp.json`; the next turn picks it up, [08](08-prompts-and-skills.md#when-a-change-takes-effect)).

## Keys
| Key | Does |
|---|---|
| Enter while the agent runs | **queues** the message; delivered at the next tool boundary ([06](06-worktrees-and-queues.md)) |
| ↑ / ↓ | on an empty prompt ↑ takes back a message that still waits; else ↑ in the first row walks to the older lines you entered, those of earlier sessions in this repository too, ↓ in the last one back to your draft, and Esc goes there at once. Inside a text of several rows they move the cursor ([10](10-ui.md) § Implementation) |
| Ctrl-R | search the lines you entered |
| Esc | with text typed: clears it. Else stops the current step. A plain line ends there, and your next one is the next message. A run (`/goal`, `/feature`, …) is **paused**: goal, done-when list and the judge's gaps stay. Nothing goes to a model until you type. The next plain line continues the run: the agent is told that you interrupted it, and your line. A line already queued is taken at once. A command that starts a run (`/goal`, `/feature`, `/planx`, `/init`, `/<name>`) replaces the paused one. With no run working, Esc stops the subagents a failed one left behind and pauses that run, and it ends a `/compact` |
| Ctrl-C | with text typed: clears it, as Esc does (Ctrl-Z brings it back). On an empty prompt: interrupts a working run like Esc, and a second press within 2 s quits (the session is saved continuously) |
| Ctrl-D | on an empty prompt: quit |
| Ctrl-O, Ctrl-T, Ctrl-S | the last tool calls, all agents, a progress pulse ([10](10-ui.md)) |
| `@path` | attach a file (relative to the repo root); the path ends at a space, and Tab offers no name with one; anything that is no file there stays a plain word. A binary file (a NUL in its first 8 KiB) is named with its size and not included: `read` shows a picture as one |
| `@<agent> text` | message one running subagent directly (e.g. `@worker:src/net use the pool`) |
| `!cmd` | run a shell command and show its output; the model sees it (up to 16 KiB) with whatever it reads next. No model call by itself. One at a time; Esc stops it (TERM, then KILL after 2 s), and a forgotten one ends after 24 h. It is over when the command is: what it left in the background (`server &`) ends with it. It has no terminal: one that asks for a password (`sudo`) fails at once |

## Output
Streamed markdown; a tool call that failed or changed something is one line (`✓ edit src/x.cpp +12 −3`, `✗ bash make test (exit 2)`), `Ctrl-O` shows the last ten and the last one's output ([10](10-ui.md) § Scrollback). A plain line ends with its answer. A run's final report always ends with: what changed, what was verified (the commands), what was deferred and why. The report is the run's last word: stdout, `done` and the screen show the same text, and it is the text the judge accepted. What main says after it (to a judge's gap, to late news) is joined to it; only a later report that is as whole takes its place ([03](03-agent-loop.md)).

A program can have a second window on a lol, `-p` too: started with `LOL_LINK=<dir>`, it tells there what it does and takes lines from there, as if typed (`-p`: words, no commands) ([decision 030](../decisions/030-link.md), [15 § 14](15-contracts.md)).

## Install and first run
```
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh     # → ~/.local/bin/lol, then runs `lol init` if on a TTY
lol init
```
`lol init` is the one interactive moment. The first `lol` in a terminal starts it by itself when there is no provider, and goes on into the REPL:
```
lol init
  whose key do you have?
    1 openrouter
    2 z.ai
    3 anthropic
    4 openai
    5 deepseek
    6 ollama (local)
    7 other (any URL: a router signs you in, else a key)
  > 7
  url       > https://llm.example.com
  name [llm] > mar
  key (hidden) ['-' none] > ••••••••••••      (or $ENV_VAR, or !command)
  ✓ mar: 214 models (claude-opus-5-5, glm-5.4, kimi-k3, …)
  add another provider? [y/N] > y
  …
  default model [claude-opus-5-5] >
  ✓ saved /home/me/.lol/config.toml (0600) — run `lol` in any repo
```
- Presets fill the URL and the name, and say where a key is made: the first thing typed after the pick is the key, never a name that a pasted key would become. A name is asked first only where the preset's is taken (a second account), with a free one as the default, and for a URL of one's own, after the URL. `other` takes any OpenAI- or Anthropic-compatible URL, and a router there signs you in as below. A provider is picked by its number or its name. Each key is checked live before saving, by `/v1/models`, and at OpenRouter, which lists its models to anybody, by its account; a bad one says why and asks again. When the URL or the network is what failed, init says so and asks for the URL again, not for one key after the other; Enter keeps what was typed, the key only for the same server.
- Re-run `lol init` any time to add, replace or remove providers (it shows what exists first).
- Its answers can come through a pipe. When the input ends too early and there is no terminal, it says that a script needs no init, only a key, and exits 1.
- Skippable: a key in the env (`OPENROUTER_API_KEY`, `ANTHROPIC_API_KEY`, …) works with no init at all.
- A key that is already in the shell is no question: with no config yet, `lol init` checks it (`✓ $OPENROUTER_API_KEY: 214 models (…)`) and asks only for another provider and the default model. Without another provider it writes no config.
- `lol init` (shell) sets up lol; `/init` (REPL) sets up a repo ([04](04-commands.md)).

**`lol connect <url> [profile]`** is the short way to a router ([decision 028](../decisions/028-connect-and-mix.md)): it gives lol a key of its own once you approve, the browser can be on any machine, and there is nothing to type or paste:
```
lol connect router.example.com work
  your browser opens; sign in and approve, here or on any other machine:
    https://router.example.com/connect?code=WDJB-MJHT
  the page shows the code WDJB-MJHT · valid for 10 min · waiting…
  signed in · the key works until 25 Mar 2027
  ✓ work.router: 214 models (claude-opus-5-5, glm-5.4, kimi-k3, …)
  ✓ saved /home/me/.lol/config.toml (0600) — run `lol` in any repo
  start on it: lol use work · or mix it in: "workers gpt from work"
```
- The provider is `<profile>.router` (`work.router`), or that of a preset at its address (`work.zai`); a dotted profile is the full name; without one the host names it, as in `lol init <url>`. In that profile the same address gets the new key in place of the old one. Its name at another address → exit 2 before any sign-in, and the way out: another profile.
- The default model stays. Where there is none, or its provider is gone, it becomes the strongest coding model of the new list, and lol says which.
- The browser is opened where there may be one: stdin is a terminal, no `SSH_CONNECTION` or `SSH_TTY`, on Linux a `DISPLAY` or `WAYLAND_DISPLAY`, and `xdg-open` (macOS: `open`). Else the first line says `sign in to let lol in, in any browser:`.
- It asks only what it cannot know: the key where there is no sign-in, and which provider when several are at that address and no profile is given.

**`lol init <url>`** does the same and asks more ([decision 026](../decisions/026-init-url.md)): the name of a new provider and the default model. For both:
- A bare host is https; on this machine and at an address of one's own network it is http, as a server there has no certificate.
- `http://` to another machine is taken only without a key and only on one's own network: a literal private or link-local address (10/8, 172.16/12, 192.168/16, 169.254/16, fc00::/7, fe80::/10), `host.docker.internal`, or a name that ends in `.local`. A model server at home has neither a certificate nor a key, and nobody outside reads along. With a key, one that is set later too, a login or a value in the URL, or to any other host it is refused, as everywhere in lol: the key, or the conversation, would go out in clear text.
  - An address counts only as it is usually written. `192.168.1.20.example.com`, `0xc0a80114`, `::ffff:192.168.1.20` and a name with a dot at its end are names like any other. The addresses at which clouds hand out a machine's credentials (169.254.169.254 and the like) are refused.
  - Such a server cannot send lol elsewhere: a redirect of its model list is not followed, and one of a request with a body to another origin never is. No sign-in is looked for there, as the key it gives would come and go in clear text.
  - The refusal says what helps: https, or a tunnel (`ssh -L 11434:localhost:11434 <host>`, then `http://localhost:11434` as the URL).
- **What lol on the web wrote is changed on its page.** The lines between its two marks in `config.toml` are written anew by the relay with every change there ([19](19-web.md)), so a key changed here would be lost with the next one, and a provider deleted here would come back. `lol connect`, `lol init <url>` and the menu of `lol init` say so, before any sign-in, and name the way to one of your own beside it: another profile. The file says the same (`change it there, not here`).
- A provider that is configured at the same scheme, host and port keeps its name and its URL and gets the new key in place of the old one; nothing else is asked. With several there, the one whose URL is the typed one is meant, else lol asks which.
- Where there is no sign-in, the key is asked for, as by `lol init`.
- lol asks again at the pace the router sets; a dropped connection or a router that is down does not end the wait, the code's time does. Denied, expired or Ctrl-C: one line says which, nothing is saved, exit 1. Exit 2 when the router's answers cannot be used (`app/connect.cpp`).
- Without a terminal it takes what Enter would take, so signing in needs none. If a key has to be typed, or a provider picked, it says so and exits 1. `nohup` works: a signal lol was started to ignore stays ignored.
- What another lol saved while this one asked or waited is kept, by the menu too, and two that save at once take turns (a lock on `~/.lol` itself): only what this run added, replaced or deleted is changed. A new provider whose name was taken meanwhile gets a number, and init says so.

No provider at all → `lol` in a terminal, with no `config.toml` yet, runs `lol init` and goes on into the REPL; called off, it exits as `lol init` does. `lol -p`, `lol models`, `lol use` and a `config.toml` without a provider print `no provider configured` and the fix, `export OPENROUTER_API_KEY=… (or ANTHROPIC_API_KEY, OPENAI_API_KEY, ZAI_API_KEY), or run: lol init`, and exit 2. With one: straight into the REPL.

**A key that is slow to come** (a `!command` that waits for a fingerprint, or hangs) holds up the start, also that of a provider nobody uses now: a file the agent reads can hold any of the keys, and lol takes only those it knows out of what it shows and keeps. The commands run side by side. After 2 s lol says whom it waits for, on stderr before the screen opens: `waiting for the key of work.zai: its command in ~/.lol/config.toml has 30 s`. One that took longer is an error to whoever asks for that key, and is not run again within a minute, so a start waits for it once.

**A provider that does not answer** ends the start with exit 2, why, and one `fix:` line for the cause (`app/provider_fix.cpp`): a missing or refused key gets `lol connect <its url> <its profile>`, beside the `export` where it is a variable (one from lol on the web: its page, as it is not changed here), a URL that is no API says what the URL must be, no connection names the proxy lol went through, the local server to start or a `curl` that shows more, and a provider that is down is not blamed on the setup. In the middle of a run, a refusal (no credit, an unknown model) is followed by the command that goes on with the same run on another model. A mistyped model name gets the listed one it is nearest to. Without `git` lol works and says once what it cannot do.

A repo with no instruction files works as-is; the banner suggests `/init` once.

## Bug reports
`/bug [what went wrong]` in the REPL; `lol bug [text]` when lol crashed or does not start. Both write one Markdown file, `~/.lol/reports/bug-<time>.md` (0600), and print its path and a link to the bug issue form with the title, your text and the version (lol, arch, distro) filled in. The REPL shows the form's plain link, which fits one row; the file starts with the filled one. You look through the file, attach it and submit: **issues are public, and lol sends nothing itself** ([decision 011](../decisions/011-bug-report.md)).

| The file holds | As |
|---|---|
| your text | as you wrote it, without keys, and `~` for your home directory |
| lol, system | version, distro, kernel version, arch, libc; terminal type and size; git and gh versions |
| setup | whether `config.toml` and `lol.db` can be read, how many providers there are, and how many keys cannot be read |
| models | per role: the model id and the API format. Never the provider's name, URL or host; a part of an id that is no known model word is `…` |
| the last session here, and one whose run was cut off | how its last run ended, exit code where the ending tells it, and when it was last active; across the session: turns, tokens, the last 50 tool calls: name, ok or error, for `bash` the exit code and duration |
| the last error, the last 200 log lines | lines lol is known to write; what was filled in only when it is a number or a known error text, else `…` |

Never: prompts, model text, file contents, command lines or their output, names of repos, branches or people, paths, environment values. There is no option that adds the conversation. Your text is the one free part: a key in it is taken out when lol can read that key now (a `!command` key gets 3 s).

It needs no provider, no network, no readable `config.toml` and no healthy `lol.db`: what cannot be read is said in the file. When the file cannot be written (a full disk), the report goes to stdout instead.

If the last run in this repo was cut off (a crash, a kill, a closed window), the REPL says so once: `lol stopped unexpectedly last time: /bug makes a report`.

## Exit codes (`-p`)
`0` done and verified · `1` stopped with a reason · `2` config/provider error, at the start or in the middle of a run · `3` budget exhausted · `4` needs input: the run stopped to ask; the questions are on stdout (`ask` in `--json`), and the command it prints goes on with them ([decision 017](../decisions/017-ask-at-the-start.md)). Any other code above 128 but `141` is a signal that killed lol: a script may start it again with `--resume=id:<n>` ([recipes](../guide/recipes.md#until-it-is-done)). 0 to 4 are lol's own word, and so is `141`: whoever read its stdout went away (below).

A run that leaves work undone says how to go on: `next: lol -p --resume=id:83 …` on stderr, `continue` in the `done` event (and in `ask`), with the `--json`, `-w` and caps it was started with. It names its own session: `-c` is whichever one is newest, and `-r <n>` a place in a list that moves, so after another run either would hand the answers to the wrong one. An id of another project, of a subagent or of a session no longer kept exits 2. After a judge that gave no verdict the work stands and only its proof is owed: the command ends in `'prove it'`. When only a person can bring that judge back (a key that is refused or cannot be read, no credit, a certificate this machine rules out), the run is not over: exit `2`, the report on stdout as ever, on stderr what is wrong and what to do (`lol: …`, `fix: …`), with `--json` too, and the command goes on with the run as it stands, for its proof. A run that could not be saved prints no command. One that was cut short (a signal, a cap) reports what lol measured in the place of main's report: time, tokens and cost, what it changed, verified and opened, and what it was waiting for. One that worked in a checkout of its own (`-w`) ends its report with where the work is: `The work is in .claude/worktrees/tags on lol/tags: 3 files not committed. This checkout has none of it.`, also in `done`. The same for a worktree an agent opened by itself: `Not in this checkout: .claude/worktrees/x on feat/x: 1 commit not in origin/main.`, unless a PR has that commit. On a terminal the window title says how it ended, and one that waits for a person (exit `4`, a payment, a refused key) rings the bell. In a GitHub Actions job that one is an error annotation on the job's page ([15 § 6](15-contracts.md)).

The end of a `-p` run says on stderr what lol measured: the done report of the REPL ([10](10-ui.md)), its last row `lol: done · 26s · $0.12 · 104k tok` (`lol: stopped · …` when it is not done). A run that lol took up again (`-c`, `--resume`) is counted from its start, however often it stopped ([04](04-commands.md) § `/resume`), and `unknown` says what of that nobody kept. A run that was cut short has these rows in its report, below the reason (`stopped: --max-cost reached`), and with `--json` they are data in `done.measured` ([15 § 6](15-contracts.md)).

A run that failed with work left (not paused by Esc or a signal, not over a cap, not blocked on what only a person can fix) resumes itself, up to 3 times (`app/headless.cpp`), before it exits 1.

`-p` whose report cannot be written to stdout (a full disk), or whose end `lol.db` did not take, exits 1 instead of 0, and says so on stderr. Any command whose stdout is a closed pipe (`lol models | head -1`) exits `141`, as a shell reports a process a closed pipe killed. `lol models` exits 1 when a provider fails to list its models (the others are still printed), 2 with no provider. `-p` and `--json` too: a closed stdout ends the run quietly with 141. SIGTERM, SIGINT or SIGHUP stops a `-p` run like Esc: the report or `done` is written, exit 1, `lol -c` goes on; one that lol was started to ignore (`nohup`) stays ignored; a second signal kills, unless it comes within a second (`timeout` sends its own twice). A signal that comes after the run was done, but before its last word is out, is exit 1 too, with the whole report. Nobody reading stdout or stderr does not hold it up: once a signal came, a reader that takes nothing for two seconds is given up. An empty prompt without `-c` or `-r` exits 2. A provider error is printed on stderr; stdout holds only the report.

## Limits
Flags are the contract; adding one needs a decision record.
