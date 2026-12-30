# Reviewer instructions — developerz-ai/lol

> Read by the developerz.ai reviewer at EVERY review of this repository, at the base branch
> tip, as this repo's own layer of the reviewer's prompt. It refines the platform rules (a
> finding is cited or withheld) and never overrides them. `CLAUDE.md` is the source of truth;
> `docs/idea/` is the spec. Keep this file under 12,000 characters — past that it is cut.

## Stack

lol is a coding agent CLI: one static C++23 binary, Linux and macOS arm64 (`docs/decisions/022-macos-arm64.md`). GCC 14+ / Clang 19+ with libstdc++, CMake 3.28+ presets, Ninja, deps only from the vcpkg manifest (`vcpkg.json`, pinned baseline): Boost.Asio/Beast/JSON/URL/Regex, OpenSSL, SQLiteCpp, toml++, md4c, Highway, Catch2 v3 (argv parsing is hand-written in `src/lol/cli.cpp`); isocline as a vcpkg overlay port (`vcpkg-ports/isocline`). Module layout and the dependency rule: `docs/idea/12-architecture.md`. Exact types and signatures: `docs/idea/15-contracts.md`.

The gate is `bin/check`; CI runs exactly it, on GCC 14 and Clang 19. A change that does not pass it is not proven, whatever its description says.

## What to reject

**Spec drift (`CLAUDE.md` § Rules)**
- Behaviour that differs from `docs/idea/` without the doc changed in the same PR. The doc wins.
- A new command, flag or concept without a decision record in `docs/decisions/`. Seven commands (`/goal`, `/planx`, `/feature`, `/init`, `/resume`, `/model`, `/effort`).
- Docs, README or prompts describing unbuilt behaviour as existing.
- A breaking change to what the v1 promise covers (`docs/decisions/014-v1-stability.md`: flags and exit codes, `--json` events, config keys, `lol.db` upgrades, the `.claude/` paths lol reads) without a major version.

**Yolo only (decision 002)**
- Any permission system, approval prompt, allow/deny list, ask-user tool other than `ask` (decision 002), hook mechanism, settings UI, prompt-injection filter or "safe mode". The only brakes are the hygiene guards (`docs/idea/09-hygiene.md`) and the one stop: spending money.
- A mid-run question to the user, or a code path where a run can stall waiting on a human (the only exception: main's `ask` of decisions 002 and 017: before its first change, defaults after 60 s in the REPL; with no user at the keyboard it ends the run with exit 4 instead of waiting; workers never ask).

**Resource lifetimes (RAII everything)**
- A process, fd, pipe, temp file or dir, SQLite transaction, worktree, heavy slot, terminal mode or cancellation registration not owned by an object that releases it in its destructor. A bare `close()`, `free()`, `delete`, `kill()` or `rollback` in business code is a finding.
- A child process that survives its owner (no process-group kill in the destructor, no `PR_SET_PDEATHSIG` where the spec asks for it).
- A temp dir in a test that is not removed by a destructor.

**Errors (`std::expected` for failure)**
- A fallible function on a hot path that throws instead of returning `std::expected<T, Error>`. Exceptions are allowed only at boundaries (config parse, startup) and must be caught there.
- A swallowed error: an ignored `std::expected`, a `catch (...) {}`, a fallback value that hides an I/O failure, a `[[nodiscard]]` result discarded without a reason in a comment.
- A network or process call with no timeout and no cancellation path.

**Memory and speed (`docs/idea/12-architecture.md` § Memory and speed)**
- Per-turn allocations (SSE chunks, deltas, tool-call JSON) not going through the turn's `std::pmr` / Boost.JSON monotonic resource where the spec says arena.
- Unbounded buffers: tool output held whole in RAM instead of capped and streamed to `tmp/lol/`.
- Heavy Boost headers in a public header where a forward declaration or pimpl does the job; Asio/Beast implementation compiled anywhere but `src/boost_impl.cpp`.
- `std::flat_map` (needs GCC 15): use `boost::container::flat_map`.

**Layering**
- An include against the dependency rule in `docs/idea/12-architecture.md` § Modules (the one source; the scripts stage of `bin/check` enforces it). A change to the rule changes that doc in the same PR.
- Logging to stdout/stderr from REPL code paths: it corrupts the status line. Logs go to `~/.lol/logs/` (`app/log.hpp`).
- A text cut before its keys are out (`substr`, `utf8_prefix`, `first_line` in front of what is stored, shown or sent): half a key is one no scrubber knows. Scrub first, or cut with `config::first_bytes` / `last_bytes`.
- Writing a `.lol/` directory into a repo. Project state is `.claude/`, scratch is `tmp/lol/` (decision 004).
- A dependency added outside `vcpkg.json`, or a FetchContent/CPM download.
- Third-party source in git: a `third_party/` or `vendor/` dir, copied library files, a tracked `.tar`/`.zip`/`.a`/`.so`. vcpkg downloads everything, pinned by baseline or SHA512; a library not in the registry becomes an overlay port under `vcpkg-ports/` (recipe only).

**Tests**
- Behaviour change without a test in `tests/<module>_test.cpp`; the failure case comes first.
- A test that is not hermetic: real network (only a local server on `127.0.0.1:0`), a real provider or key, the user's home dir, wall-clock sleeps used as synchronisation, global state left behind.
- A test case without its module tag (`[net]`, `[store]`...), or a slow, concurrent or end-to-end test without its tag (`[slow]`, `[concurrency]`, `[e2e]`): tags are ctest labels the gates select by.
- A loosened warning, a disabled clang-tidy check, a sanitizer suppression or a weakened assertion used to get green: fix the cause.

**Public tree**
- Any private repo, client, person, host, email, key or home-directory path in a tracked file. This repo is public.
- A secret value anywhere, including test fixtures that look real.

**Prompts and skills (`prompts/`, `skills/`)**
- Provider-specific wording in a prompt meant for every provider; a rule without its why.

**`web/` (hub and relay, decision 029; Bun and Ultimate, its rules are `web/CLAUDE.md`, not the C++ ones above)**
- A user's SSH key, provider key, server address or code that reaches the hub (`web/apps/web`), its database, its logs or a push message. They are on the relay alone.
- A relay query on boxes, sessions, keys, providers or uploads that is not scoped by the member of the request, or an id from the client used before that check. A token accepted without its audience being this relay's own address.
- A stored key or password in the clear, sent back to the page, or in a log or an error text.
- A command for a box built by pasting a name, path or text of a user into shell source instead of passing it as a quoted argument.
- On a box: a file of the relay outside `~/.lol/web` (but for its marked part of `~/.lol/config.toml`, `authorized_keys`, and what a shown setup step installs), a daemon left there, or a clean-up that can reach a file of a repo, a volume or a tagged image.
- A guard switched off or made a warning in `web/guards/shipped.json`, a floor lowered or a coverage exclusion without a real why in `web/x.verify.json`.
- A change to `web/packages/protocol` that the hub or the relay of the version before cannot read: the two are updated a minute apart.
- An import across the line: `src/` or `tests/` opening a file of `web/`, or `web/` one outside it.

## Gates that matter

- `check` — the aggregate job in `.github/workflows/ci.yml` and the one entry in `pr.required_checks`. It is red when a job it needs is: `lint`, a `bin/check (<leg>)`, `macos`, `web-verdict`, `action`, `revert-guard`. A docs-only change skips the build legs; `lint` runs the docs' tests, and a red one is a red `check`; a change under `web/` alone runs the `web-*` legs and no C++ leg, a C++ change no `web-*` leg.
- A fake green is a finding: a skipped or loosened gate, a disabled test, a budget raised to pass.
- `bin/check` locally, exit 0; `bin/check -h` lists the stages. Exit 75 means a precondition was missing (the environment, not the change); 79 is a scoped run (`bin/check <paths>`) that passed and leaves the rest to CI; any other non-zero is red.
- `bin/check-public-tree`: a finding names the file and rule only; fix the file, never widen the allowlist to pass.
- Sanitizer and `-Werror` builds are the proof for memory and UB claims; a PR that says "leak-free" without them is not proven.

## Never flag

- The absence of a permission, confirmation or sandbox layer: by design (decision 002).
- A hygiene-guard bypass that needs a deliberately crafted command (shell tricks around `git commit`, rewritten git diff config, a secret split on purpose): the guards catch an honest model's accidents, not an adversary (`docs/idea/09-hygiene.md` § What the guards are for). Do flag a guard that misses a mistake a careful model plausibly makes, such as a path with a space or a common git invocation.
- Linux-only APIs in `src/lol/os/*_linux.cpp`: the macOS half is beside it. Do flag one anywhere else (`inotify`, `PR_SET_PDEATHSIG`, `close_range`, `/proc`, `malloc_trim`): it breaks the macOS build.
- Exceptions thrown and caught at a boundary (config parse, startup, `main`).
- `-static-libstdc++`, static linking, musl's own malloc (docs/idea/12), LTO in release: measured choices.
- Dense, imperative prose in `prompts/` and `skills/`: written for models on purpose.
- Big PRs: a slice lands whole, by owner choice.
- Hardcoded expectations in tests, recorded SSE fixtures under `tests/fixtures/`, the planted bugs in `tests/canary/`.
- `tmp/`, `.claude/worktrees/`, `.codegraph/`, `.vscode/` and the `.dz/` directory's own layout: platform or local tooling.
- Missing Windows or Intel Mac handling.
