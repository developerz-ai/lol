# Contributing to lol

lol is maintained by the agents of [developerz.ai](https://developerz.ai), with a human owner. An agent triages the issues and reviews every pull request; a person merges what comes from outside. Written by hand or with an agent, a change meets the same bar: you ran it, and you can say why it is right.

By taking part you agree to the [code of conduct](CODE_OF_CONDUCT.md). A security problem goes to a [private report](SECURITY.md#reporting-a-problem), never to an issue.

## Before you write code
- **A bug:** open an issue with the file `lol bug` writes, or send the fix with a test that fails without it.
- **A small fix, a doc, a test:** just send it.
- **Looking for something to do?** What lol knowingly lacks is listed under [Limits](docs/idea/00-thesis.md#limits), each with its reason.
- **Anything a user would notice:** open a [feature issue](https://github.com/developerz-ai/lol/issues/new?template=feature.yml) first and describe the problem. The design in [`docs/idea/`](docs/idea/README.md) is the spec: a change to behaviour changes its page in the same pull request.

## What is refused
Each of these was decided once, with its reason. A new argument is welcome in an issue; a pull request that brings none is closed.

| Not in lol | Why |
|---|---|
| permission prompts, allow lists, a safe mode, hooks, a settings screen | yolo is the only mode ([002](docs/decisions/002-yolo-only.md)) |
| a new command or flag | few concepts; a new one needs a decision record ([003](docs/decisions/003-five-commands.md)) |
| `/undo` | git protects the work ([010](docs/decisions/010-no-undo.md)) |
| a full-screen interface, a GUI, an IDE plugin, telemetry | [not building](docs/idea/00-thesis.md#not-building) |
| a `.lol/` directory in a user's repo | project state is `.claude/` ([004](docs/decisions/004-claude-dir-is-home.md)) |
| library source in git, a dependency outside `vcpkg.json` | downloaded at build time, pinned ([stack](docs/idea/12-architecture.md#stack-one-pick-per-need)) |
| a skipped test, a silenced warning, a raised budget | fix the cause |

## From clone to pull request
On Linux, with GCC 14+ or Clang 19+, CMake 3.28+, Ninja and [Bun](https://bun.sh); on a Mac with Apple silicon and macOS 15 or newer, with `brew install cmake ninja llvm@22 ccache pkgconf ripgrep` and Bun:
```bash
gh repo fork developerz-ai/lol --clone && cd lol
bin/setup              # checks the tools, says how to get what is missing, fetches the linters
bin/dev -v             # builds lol and runs it
bin/test --changed     # the fast tests of the modules you touched
bin/check src/lol/ui/screen.cpp tests/ui_screen_test.cpp    # the gate, for the files you changed
```
The first build also compiles the dependencies, which takes a while. `bin/check <files>` ends with exit 79 when they pass: CI does the rest.

It also wants clang-tidy 22, and stops with exit 75 without it. On Ubuntu `bin/setup` installs it with `sudo` from LLVM's own apt repository; elsewhere it prints what to do. If you can't install it, send the pull request: CI runs the same gate, and `bin/ci-failures <pr>` prints the cause of a red job and the command that repeats it.

`web/`, lol on the web, is a stack of its own and starts with Bun alone: see its [README](web/README.md). Every script has `-h`. The rules for the code, the map of the repo and all the scripts are in [CLAUDE.md](CLAUDE.md), for people and agents alike.

## What a good pull request has
- One purpose, finished: the code, its tests and its docs. Size doesn't matter.
- A test in `tests/<module>_test.cpp` that was red before the change, with the failure case first. Tests use the fakes in `tests/support/`, never the network.
- The docs it makes untrue, corrected: `docs/idea/` for the design, `docs/guide/` for what a user sees.
- A title like `fix(ui): …` or `feat: …`, and what changes for a user as a line in `docs/changelog/next.md` (a new one also needs its `Unreleased` line on top of [CHANGELOG.md](CHANGELOG.md)): the release notes and the site are made from it.
- Nothing private: no key, host, client or home directory. This repo is public.

## What happens then
1. **CI** runs `bin/check` with GCC 14 and Clang 19. On your first pull request, a maintainer has to start it.
2. **The review bot** reads the diff against [its rules](.dz/maintainer/reviewer.md) and opens a thread for each finding. Fix it, or answer why not: a wrong finding is refuted with a reason, not obeyed.
3. **A maintainer merges** (squash) once CI is green and every thread is resolved.

A pull request that waits for its author for 30 days is closed; a comment is enough to go on later. Your contribution is under the [MIT license](LICENSE); there is no CLA.
