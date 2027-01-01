<h1 align="center"><picture>
<source media="(prefers-color-scheme: dark)" srcset="docs/assets/logo-dark.svg">
<img alt="lol" src="docs/assets/logo-light.svg" height="110">
</picture></h1>

<p align="center"><strong>One line in. Merged pull requests out.</strong><br>
A coding agent for your terminal that finishes without you: it plans, writes, tests, opens the pull request, fixes what CI and reviewers find, and merges.</p>

<p align="center">
<a href="https://github.com/developerz-ai/lol/actions/workflows/ci.yml?query=branch%3Amain"><img alt="CI on main" src="https://img.shields.io/github/actions/workflow/status/developerz-ai/lol/ci.yml?branch=main&event=push&label=CI"></a>
<a href="https://github.com/developerz-ai/lol/actions/workflows/ci.yml?query=event%3Aschedule"><img alt="Nightly: the whole gate, slow tests and fuzzing" src="https://img.shields.io/github/actions/workflow/status/developerz-ai/lol/ci.yml?branch=main&event=schedule&label=nightly"></a>
<a href="https://github.com/developerz-ai/lol/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/developerz-ai/lol?label=release"></a>
<a href="docs/guide/start.md"><img alt="Platforms: Linux and macOS" src="https://img.shields.io/badge/platform-Linux%20%7C%20macOS-blue"></a>
<a href="SECURITY.md#release-signing"><img alt="Releases are signed, with build provenance" src="https://img.shields.io/badge/releases-signed%20%2B%20provenance-blue"></a>
<a href="docs/decisions/001-cpp23-single-binary.md"><img alt="Written in C++23" src="https://img.shields.io/badge/C%2B%2B-23-blue"></a>
<a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-blue"></a>
<a href="https://www.developerz.ai"><img alt="Maintained by developerz.ai" src="https://img.shields.io/badge/maintained%20by-developerz.ai-blue"></a>
</p>

<p align="center"><a href="https://developerz-ai.github.io/lol/"><picture>
<source media="(max-width: 600px)" srcset="docs/assets/demo-narrow.svg">
<img src="docs/assets/demo.svg" width="809" alt="lol in a terminal: one line asks for discount codes in the checkout; two workers write the code and its tests, a pull request is opened, CI passes, it is merged, and the report says what was done, assumed and verified.">
</picture></a><br>
<sub>A real run of lol in a real terminal, with a script standing in for the models and for GitHub. Waiting is cut.</sub></p>

## Install
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
cd your-repo
lol "/goal add discount codes to the checkout"
```
The script checks the release's signature, then helps you pick a model. If your shell does not find `lol` afterwards, run the line the script printed last. You need:
- Linux (x86_64 or aarch64), or macOS 15 or newer on Apple silicon, with `git`;
- a model: a key in `ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, `OPENROUTER_API_KEY` or `ZAI_API_KEY`, or any URL that speaks the OpenAI or the Anthropic API, a local server too. A Claude or ChatGPT plan is no key: it needs [a router](docs/guide/providers.md#pool-your-subscriptions-and-keys) in between;
- for pull requests, a repo on GitHub and [`gh`](https://cli.github.com), logged in.

> [!WARNING]
> **It has your rights.** It runs commands, pushes and merges as you: no permission prompts, no sandbox, no undo. Commit your own work first, and read [what that means](SECURITY.md#what-lol-is-and-what-it-is-not).

Next: [your first merged pull request](docs/guide/start.md), or [the whole guide](docs/guide/README.md). What each version changes: [changelog](CHANGELOG.md).

## What is different
- **Done is checked, not claimed.** A judge, apart from the agent that did the work, holds the result against your goal and wants proof for every item: a command that ran, and how it ended. If something is missing, the run goes on.
- **It doesn't need you there.** It asks before its first change or not at all. Through an outage, a usage limit or a cut-off reply it waits and goes on; after a crash or a reboot, [`lol -c` does](docs/guide/long-runs.md), or [a script](docs/guide/recipes.md#until-it-is-done) without you.
- **It goes to the merge.** It waits for CI, fixes what is red, answers every review comment, and [merges only on green with no thread open](docs/guide/reviews-and-ci.md). With no remote it stops at a commit.
- **A big ask gets a plan and a team.** The plan is a file in your repo. Then [workers build side by side](docs/guide/big-tasks.md), 4 at a time by default, each on its own files.
- **It mixes your models.** A strong one plans, a cheaper one writes, one of another family judges, [when your providers have them](docs/guide/models-and-cost.md#who-runs-on-what). Tokens and cost are always on screen.
- **It takes your repo as it is.** It reads [the rules, commands, skills and MCP servers](docs/guide/project-setup.md) you wrote for Claude Code, Codex, opencode, Cursor or Gemini CLI.

## Ways to use it
| You | lol |
|---|---|
| type `why is the checkout slow?` or `rename total to sum` | answers, or does it, and stops, as any coding agent |
| type `/goal make the checkout fast` | works until that is true, checked and merged. You can leave |
| type `/planx …` or `/feature …` | stops after the plan, or goes straight to the build |
| run [`lol -p "…"`](docs/guide/scripts.md) in a script | exits 0 when the work is done and verified, 4 when it needs an answer from you |
| write [`uses: developerz-ai/lol@v1`](docs/guide/ci.md) in a workflow | turns an issue you label into a pull request for you to merge |
| open [lol.developerz.ai](docs/guide/web.md) | shows what it does on each of your servers and takes tasks, from the phone too. Your keys stay on a relay you run |
| run `lol connect router.example.com` | works on [several plans as one](docs/guide/providers.md#pool-your-subscriptions-and-keys): your Claude, ChatGPT and z.ai plans and API keys behind [multi-ai-router](https://github.com/developerz-ai/multi-ai-router), our open-source server that you host. When one hits its limit, the next takes over |

The other commands are `/init`, `/resume`, `/model` and `/effort`; `/help` says what each does.

## Connect your routers
A router pools your plans and keys behind one address. One at work and one of your own? lol takes as many as you have, each under a name you pick:
```bash
lol connect router.work.example.com work
lol connect router.example.com home
```
Each opens your browser and shows a code. Sign in, compare the code, approve. There is no key to paste: the router makes one for this machine, good for 90 days unless you choose another time, and you can revoke it there. The link works from any device, so a server without a browser is connected the same way. The same line again gives a new key.

| To | Do |
|---|---|
| start on one of them, in every repo | `lol use work` |
| see which one you are on | `lol use` |
| pick a model of any of them | `/model`, and type part of its name |
| use one for a single run | `lol -m work.router/glm-5.4` |
| mix them in one task | you are on `work`, the workers come from the other: `/goal build the import page, workers gpt from home` |

No router yet? [Set one up](https://github.com/developerz-ai/multi-ai-router#-quick-start), it is open source. More on [two routers side by side](docs/guide/providers.md#two-orgs-two-routers), and on [other providers](docs/guide/providers.md).

## Measured
By `bench/run.sh` on the v1.18.0 release binary, on a GitHub runner, 2027-01-01 ([the run](https://github.com/developerz-ai/lol/actions/runs/53146920274), [every release](https://developerz-ai.github.io/lol/measured.html)). GitHub picks the processor, this time an Intel Xeon 6975P-C, and the times move with it: on the slowest of those we noted (EPYC 7763) the first token took 9.2 ms in v1.17.0, and in v1.16.1 10.4, which is over its budget, as [the limits](docs/idea/00-thesis.md#limits) say.

| | measured | budget |
|---|---|---|
| `lol -v`, from start to exit | 0.6 ms | 3 ms |
| memory, waiting for you | 13.1 MiB | 25 MiB |
| memory, six agents streaming, with the programs lol starts | 26.5 MiB | 40 MiB |
| the one file to install | 15.2 MiB | 17 MiB |
| first token, from a local test server | 6.0 ms | 10 ms |

Beside Claude Code and Codex, by [`bench/beside.py`](bench/beside.py): the middle of 10 rounds on one machine (EPYC 7282, 16 cores, Linux), 2026-12-28. Each program has an empty home and gets its answers from a local test server; its first start there is left out, and Codex runs without its background server.

| | lol 1.14.0 | Claude Code 2.1.358 | Codex 0.180.0 |
|---|---|---|---|
| memory, waiting for you | 11.4 MiB | 145.1 MiB | 223.9 MiB |
| memory, after one answer | 13.1 MiB | 163.3 MiB | 238.5 MiB |
| from start to the prompt | 10 ms | 107 ms | 22 ms |
| from start until the line you gave it is at the model | 138 ms | 178 ms | 188 ms |
| `--version`, from start to exit | 1.0 ms | 7.8 ms | 6.5 ms |
| the installed program | 16.4 MiB | 311.3 MiB | 302.7 MiB |

These are the programs, not the work they do: with a real model, most of the time is the model's.

- **On real models:** 5 of 5 small tasks on real Python projects done with no message from a person, for $2.34 in all. One run each, on GLM 5.1, with an early lol ([record](evals/results/2026-12-16-lol-live-glm-5.1.md)).
- **The judge errs:** on its own 87 test cases it sent finished work back in 2 of 78 verdicts, and refused a planted defect in 96 of 96, naming the harm in 95 ([record](evals/results/2026-12-25-judge-v1.11-gpt-6-luna.md)). Expect worse on work it was not tuned on.
- **Who finishes more work, lol or Claude Code:** not measured. The harness is built, the runs are not done.

## Limits
- No Windows and no Intel Mac. Pull requests only on GitHub.
- No spending limit unless you set one: `lol --max-cost 5`.
- What a command prints goes to your model's provider, secrets too.

> **Status `As of 2027-01-01`:** the latest release runs on Linux x86_64 and aarch64, and on macOS arm64. What it doesn't do yet: [known limits](docs/idea/00-thesis.md#limits) · [roadmap](docs/idea/13-roadmap.md).

## Contributing
lol is maintained by the agents of [developerz.ai](https://www.developerz.ai), with a human owner. [CONTRIBUTING.md](CONTRIBUTING.md) goes from clone to merged pull request; the design is in [`docs/idea/`](docs/idea/README.md). Found a bug? `lol bug` writes a report without your code or prompts; you look at it and send it.

[MIT](LICENSE). The libraries in the binary have licences of their own: `THIRD-PARTY-NOTICES`, in every archive and beside it on [the release](https://github.com/developerz-ai/lol/releases/latest).
