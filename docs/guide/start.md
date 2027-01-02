# Start

Four steps to a first merged pull request: install lol, give it a model, log in to GitHub, give it a goal.

## Install
On Linux (x86_64 or aarch64), or macOS 15 or newer on Apple silicon, with `git`:
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
```
It checks the release's signature, puts one file in `~/.local/bin/lol`, and starts `lol init`, which is the next step. If it had to add that directory to your `PATH`, new shells have it; for the one you are in, it prints the line to run.

A bare container lacks some tools, and a script has no terminal: both have [their own steps](#in-a-container-or-a-script).

## Give it a key
| You have | Do |
|---|---|
| a key of Anthropic, OpenAI, OpenRouter or z.ai | set `ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, `OPENROUTER_API_KEY` or `ZAI_API_KEY` in your shell. That is all |
| a Claude or ChatGPT plan, or several plans and keys | put them behind [a router of your own](providers.md#pool-your-subscriptions-and-keys), then `lol connect router.example.com` and approve in the browser |
| a company's gateway for Claude or GPT | set its address too: `ANTHROPIC_BASE_URL` beside `ANTHROPIC_API_KEY` or `ANTHROPIC_AUTH_TOKEN`, `OPENAI_BASE_URL` beside `OPENAI_API_KEY` |
| another provider, or a model on your own machine | `lol init`: any URL that speaks the OpenAI or the Anthropic API works ([recipes](providers.md)) |

With none of these set up, `lol` in a terminal asks for a provider first, then starts. It begins on a strong model of that provider and names it in its first line. `/model` changes it ([which model](models-and-cost.md#which-model)).

## Log in to GitHub
lol opens and merges pull requests through [`gh`](https://cli.github.com), GitHub's own command line tool. Once per machine:
```bash
gh auth login
```
No GitHub? lol works all the same: it ends with a commit, pushed where there is a remote.

## Run a first task
Take something small that you would know is right: a bug, a missing test. **Commit your own work first**: lol runs commands, edits, pushes and merges with your rights, never asks for permission, and [there is no undo](trouble.md#there-is-no-undo).

Start `lol` in the project and type `/goal` and what you want to be true. It works until that is done, checked and merged:
```
$ lol
lol · work/claude-opus-5-5 · /home/me/shop
type what you want; /goal <what> works until it is done; / lists the commands
no CLAUDE.md or AGENTS.md here: /init writes one (lol works without it)

❯ /goal average of an empty list crashes
  ✓ edit test_calc.py +4 −1
  ✗ bash make test (exit 2)
  ✓ edit calc.py +3 −1
  ✓ bash git push -u origin average-of-nothing
  ✓ PR #7 opened

Waiting for CI on #7.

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
done · 1 PR merged · safe to close · 45s · $0.13 · 112k tok
```
- The `✗` is not a problem: lol wrote the failing test first, then the fix.
- The text in the middle is the agent's own report. Read `Assumed:` and `Deferred:`: where it guessed, and what it left out.
- `judge: met` means that a separate check compared the result with your goal. If it finds something missing, lol goes on by itself.
- The last lines, from `verified` to `done`, are measured by lol, not written by the model. `safe to close` means that nothing of the run is still at work in the background.

Not quite what you want?
- **To merge it yourself**, say so: `/goal average of an empty list crashes, open the PR but don't merge` ([a shorter lead](reviews-and-ci.md#keep-it-on-a-shorter-lead)).
- **To talk first**, leave `/goal` out: lol answers a plain line, or does it, and stops ([a line, or a goal](big-tasks.md#a-line-or-a-goal)).
- **It stopped with an error**: run its `fix:` line, or look it up under [when something goes wrong](trouble.md).

Next: [give it something big](big-tasks.md).

## At the prompt
| You want | Do |
|---|---|
| the commands | type `/`: they show as you type, your project's own too. `/help` says what each does |
| a text of several lines | paste it, or start a new line with Ctrl-J (in many terminals Shift-Enter too). More than three pasted lines show as `[pasted #1: 40 lines]` and are sent whole |
| what you typed before | `↑`, also from earlier sessions; Ctrl-R searches |
| the last change to your line back | Ctrl-Z |
| to leave, and go on later | `/exit` or Ctrl-C twice, then `lol -c` in the same project |

In your shell, `lol -h` lists every command and flag, and a mistyped one gets the right one named. Each subcommand has its own `-h`: `lol connect -h`. Each short flag has a long form: `lol --help`, `lol --version`, `lol --print` (`-p`), `lol --continue`, `lol --resume`, `lol --model`, `lol --worktree`.

## All of `lol init`
```
$ lol init
  whose key do you have?
    1 openrouter
    2 z.ai
    3 anthropic
    4 openai
    5 deepseek
    6 ollama (local)
    7 other (any URL: a router signs you in, else a key)
  > 7
  url       > http://127.0.0.1:18093
  name [local] > work
  key (hidden) ['-' none] > 
  ✓ work: 2 models (claude-opus-5-5, glm-5.4)
  add another provider? [y/N] > n
  default model [claude-opus-5-5] > 
  ✓ saved /home/me/.lol/config.toml (0600) — run `lol` in any repo
```
The key is not shown while you type. Three things can stand in for it: `$MY_KEY` (an environment variable), `!pass show my-key` (a command that prints it) and `-` (none, for a server that needs no key). Enter takes what the brackets show. If the URL is wrong, or nothing answers there, `lol init` says so and asks for it again.

Run it again to add, replace or delete a provider, or `lol connect <url>` to give the one at that URL a new key. The file it replaces stays as `config.toml.bak`.

## In a container, or a script
Install what is missing first, as root:

| Image | Run |
|---|---|
| Debian, Ubuntu | `apt-get update && apt-get install -y curl openssl ca-certificates git` |
| Alpine | `apk add curl openssl git` |
| Fedora | `dnf install -y openssl git` |

Then install lol where `docker run` and every shell find it. The `PATH` line that the script writes otherwise is read by your own shells only:
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | LOL_INSTALL_DIR=/usr/local/bin sh
```
The signature check needs OpenSSL 3 or `ssh-keygen` (every Mac has it). Without either nothing is installed, and the script prints the command that installs OpenSSL.

lol may be the container's first process (`docker run … lol -p "…"`): it waits for what commands leave behind itself, so `--init` is not needed. With a limit of processes (`--pids-limit`), leave room for lol's own threads beside what your build starts.

Without a terminal the script does not start `lol init`: set the provider's key in the environment, and run tasks with [`lol -p`](scripts.md).
