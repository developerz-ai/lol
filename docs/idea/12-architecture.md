# 12 — Architecture

C++23, one binary, low memory, fast everything. **Linux first** ([decision 005](../decisions/005-linux-first.md)): v1 targets Linux x86_64/aarch64 only, so Linux APIs (`PR_SET_PDEATHSIG`, `close_range`, `/proc`, `malloc_trim`) are used directly behind small wrappers. Full stack research with versions and ready-to-adapt files: [../research/cpp-stack.md](../research/cpp-stack.md) (`As of 2026-12-14`).

## Stack (one pick per need)
| Need | Pick | Why |
|---|---|---|
| deps | **vcpkg manifest** (`vcpkg.json`, pinned baseline), all static | static OpenSSL + reproducible; CPM/FetchContent can't do that well |
| HTTP/TLS/SSE | **Boost.Beast + Asio + OpenSSL 3.5 LTS** | native `co_await`, byte-level SSE parsing, cancellation; we own redirects, proxy, CA lookup |
| JSON | **Boost.JSON** | tool args are arbitrary JSON; `stream_parser`; allocator-aware (arenas) |
| URL | Boost.URL | base_url, proxies, redirects |
| SQLite | **SQLiteCpp** + sqlite 3.53 (WAL) | thin RAII: `Database`, `Statement`, `Transaction` |
| CLI args | hand-written, `src/lol/cli.cpp` | five commands and a short flag table need no library |
| line editing | **isocline** (vcpkg overlay port `vcpkg-ports/isocline`, MIT) | history, completion, multiline, no deps; replxx/linenoise-ng are dead |
| formatting | `std::format` | in the standard library; a second formatter would only add size |
| markdown | **md4c** → own ANSI renderer | streaming-friendly SAX; no full-screen TUI |
| subprocess | own `fork`/`execve` (`tools/process.cpp`, `proc/spawn.cpp`) + `pidfd` reaping | no allocation between fork and exec, its own process group, tree kill; a library could not promise the first |
| config | **toml++** | good errors with positions |
| SIMD | **Google Highway** (runtime dispatch, own CPU detection) | one static musl binary runs SSE2…AVX-512 / NEON…SVE at the CPU's width; musl has no ifunc, so `target_clones` is out ([16 § SIMD](16-systems-tricks.md#simd-byte-scanning)) |
| search | `rg --json` when on PATH, else Boost.Regex + fs walk | rg is unbeatable; Regex guards catastrophic patterns |
| logging | own, `app/log`: one `write` per line to `~/.lol/logs/`, rotated. What is logged: a failure, a decision lol made by itself (a failover, a park, a reload, a key fetched again), and one line per exit with where its time went; never routine steps, prompts or tool output (those are in lol.db and the tool's full-output file) | never stdout in the REPL; a kill loses nothing, and spdlog + fmt cost 0.32 MiB of the size budget |
| allocator | **musl's own** | measured, not assumed: § Allocator |
| tests | **Catch2 v3** | one ctest entry per case (so `ctest -R`/`-L` select), run as Catch2 shards in the gate |
| format/lint | clang-format, clang-tidy (`.clang-format`, `.clang-tidy`), **LLVM 19** locally and in CI (pinned in `scripts/lib/llvm.ts`, asserted against `ci.yml`) | in `bin/check`; another major is refused, never used: 22 flags code 19 passes |
| dev scripts | **Bun + TypeScript** in `scripts/` (devDependencies: typescript, @biomejs/biome, @types/bun, pinned in `bun.lock`) | typed, unit-tested orchestration for `bin/`; nothing of it ships ([decision 008](../decisions/008-dev-scripts-in-bun.md)) |
| release link | `--gc-sections`, with every dependency compiled one section per function (`ci/triplets/`) | drops the parts of OpenSSL and SQLite lol never calls: 0.78 MiB on x86_64; same code otherwise |

## Modules
```
src/main.cpp              argv → cli::Command → run
src/lol/cli.*             argument parsing
src/lol/net/              https client, SSE parser, redirects, proxy
src/lol/provider/         anthropic, openai-chat, openai-responses dialects → one Message/ToolCall model; quirks table
src/lol/config/           ~/.lol/config.toml (providers only), env providers, fuzzy model refs, key scrubbing
src/lol/store/            lol.db: sessions, usage, kv, heavy slots, run queue; migrations
src/lol/agent/            loop, judge, compaction, subagents (task), the PR ledger, context assembly
src/lol/prompt/           the prompt library: embedded prompts/ and skills/, rendered with their variables
src/lol/tools/            executor.hpp (Local only; the seam for a parked remote mode: [17](17-client-server.md)), bash, read, edit, write, grep, glob, todo, web, skill, pr/pr_write (forge/), batch (its definition; agent/batch opens it), the MCP client and its one-tool gateway
src/lol/guards/           hygiene guards (09)
src/lol/ui/               repl (isocline), status line, agent panel, markdown renderer
src/lol/app/              the wiring: session, REPL desk, -p/--json runs, observers, model hub, startup, worktrees, subcommands
src/lol/update/           lol update
src/lol/simd/             byte-scanning kernels (Highway): find byte/either/non-text/literal, multi-literal prefilter
src/lol/proc/             how app and config start a program (git, gh, a key command): its own process group, known to a watcher before it runs
prompts/ skills/          embedded at build time (cmake → generated .cpp of string_views)
```
Dependency rule (checked by `bun scripts/deps.ts` in `bin/check`, the table in `scripts/lib/deps.ts`): `app` → {`ui`, `agent`, `cli`, `update`} → `agent` → `tools`/`guards`/`provider`/`prompt` → `net`/`store`/`config` → `simd`, `proc` (leaves: any module may use them, they use none). `ui` and `cli` sit on the leaves only; `guards` sit in the tools tier and reach `tools` only through `tools/fs.hpp` and `tools/walk.hpp`; `store` may use `config`, `update` may use `net`. Nothing below `app` knows about the UI. Every module testable without a network (SSE fixtures replayed through a local Beast server on `127.0.0.1:0`).

## Concurrency
Boost.Asio C++20 coroutines on a small pool (the cores, 2 to 4). One strand per agent; subagents = parallel coroutines (`experimental::parallel_group`), not threads. Ctrl-C/Esc → one `cancellation_signal` per turn propagates into HTTP reads and child processes. Blocking work (SQLite, git, hashing, walks, regex over big trees) on a separate pool sized to the machine (the cores, 3 to 8); parallel scans on it are bounded by the cores and the heavy slots. The line editor owns the main thread.

## Memory and speed: the rules
| Rule | How |
|---|---|
| **Arena per turn** | `std::pmr::monotonic_buffer_resource` (+ Boost.JSON `monotonic_resource`) per model turn: SSE chunks, parsed deltas, tool-call JSON all bump-allocate and free in one shot when the turn ends |
| **RAII everything** | child process (kills its group in the dtor), fd/pipe, temp file, SQLite `Transaction` (rollback unless committed), worktree lease, heavy slot (released on scope exit and on PID death), terminal raw mode, cancellation registration. No `close()`/`free()` in business code |
| **Zero-copy streaming** | SSE parsed in place over the receive buffer with `string_view`; text deltas written straight to the terminal; only the assembled message is copied, once, into the session row |
| **Bounded buffers** | tool output capped (`tools/output.hpp`: head 8 KiB, tail 50 KiB or 2,000 lines); full output streamed to `tmp/lol/` on disk, never held in RAM. A step's results share a cap of a tenth of the window (60 KB to 1 MiB), each result 5/6 of it; a cut always names the next call |
| **mmap reads** | `read` maps files over 1 MiB, paged by a cached line index; never a whole-file `std::string` |
| **No third-party source in git** | vcpkg downloads everything, pinned by baseline or SHA512; only port recipes (`vcpkg-ports/`) are tracked |
| **No exceptions on hot paths** | `std::expected<T, Error>` for every fallible operation; exceptions only at the boundary (config parse, startup) |
| **Static, stripped, LTO** | release: `-O2 -flto`, `--gc-sections`, stripped; binary < 18 MiB (`bench/budgets.json`) |
| **Budgets, measured** | idle REPL RSS < 25 MB; RSS with 6 subagents streaming < 80 MB; `lol -v` < 5 ms; first token overhead (lol's own) < 10 ms, **not met** ([00 § Limits](00-thesis.md#limits)). `bench/run.sh` grades the musl binary that ships (the glibc build's size is reported, not graded), by hand on a quiet box; `release.yml`'s `bench` job grades the budgets on the musl binary before signing; CI checks the SIMD kernels, for a clear regression |

**First token**, two numbers, both from launch to the first text event of `lol -p --json`, against a provider that answers at once, with the model lists cached as on every start but the first:
- `first_token_ms`, lol's own overhead: no program on `PATH`, so there is none to wait for. Budget 10 ms. Missed: medians of 33 ms and up, the fastest run 27 ms, on a busy 8-core box.
  - Without git it is easier than what a user gets in a repo, and than what this metric measured before #52: do not compare it with older numbers.
- `first_token_repo_ms`, what a user waits: the same with git on `PATH`. Reported without a budget, so a regression in it fails nothing, until a quiet box gives a number to set one from. On the busy box its median was usually 10 to 30 ms higher, although the git calls run beside lol's own start.

A syscall trace of lol's own part shows no single large wait: the process and its threads, opening `lol.db` and writing the session row (two fsyncs), TLS setup, then the request.

## Allocator
musl's malloc, no replacement. mimalloc 3.6 was the plan because musl's is known to be slow under string/JSON churn; measured on the static x86_64 binary (`bench/`, busy 8-core box), it bought no speed and broke the memory budgets:

| | budget | musl | mimalloc, THP on | mimalloc, THP off |
|---|---|---|---|---|
| startup | 5 ms | 2.7 | 5.3–6.4 | 4.2–4.9 |
| idle RSS | 25 MiB | 22.8 | 43–45 | 27 |
| 6 subagents streaming | 80 MiB | 66 | 99–100 | 72–73 |
| first token | 10 ms | 48–80 | 47–67 | 53–56 |

Both mimalloc columns return freed memory at once; its defaults use more. THP off is also inherited by every program lol starts. The churn that made musl look slow was one parse of the models.dev catalog per start, since cached away. **Not measured**: long sessions under heavy multi-threaded load. Reopen only with a benchmark that shows a problem there.

## C++23 used
`std::expected`, `std::print`, `ranges::to`, deducing `this`, `std::span`, designated initializers, `[[nodiscard]]` everywhere. `std::flat_map` needs GCC 15: use `boost::container::flat_map` until the floor moves. Minimum: GCC 14, Clang 19 (with libstdc++). When macOS returns, re-check libc++ gaps (research § 5).

## Dev experience
Every script exits 0 on pass, 75 when a precondition is missing (a tool, vcpkg, a C++23 compiler, bun: it refused to grade), anything else when red; the scoped `bin/check <paths>` exits 79 when it passed (CI grades the rest). Every script has `-h`. The logic lives in `scripts/<command>.ts` and `scripts/lib/` (Bun TypeScript, [decision 008](../decisions/008-dev-scripts-in-bun.md)); `bin/<command>` is a thin entry point. Output is terse: one summary line with each step's time and the ccache hit rate, the error lines on failure, full logs under `tmp/lol/<script>/` (`LOL_VERBOSE=1` streams them). Builds keep going past a failing file (`ninja -k 0`) and end with a deduped list of every failed file and diagnostic. Heavy steps (builds, test suites) queue through `heavy` by themselves on a shared box.

| Command | Does |
|---|---|
| `bin/setup` | checks cmake ≥ 3.28, ninja, GCC 14+/Clang 19+, bun; bootstraps vcpkg into `${VCPKG_ROOT:-~/.cache/lol-vcpkg}` at the manifest's baseline (a full clone, 3 tries of 300 s each); `bun install`; a missing clang-format/clang-tidy 19 is a note (`bin/check` refuses without them) |
| `bin/doctor [--prune]` | toolchain, vcpkg and its caches, ccache, build dirs left stale by a reboot or upgrade, stray build dirs, stale git locks, `.claude/worktrees` whose PR merged or branch is gone (`--prune` removes the clean ones, keeps a branch whose commits are nowhere else), disk |
| `bin/dev [args]` | debug build + run: `bin/dev -v` |
| `bin/test [--changed] [ctest args]` | the inner loop: debug build of only what the run grades, `ctest -LE "slow\|e2e\|fuzz"`; a changed `tests/e2e/*_test.cpp` builds `lol_e2e_tests` and runs that file's cases; a selection matching nothing, or a module label no test carries, is red; `--changed` runs only the modules changed against `origin/main` and those including a changed header (every fast test when a change belongs to no module), and a change no test can see builds nothing; `bin/test -R embed` for one area |
| `bin/check [--only\|--skip <stages>]` | the gate, CI runs exactly it: stages `public-tree`, `format`, `scripts` (bun test, tsc, biome, shellcheck, the dependency rule), `asan` (ASan+UBSan+LSan build with `-Werror`, every test; with `LOL_TEST_SHARDS=<n>` the unit tests run as n Catch2 shards), `tidy`, `tsan` (TSan test binaries, `ctest -L 'concurrency\|e2e'`), `bench` |
| `bin/check <paths>` | the scoped fast gate: public-tree scan, format + clang-tidy on those files (and the files including a touched header), the `scripts` stage for `bin/`/`scripts/`, debug build, the tests of the touched modules (ctest label `<module>`); exit 79; a path neither in the tree nor deleted in git is exit 64; an e2e test file runs its cases |
| `bin/ci <leg>` | one CI leg locally, exactly: compiler, stages and tidy shard read from that leg's line in `ci.yml`, or a script job (`revert-guard`, `fuzz`, `release-bench`, `release-budgets`); `bin/ci --list` marks the legs CI runs for this change and why (`scripts/lib/ci-scope.ts`) |
| `bin/tidy --all\|<files>` | clang-tidy, one process per file in parallel (`LOL_JOBS`, default the cores), over a preset's compile database (`bin/check` passes it the scope) |
| `bin/integrate [branches\|PRs]` | merges the given branches (default: every open same-repo PR) onto `origin/main` in a throwaway worktree, rebuilding after each merge; reports conflicts and the merge that broke the build, runs `bin/test`, cleans up |
| `bin/pr-wait <pr> [--timeout 30m]` | waits on GitHub's event stream (no polling) for a verdict in `pr_status`'s vocabulary (green · pending · failing · infra · threads · unmergeable · stalled); one summary with failed-log excerpts; exit 0 green, 1 other, 2 timeout. A bootstrap helper until lol's forge tools ship |
| `bin/pr-reply <pr> --file f.json` | answers review threads from a JSON file, 10 per GraphQL mutation (aliased `addPullRequestReviewThreadReply`), then resolves the posted ones in one more; backoff on the secondary rate limit. The shape of the forge `pr_reply` tool. A bootstrap helper |
| `bin/pr-resolve <pr> [--list]` | resolves the review threads whose newest comment is your reply, batched the same way; `--list` shows the open ones. A bootstrap helper until lol's forge tools ship |
| `bin/revert-guard [<pr>]` | fails when the PR, merged onto main, deletes lines main added since the branch forked, naming each file:line and the commit; `revert-ok: <reason>` in the PR body overrides. A CI job of its own, part of the required `check` |
| `bin/mem valgrind\|heaptrack [spec]` | memcheck (definite leaks fail) or a heap profile, of the tests or (`--lol`) of lol |
| `bin/soak [--steps N]` | the long soak, by hand: the e2e `[soak]` test (a run of days on a fast clock through outages, cut replies, a usage limit, compactions and a kill -9) with N steps (CI runs 300); asserts every step ran (once, but for the one in flight at the kill), that goal and todo list survive each compaction, that RSS and fds stay flat and `lol.db` small |
| `bin/check-public-tree [--self-test]` | fails on a home path, private host/repo, email, key or token, or third-party source/archives in a tracked file |

Tests: every `tests/*_test.cpp` is one Catch2 binary; each `TEST_CASE` is a ctest entry and its tags are ctest labels: tag every case with its module (`[net]`, `[cli]`) so the scoped gate finds it, plus `[slow]`, `[concurrency]` or `[e2e]` where they apply. Shared doubles live in `tests/support/` (`temp_dir.hpp`; `<module>_fakes.hpp` per module). The scripts are tested by `scripts/**/*.test.ts` (`bun test scripts`: a fake Runner for gh and builds, throwaway git repos, the network sealed). Sanitizer canaries (`tests/canary/`) prove ASan/LSan, UBSan and TSan each report a planted bug, and that `_GLIBCXX_ASSERTIONS` is on in the sanitizer builds. `tests/fuzz/` targets (`LOL_FUZZ=ON`: libFuzzer, Clang) replay their corpus as ctest label `fuzz`.

Build speed (`cmake/speed.cmake`): one ccache for the main checkout and every `.claude/worktrees/*` (`base_dir` + `hash_dir=false`, so a new worktree's first build is mostly hits); mold, else lld; split DWARF in the debug preset. One `vcpkg_installed` tree per dependency set, shared by every checkout (`cmake/vcpkg_installed.cmake`: `~/.cache/lol-vcpkg-installed/<key>`, keyed by `vcpkg.json`, the overlay ports, the manifest features, the triplets and the compiler), so a new worktree unpacks nothing; a branch that changes `vcpkg.json` gets its own tree. Precompiled headers exist (`-DLOL_PCH=ON`, `cmake/pch.cmake`) but are off: measured slower on this tree (see the file). `compile_commands.json` for clangd. Asio/Beast compiled once in `src/boost_impl.cpp`, not in every TU.

## CI (efficient)
- One `ci.yml`, triggers `pull_request`, push to `main`, a nightly run and `workflow_dispatch`. A red or missing nightly opens an issue (`ci/nightly-watch.sh`); the nightly also fuzzes every target for 5 min (`ci/fuzz.sh`). A PR's newer push cancels its older run; runs on `main` never cancel each other.
- Which legs run is decided by `scripts/ci-scope.ts`, the same module `bin/test --changed` uses; it fails closed. Prose, `ci/`, other `.github/` files and non-gate scripts run the `lint` leg only (`--only public-tree,scripts`: the public tree, the scripts, the docs tests, on every PR). A push to main whose tree is the very tree its PR's green run graded (one commit on main's previous tip, the PR's head up to date with it, no other PR on that head) takes that verdict for the build legs: `bin/check` reads the tree, never the commit id, so a second grading of the same tree buys nothing but runner time. The `lint` leg still runs on main: its public-tree scan has the private-word list a fork PR's run is never given.
- Matrix: Ubuntu 24.04, Bun 1.5.0 for the scripts. `lint` (no compiler); GCC 14 runs `bin/check --only asan` (the one stage whose verdict depends on the compiler); Clang 19 runs `bin/check --only format,asan`; `bench` runs `--only bench` and the kernel bench; `LOL_TEST_SHARDS=12`; a `tsan` leg (Clang) runs `bin/check --only tsan`: the `[concurrency]` unit tests and the whole end-to-end suite; four legs run `bin/check --only tidy` with `LOL_TIDY_SHARD=k/4`. clang-tidy's scope: on a push to `main` the merge's change against `HEAD^1`, every file in the nightly run; on a PR the changed `.cpp` files and every `.cpp` including a changed header (all of them when `.clang-tidy`, CMake, the presets or a port changed). The aggregate `check` job is the one required check.
- Caches via `actions/cache`: vcpkg archives (`~/.cache/vcpkg/archives`, keyed by compiler + `vcpkg.json` + overlay ports; vcpkg removed its `x-gha` provider), the vcpkg clone keyed by its baseline (a warm run never fetches git from github.com; tags save no cache, `cache-prune.yml` deletes theirs) and ccache (per leg, per PR, falling back to `main`'s; saved only when the run compiled something, older entries of each lineage pruned by `cache-prune.yml`, a `workflow_run` workflow whose definition always comes from the default branch, so no PR can change what holds the cache-write token). Each leg writes a job summary: stage times, cache hits, test counts. Warm run targets: a PR's long pole ≤ 7 min, main's verdict ≤ 10 min. planned (plan 2026/12/18/101): measured over 10 runs once merged.
- `release.yml` on tags: a `preflight` job grades the tag first (`ci/release-preflight.sh`: version, annotated, on main, green, main's own release build of that commit done and not red, never published); static musl in Alpine on native x86_64 + arm64 runners (a PR builds x86_64 only; ccache kept per arch, a PR's own on top of main's); the bench budgets on the x86_64 binary before signing; Ed25519-signed `SHA256SUMS`; provenance attestation ([11](11-release-and-site.md)). On PRs and main a `budgets` job grades the memory and size budgets of the musl binary (timings reported only).
- Every workflow pins each action to a full commit sha, its release in a comment (`@<sha> # v7.0.1`). A tag can be moved to other code, and `release.yml` signs with what these actions run. `scripts/ci-parity.test.ts` refuses an unpinned `uses:`. Updating one is a new sha and comment, by hand.
- No git hooks: the gate is `bin/check`, run by the agent and by CI.

## Limits
No unity builds (anonymous-namespace helpers collide across test files, and a batch recompiles on any edit in it). include-what-you-use is not run (not packaged here; `misc-include-cleaner` is off). TSan runs only tests labelled `concurrency` or `e2e`, with Clang only, and vcpkg deps are not sanitizer-instrumented. One false alarm that follows from that, inside OpenSSL, is suppressed by function name (`tests/canary/tsan_suppressions.cpp`).
