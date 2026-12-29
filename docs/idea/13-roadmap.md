# 13 — Roadmap

Each milestone ends usable. Each is one `/planx` → `/feature` run.

| M | Ships | Done when |
|---|---|---|
| 0 | Skeleton: CMake/Ninja/presets, `lol -v`, `-h`, CI (build + test + asan), `bin/setup` `bin/check` | `bin/check` green in CI on Linux ✓ |
| 1 | One provider, streaming, the tool set, REPL with history, `-p` | `lol -p "add a test for X"` edits a real repo and runs its tests ✓ `tests/e2e/headless_test.cpp`, shipped in v0.1.0 |
| 2 | Providers config, fuzzy live model names, `/model`, `lol models`, three API formats, `lol.db` sessions, `-c`/`-r` | switch between router, OpenRouter, z.ai mid-session; resume after kill -9 ✓ `tests/e2e/model_test.cpp`, `resume_test.cpp`, the soak's kill -9 (`soak_test.cpp`) |
| 3 | `/feature` + judge loop, `task` subagents + mailbox, model staff by words, auto staff with spending limits, status line + agent panel (tokens, subs, ETA, PRs) | a `/feature` run on this repo reaches a merged PR with zero human messages ✓ `tests/e2e/feature_test.cpp`, `hive_test.cpp` (recorded provider); at scale, three ~100k-line PRs through 13 compactions to `met` (`scale_test.cpp`) |
| 4 | `/planx`, `/init` (new + existing), built-in skills, repo command/skill discovery (`.claude`, `.opencode`) | `/init` on 3 real repos yields a CLAUDE.md the owner keeps ✓ `tests/e2e/plan_test.cpp`, `commands_test.cpp`; `/init` shipped in v0.1.0 |
| 5 | Message queue, heavy queue (ledger + `heavy` interop), worktrees, hygiene guards, terminal title + bell | 4 lols on one box, no fake timeouts; each VS Code window title shows its run's state ✓ `tests/e2e/worktree_test.cpp`, the heavy ledger (`tests/store_heavy_test.cpp`), the title (`tests/app_title_test.cpp`) |
| 6 | Linux releases (x86_64, aarch64 static), `lol update`, `install.sh`, Pages site | `curl … | sh && lol update` on a fresh box ✓ every release since v0.1.0 is published by `release.yml`, whose `verify` job runs exactly that on four distros per arch |
| 7 | Eval: 20 real tasks on public repos, lol vs Claude Code + `/goal` | lol finishes more tasks with fewer human messages, at ≤ the token cost; plus the big-task track (tasks 41–43: a 2k-file rename, a 10k-line migration, a stacked two-PR program). planned (plan 2026/12/18/101): 20 tasks frozen in `evals/m7.txt`, lol vs Claude Code + `/goal`, same model via OpenRouter; the harness and its dry runs are built, the paid runs are deferred |
| 8 | macOS arm64 ([decision 022](../decisions/022-macos-arm64.md)) | release + CI on macOS ✓ v1.4: `ci.yml`'s `macos` job, `release.yml`'s `verify-macos` |
| 9 | lol on the web ([19](19-web.md), [decision 029](../decisions/029-web-and-relay.md)): the page, your own relay, every server's tasks and terminals | the page and a relay are live ✓ the relay's tests start tasks and open terminals in a real tmux on a stand-in for a server (`web/packages/relay`); `web/apps/web/app/deck/deck.e2e.test.ts` drives the page, the hub and a relay together in a real browser, through a cut connection and a new relay |

Parked, not scheduled: client/server ([17](17-client-server.md)).

## Limits
Order is the plan; dates aren't promised. Every milestone after 1 is built with lol itself (dogfood), falling back to Claude Code only when lol can't yet.
