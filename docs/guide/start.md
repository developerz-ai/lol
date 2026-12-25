# Start

You need Linux (x86_64 or aarch64) or macOS 15 or newer on Apple silicon, `git`, and a model provider: a key for one, or a server that needs none. For pull requests, also [`gh`](https://cli.github.com), logged in. The install line needs `curl` and, to check the signature, OpenSSL 3 or `ssh-keygen`; a Mac has them. A bare container image lacks some of these; as root:

| Image | Run first |
|---|---|
| Debian, Ubuntu | `apt-get update && apt-get install -y curl openssl ca-certificates git` |
| Alpine | `apk add curl openssl git` |
| Fedora | `dnf install -y openssl git` |

## Install
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
```
It checks the release signature, puts one file in `~/.local/bin/lol`, adds that directory to your `PATH` if it is missing (new shells have it; for the one you are in, it prints the line to run), and starts `lol init`. Without a terminal, in a script or an image build, it does not: run `lol init` yourself. The signature check needs OpenSSL 3 or `ssh-keygen`, which every Mac has: without either nothing is installed, and the script prints the command that installs OpenSSL.

## Give it a key
If one of these is set in your shell, you are done. `lol init` checks the key and lets you pick a model:

| Provider | Variable |
|---|---|
| Anthropic | `ANTHROPIC_API_KEY` |
| OpenAI | `OPENAI_API_KEY` |
| OpenRouter | `OPENROUTER_API_KEY` |
| z.ai | `ZAI_API_KEY` |

Have a router? Connect to it and approve in the browser; there is no key to copy ([how](providers.md#pool-your-subscriptions-and-keys)):
```bash
lol connect router.example.com
```
For anything else, a local server too, run `lol init`. Any URL that speaks the OpenAI or the Anthropic API works ([recipes](providers.md)):
```
$ lol init
  provider  1 openrouter 2 z.ai 3 anthropic 4 openai 5 deepseek 6 ollama (local) 7 other (any URL: a router signs you in, else a key)
  > 7
  name      > work
  url       > http://127.0.0.1:18093
  key (hidden) ['-' none] > 
  ✓ work: 2 models (glm-5.4, deepseek-v4)
  add another provider? [y/N] > n
  default model [glm-5.4] > 
  ✓ saved /home/me/.lol/config.toml (0600) — run `lol` in any repo
```
The key is not shown while you type. Three things can stand in for it: `$MY_KEY` (an environment variable), `!pass show my-key` (a command that prints it) and `-` (none, for a server that needs no key). Enter takes what the brackets show. If the URL turns out to be wrong, or nothing answers there, `lol init` says so and asks for the URL again.

Run `lol init` again to add, replace or delete a provider, or `lol connect <url>` to give the one at that URL a new key. The file it replaces stays as `config.toml.bak`.

`lol -h` lists every command and flag, and a mistyped one gets the right one named; `connect`, `init`, `models`, `use`, `update` and `bug` have their own `-h`. Each short flag has a long form: `lol --help`, `lol --version`, `lol --print` (`-p`), `lol --continue`, `lol --resume`, `lol --model`, `lol --worktree`.

You need not pick a model now: lol starts on a strong one of your provider's and names it in its first line ([which model](models-and-cost.md#which-model)).

## Run a first task
Commit your own work first: lol runs commands, edits files, commits, pushes and merges with your rights, never asks for permission, and [there is no undo](trouble.md#there-is-no-undo). Then start `lol` in a project and type what you want. A plain line is a message: lol answers it or does it, and stops. `/goal` before it has lol work until that is done, checked and, where pull requests work, merged:
```
$ lol
lol · work/claude-opus-5-5 · /home/me/shop
no CLAUDE.md or AGENTS.md here: /init writes one (lol works without it)
❯ /goal average of an empty list crashes
  ✓ edit test_calc.py +4 −1
  ✗ bash make test (exit 2)
  ✓ edit calc.py +3 −1
  ✓ bash git push -u origin average-of-nothing
  ✓ PR #7 opened
  ✓ PR #7 merged
The average of no prices is 0, and it is on main.

Root cause: average() divided by len([]), which is 0.
Changed:   average() in calc.py, with a test
Verified:  make test → 3 tests, OK
PRs:       #7 · an empty list averages 0 · merged
Assumed:   0, not an error: total([]) is 0 as well
Deferred:  none
Next:      nothing
✓ judge: met
verified  make test
changed   test_calc.py, calc.py (+7 −2, 2 files)
PRs       #7 merged https://github.com/me/shop/pull/7
done · 1 PR merged · 26s · $0.12 · 104k tok
```
The `✗` is not a problem: lol wrote the failing test first, then the fix.

- The text in the middle is the agent's own report. Read `Assumed:` and `Deferred:`: where it guessed, and what it left out.
- `judge: met` means that a separate check compared the result with your goal. If it finds something missing, lol goes on by itself. A plain line has no judge.
- The last lines, from `verified` to `done`, are measured by lol, not written by the model.

A task can be longer than one line. Paste a log or a spec: it stays text until you press Enter. More than three lines show as `[pasted #1: 40 lines]`, so your own words stay in sight, and are sent whole. Ctrl-J starts a new line, and the arrow keys move in the text. On an empty prompt `↑` brings back what you sent before, until you leave lol.

Type `/` and the commands show under the prompt, your project's own too: go on typing, or `↑` and `↓`, then Enter. `/help` lists them all. `/exit` or Ctrl-C twice leaves. `lol -c` goes on where you stopped.

Next: [give it something big](big-tasks.md).
