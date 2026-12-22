# Start

You need Linux (x86_64 or aarch64), `git`, and a model provider: an OpenAI- or Anthropic-compatible endpoint, with its key when it asks for one. For pull requests, also [`gh`](https://cli.github.com), logged in.

## Install
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
```
It puts one file in `~/.local/bin/lol`, adds that directory to your `PATH` if it is missing, and starts `lol init` when it runs in a terminal (otherwise run `lol init` yourself). It checks the release signature first, which needs OpenSSL 3. Without it, nothing is installed and the script prints the command that installs OpenSSL.

## Give it a key
If one of these is set in your shell, you are done; each one that is set becomes a provider:

| Provider | Variable |
|---|---|
| Anthropic | `ANTHROPIC_API_KEY` |
| OpenAI | `OPENAI_API_KEY` |
| OpenRouter | `OPENROUTER_API_KEY` |
| z.ai | `ZAI_API_KEY` |

Without any, lol says so and how to fix it:
```
$ lol
lol: no provider configured
fix: export OPENROUTER_API_KEY=… (or ANTHROPIC_API_KEY, OPENAI_API_KEY, ZAI_API_KEY), or run: lol init
```

For any other provider, run `lol init`. Any URL that speaks the OpenAI or the Anthropic API works, a router or a local one too ([recipes](providers.md)):
```
$ lol init
  provider  1 openrouter 2 z.ai 3 anthropic 4 openai 5 deepseek 6 ollama (local) 7 other (any URL)
  > 7
  name      > work
  url       > http://127.0.0.1:18093
key ['-' none] > 
  ✓ work: 2 models (glm-5.4, deepseek-v4)
  add another provider? [y/N] > n
  default model [glm-5.4] > 
  ✓ saved /home/me/.lol/config.toml (0600) — run `lol` in any repo
```
The key is not shown while you type. Enter takes what the brackets show: for a preset its usual variable (`key [$DEEPSEEK_API_KEY] >`), for a provider you replace the key it has (`key [keep current] >`), else none. `-` means no key, for a server that needs none, a local one or a free gateway: lol then sends no key at all. Instead of the key itself you can enter `$MY_KEY` (an environment variable) or `!pass show my-key` (a command that prints it). Run `lol init` again to add, replace or delete a provider; the file it replaces stays as `config.toml.bak`.

`lol init -h` says what it does; every subcommand (`init`, `models`, `update`, `bug`) has its own `-h`. The long forms are `--help`, `--version`, `--print`, `--continue`, `--resume`, `--model`, and `--worktree`; they mean `-h`, `-v`, `-p`, `-c`, `-r`, `-m`, and `-w`.
```bash
lol --help
lol --version
lol --print "fix the empty list crash"
lol --continue
lol --resume
lol --model work/model-name "fix the empty list crash"
lol --worktree fix-empty-list "fix the empty list crash"
```

`~/.lol` holds your keys, sessions and logs. lol creates it closed to other users of the machine, and closes an older one that is open.

## Run a first task
Go to a project and start lol with the task, or start `lol` and type it:
```
$ lol
lol · work/claude-opus-5-5 · /home/me/shop
no CLAUDE.md or AGENTS.md here: /init writes one (lol works without it)
❯ average of an empty list crashes
  ✓ edit test_calc.py +4 −1
  ✗ bash make test (exit 2)
  ✓ edit calc.py +3 −1
The average of no prices is 0.

  Root cause: average() divided by len([]), which is 0.
  Changed:   calc.py, test_calc.py
  Verified:  make test: 3 tests, OK
  Assumed:   0, not an error, because total([]) is 0 as well
  Deferred:  no PR: this repo has no remote
  Next:      nothing
✓ judge: met
done · 12s · 90.7k tok · $0.15
changed   test_calc.py, calc.py (+7 −2, 2 files)
verified  make test (exit 0)
```
The `✗` is not a problem: lol wrote the failing test first, then the fix.

- The text in the middle is the agent's own report.
- `judge: met` means that a separate check compared the result with your task. If it finds something missing, lol goes on by itself.
- The last three lines are measured by lol, not written by the model.

**lol never asks for permission.** It runs commands, edits files, commits, pushes and merges with your rights. Commit your own work before you start: [there is no undo](trouble.md#there-is-no-undo).

A task can be longer than one line: paste it. A paste stays text until you press Enter, and a long one shows as `[pasted #1: 40 lines]` and is sent whole. `/help` lists every command, and Tab after `/` completes them.

Between tasks the row under the prompt shows the model and what this session has spent: `claude-opus-5-5 · 90.7k tok · $0.15`.

`/exit` or Ctrl-C twice leaves. `lol -c` goes on where you stopped.

Next: [give it something big](big-tasks.md).
