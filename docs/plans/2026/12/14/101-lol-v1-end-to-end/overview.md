# lol v1 — end to end

## Goal
Build lol from the M0 skeleton to v1: an autonomous coding agent CLI that runs `/feature` on a real repo to a merged PR with zero human messages, across any mix of providers, released as static Linux binaries with `lol update`. Linux only ([decision 005](../../../../../decisions/005-linux-first.md)); client/server is parked ([17](../../../../../idea/17-client-server.md)); slice 06 ships only the `Executor` seam. The spec is `docs/idea/`; this plan only orders and slices it.

## Context
- Spec: `docs/idea/00`–`16`; exact shapes: `docs/idea/15-contracts.md`; systems tricks: `docs/idea/16-systems-tricks.md`.
- Stack + ready CMake/vcpkg/release files: `docs/research/cpp-stack.md` §§ 2, 3, 9.
- Prompt/tool behaviour to copy: `docs/research/coding-agents.md` §§ 2, 4, 5, 7, 9.
- Today: `src/main.cpp`, `src/lol/cli.{hpp,cpp}` (M0 arg parsing), `tests/cli_test.cpp`, `bin/check` (format + ASan build + ctest), `.github/workflows/ci.yml`.
- Built-in prompts `prompts/`, skills `skills/`: content done, embedding not.

## Slices (start order; same number = may run in parallel)
| # | Slice | Owns (exclusive paths) | Starts after |
|---|---|---|---|
| 01 | [build and deps](01-build-and-deps.md) | `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `cmake/**`, `bin/**`, `.github/workflows/ci.yml`, `src/boost_impl.cpp`, `vcpkg-ports/**`, `vcpkg-configuration.json`, `.clang-tidy`, `tests/support/temp_dir.hpp` | — |
| 02 | [net](02-net.md) | `src/lol/net/**`, `tests/net_*` | 01 |
| 02 | [config](03-config.md) | `src/lol/config/**`, `tests/config_*` | 01 |
| 02 | [store](04-store.md) | `src/lol/store/**`, `tests/store_*` | 01 |
| 03 | [provider](05-provider.md) | `src/lol/provider/**`, `tests/provider_*`, `tests/fixtures/sse/**` | net, config |
| 03 | [tools](06-tools.md) | `src/lol/tools/**`, `src/lol/guards/**`, `tests/tools_*`, `tests/guards_*` | config, store |
| 04 | [agent](07-agent.md) | `src/lol/agent/**`, `src/lol/prompt/**`, `tests/agent_*` | provider, tools |
| 05 | [ui](08-ui.md) | `src/lol/ui/**`, `tests/ui_*` | agent |
| 06 | [app wiring](09-app.md) | `src/main.cpp`, `src/lol/cli.*`, `src/lol/app/**`, `tests/cli_test.cpp`, `tests/e2e/**` | ui |
| 07 | [update and release](10-update-release.md) | `src/lol/update/**`, `.github/workflows/release.yml`, `ci/**`, `install.sh`, `tests/update_*` | app |
| 07 | [site](11-site.md) | `site/**`, `.github/workflows/pages.yml` | app (content), none (scaffold) |
| 07 | [bench and eval](12-bench-eval.md) | `bench/**`, `evals/**` | app |

Coordinator-owned (edit before dispatching a wave, never by a worker): `docs/idea/**` (a spec change), `README.md`, `CLAUDE.md`, `docs/README.md`, this plan dir.

## Milestone map
M1 = 01–06 + 09 minimal REPL/-p with one provider · M2 = 03 providers + live model names + 04 sessions + 05 all dialects · M3 = 07 judge/subagents + 08 status · M4 = 07 repo imports + skills + /init /planx · M5 = 06 guards/heavy + 09 queues/worktrees · M6 = 10 + 11 · M7 = 12.
A milestone ships as one PR (big PRs fine); two in flight only when independent.

## Done when
- `heavy bin/check` green: format, clang-tidy, ASan+UBSan and TSan builds, all tests, bench budgets ([12 § budgets](../../../../../idea/12-architecture.md)).
- `tests/e2e`: a recorded-provider run of `lol -p` edits a fixture repo, runs its test, exits 0; a `/feature` run against a fixture with a failing test reaches judge `met`.
- Live smoke on the owner's box: `lol -p "add a unit test for cli::parse --json without -p"` in this repo with a real provider → PR merged.
- Release `v0.1.0` published (linux x86_64/aarch64 static), `curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh && lol update` works on a fresh box.
- `evals/`: lol vs Claude Code + `/goal` on 20 tasks, results table committed.

## Risks
- vcpkg + Boost not installed on the owner's box: slice 01 makes `bin/setup` bootstrap vcpkg into `~/.cache/lol-vcpkg` (or `$VCPKG_ROOT`); the pc repo should get a module for it.
- Static OpenSSL CA discovery and musl DNS: covered in research § 4, § 8; test on Alpine + Debian + macOS in CI.
- OpenAI-compat quirks differ per provider: the quirk table is data (config + host defaults), tested with recorded fixtures per provider.
- Ultimate static export for Pages is unverified: slice 11 starts with that check; fallback is plain static HTML generated from `docs/idea/*.md` by a 100-line script.
- The judge can say `met` wrongly: evidence must include command exit codes from this run; e2e covers a false-claim case.
