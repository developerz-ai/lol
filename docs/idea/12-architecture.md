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
| format/lint | clang-format **19.1.1**, clang-tidy **22**, actionlint **1.7.12**, zizmor **1.33.1** (`.clang-format`, `.clang-tidy`, `.github/zizmor.yml`), the same locally and in CI | in `bin/check`; another version is refused, never used: each flags what the other passes. The first, third and fourth are single programs, pinned by sha256 in `scripts/lib/pinned-tools.ts` and fetched by `bin/setup` into `~/.cache/lol-tools`; clang-tidy's major is in `scripts/lib/llvm.ts`, and `ci/llvm-apt.sh` adds LLVM's own repository for it |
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
Dependency rule (checked by `bun scripts/deps.ts` in `bin/check`, the table in `scripts/lib/deps.ts`): `app` → {`ui`, `agent`, `cli`, `update`} → `agent` → `tools`/`guards`/`provider`/`prompt` → `net`/`store`/`config` → `simd`, `proc` (leaves: any module may use them, they use none). `ui` sits on the leaves only, `cli` on them and `tools/near.hpp` (the edit distance behind `did you mean`); `guards` sit in the tools tier and reach `tools` only through `tools/fs.hpp` and `tools/walk.hpp`; `store` may use `config`, `update` may use `net`. Nothing below `app` knows about the UI. Every module testable without a network (SSE fixtures replayed through a local Beast server on `127.0.0.1:0`).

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
| **Static, stripped, LTO** | release: `-O2 -flto`, `--gc-sections`, stripped; binary < 18 MiB (`bench/budgets.json`). |
| **Budgets, measured** | idle REPL RSS < 25 MB; RSS with 6 subagents streaming < 80 MB; `lol -v` < 5 ms; first token overhead (lol's own) < 10 ms, **not met** ([00 § Limits](00-thesis.md#limits)). `bench/run.sh` grades the musl binary that ships (the glibc build's size is reported, not graded), by hand on a quiet box; `release.yml`'s `bench` job grades the budgets on the musl binary before signing; CI checks the SIMD kernels, for a clear regression |

**First token**, two numbers, both from launch to the first text event of `lol -p --json`, against a provider that answers at once, with the model lists cached as on every start but the first:
- `first_token_ms`, lol's own overhead: no program on `PATH`, so there is none to wait for. Budget 10 ms. Missed: 12.4 ms for v1.1.0 on `release.yml`'s runner (2026-12-21; 18.0 ms with git), 30 ms and up on a busy 8-core box.
  - Without git it is easier than what a user gets in a repo, and than what this metric measured before #52: do not compare it with older numbers.
- `first_token_repo_ms`, what a user waits: the same with git on `PATH`. Reported without a budget, so a regression in it fails nothing, until a quiet box gives a number to set one from. On the busy box its median was usually 10 to 30 ms higher, although the git calls run beside lol's own start.

No single large wait in lol's own part: the process and its threads, opening `lol.db` and writing the session row (two fsyncs), TLS setup, then the request. Counted on the v1.1.0 musl binary (callgrind and strace, so the box's load does not matter), a one-answer run is 48.0 M instructions, 19 M of them the unwinder's: a walk over all of `.eh_frame` before `main()`, and a sort of it at the first throw.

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
Every script exits 0 on pass, 75 when a precondition is missing (a tool, vcpkg, a C++23 compiler, bun: it refused to grade), anything else when red; the scoped `bin/check <paths>` exits 79 when it passed (CI grades the rest). Every script has `-h`. The logic lives in `scripts/<command>.ts` and `scripts/lib/` (Bun TypeScript, [decision 008](../decisions/008-dev-scripts-in-bun.md)); `bin/<command>` is a thin entry point. Output is terse: one summary line with each step's time and the ccache hit rate, the error lines on failure, full logs under `tmp/lol/<script>/` (`LOL_VERBOSE=1` streams them). Builds keep going past a failing file (`ninja -k 0`) and end with a deduped list of every failed file and diagnostic. On a shared box a run of `bin/test`, `bin/check` or `bin/soak` takes one `heavy` slot by itself, before its first build or test, and keeps it to its end; the summary gives the time in the queue apart ("queued Ns"). `bin/tidy` queues too, at the first file it has to analyse: a run whose files are all in the cache never waits, one that waited looks there again, and where there is no `heavy` a lock beside the cache lets one run at a time through. Who waits says for whom.

| Command | Does |
|---|---|
| `bin/setup` | checks cmake ≥ 3.28, ninja, GCC 14+/Clang 19+, the Bun `package.json` asks for; bootstraps vcpkg into `${VCPKG_ROOT:-~/.cache/lol-vcpkg}` at the manifest's baseline (a full clone, 3 tries of 300 s each); `bun install`; fetches the pinned linters (`scripts/pinned-tools.ts`); a missing clang-tidy 22 is a note (`bin/check` refuses without it) |
| `bin/doctor [--prune]` | toolchain (a Bun too old for the scripts, the linters in CI's versions), a test `TMPDIR` that had to go on a disk, gh's login and what is left of GitHub's hourly quotas, vcpkg and its caches, ccache, build dirs left stale by a reboot or upgrade, stray build dirs, one nobody built in for 2 days (a seat's, `build/<preset>@<name>`, or one configured by hand; one in use is never named as something to delete), one that holds another user's files (build dirs are named with the command that removes them, never removed: something else may lie in one), stale git locks, `.claude/worktrees` whose PR merged or branch is gone (`--prune` removes the clean ones, keeps a branch whose commits are nowhere else, and drops old `~/.cache/lol-tidy` entries), a full ccache that keeps evicting (it prints `ccache -M 20G`; the size is yours to set, never set silently), disk |
| `bin/dev [args]` | debug build + run: `bin/dev -v` |
| `bin/test [--changed] [ctest args]` | the inner loop: debug build of only what the run grades, `ctest -LE "slow\|e2e\|fuzz"`; a changed `tests/e2e/*_test.cpp` builds `lol_e2e_tests` and runs that file's cases; a selection matching nothing, or a module label no test carries, is red; `--changed` runs only the modules changed against `origin/main` and those including a changed header (every fast test when a change belongs to no module), and a change no test can see builds nothing; `bin/test -R embed` for one area. Its `TMPDIR` is on tmpfs (below) |
| `bin/check [--only\|--skip <stages>]` | the gate, CI runs exactly it: stages `public-tree`, `format`, `scripts` (bun test, tsc, biome, shellcheck, the dependency rule, and the workflows: actionlint, zizmor offline), `asan` (ASan+UBSan+LSan build with `-Werror`, every test but the end-to-end ones; with `LOL_TEST_SHARDS=<n>` the unit tests run as up to n Catch2 shards of the `[slow]` cases, started first, then n of the rest, each a slice of one shuffled order that is the same in every run), `e2e` (the end-to-end suite on that same ASan build, chosen by name, `^e2e/`: a few unit cases carry the `[e2e]` tag too and stay in `asan`), `tidy`, `tsan` (TSan test binaries, `ctest -L 'concurrency\|e2e'`, without the long `[soak]` case), `bench` (its self-test, and the eval harness's unit tests in slices side by side) |
| `bin/check <paths>` | the scoped fast gate: public-tree scan, format + clang-tidy on those files (and the files including a touched header), the `scripts` stage for `bin/`, `scripts/`, `ci/`, `action.yml` and `.github/`, debug build, a second GCC over the touched files (below), the tests of the touched modules (ctest label `<module>`); exit 79; a path neither in the tree nor deleted in git is exit 64; an e2e test file runs its cases |
| `bin/ci <leg>` | one CI leg locally, exactly: compiler, stages and tidy shard read from that leg's line in `ci.yml`, or a job of its own (`lint`, `revert-guard`, `fuzz`, `release-bench`, `release-budgets`); `bin/ci --list` marks the legs CI runs for this change and why (`scripts/lib/ci-scope.ts`) |
| `bin/tidy --all\|<files>` | clang-tidy, one process per file in parallel (`LOL_JOBS`, default the cores), over a preset's compile database (`bin/check` passes it the scope, and its turn in the queue); a file whose inputs were clean before is not checked again (§ clang-tidy cache), and the summary says how many: "N cached, M tidied" |
| `bin/integrate [branches\|PRs]` | merges the given branches (default: every open same-repo PR) onto `origin/main` in a throwaway worktree, rebuilding after each merge; reports conflicts and the merge that broke the build, runs `bin/test`, cleans up |
| `bin/pr-wait <pr> [--timeout 30m]` | waits on GitHub's event stream (no polling) for a verdict in `pr_status`'s vocabulary (green · pending · failing · infra · threads · unmergeable · stalled); one read an event; one summary, and `bin/ci-failures` for the causes; exit 0 green, 1 other, 2 timeout. When GitHub's hourly quota is used up (5,000 requests, shared by every agent under one login) it says when it refills and waits, as every script that asks about a PR does (`scripts/lib/quota.ts`): a refused call is never a verdict. A bootstrap helper until lol's forge tools ship |
| `bin/pr-reply <pr> --file f.json` | answers review threads from a JSON file, 10 per GraphQL mutation (aliased `addPullRequestReviewThreadReply`), then resolves the posted ones in one more; backoff on the secondary rate limit. The shape of the forge `pr_reply` tool. A bootstrap helper |
| `bin/pr-resolve <pr> [--list]` | resolves the review threads whose newest comment is your reply, batched the same way; `--list` shows the open ones. A bootstrap helper until lol's forge tools ship |
| `bin/revert-guard [<pr>]` | fails when the PR, merged onto main, deletes lines main added since the branch forked, naming each file:line and the commit; a line `revert-ok: <reason>` in the message of one of the branch's own commits overrides. It reads commits alone, never GitHub: a re-run gets the same verdict, a push may change it. A CI job of its own, part of the required `check` |
| `bin/mem valgrind\|heaptrack [spec]` | memcheck (definite leaks fail) or a heap profile, of the tests or (`--lol`) of lol |
| `bin/soak [--steps N]` | the long soak, by hand: the e2e `[soak]` test (a run of days on a fast clock through outages, cut replies, a usage limit, compactions and a kill -9) with N steps (default 3000, at least 300; the gate's `e2e` stage runs 90, enough for every rule of the run to fire), then the `[scale]` case at full size, three PRs of 100,000 lines (the gate: 20,000 each); the soak asserts every step ran (once, but for the one in flight at the kill), that goal and todo list survive each compaction, that RSS and fds stay flat and `lol.db` small |
| `bin/fuzz-guards [--commands N] [--seed S]` | by hand, after a change to `src/lol/guards/`: random `rm`, `find`, `xargs`, loops and git reverts, shown to the guard and then run for real, each in a fresh checkout in a container without network; a file of the user's that is gone after a command the guard let through is a loss, and red |
| `bin/check-public-tree [--self-test]` | fails on a home path, private host/repo, email, key or token, or third-party source/archives in a tracked file |

**GCC's verdict before the push.** CI builds with GCC 14; a laptop has 13, 15, 16 or only Clang, and a newer GCC accepts what 14 refuses: a header that used to come in through another, a temporary that ends before the loop over it does. So `bin/check <paths>` has the touched `.cpp` files, and each touched header alone, read once more by the installed GCC nearest to CI's (14, else 13, 15, 16): `-fsyntax-only -Werror` on the build's own flags (`scripts/gcc-syntax.ts`), seconds for a few files. GCC 13 has no `<print>`; a stub declares it. When the build was by GCC 14 there is nothing to add, and when there is no other GCC the summary says so. What the optimizer finds (`-Wmaybe-uninitialized`, `-Wnull-dereference` after inlining) is left to CI's `gcc-14` leg: it differs between majors and flags (at plain `-O2` GCC 13 warns in `session.cpp`, under the sanitizers it does not) and costs up to eight times as long.

Tests: every `tests/*_test.cpp` is one Catch2 binary; each `TEST_CASE` is a ctest entry (each file in `tests/e2e/fixtures/replays/` too: `e2e/e2e: replay <name>`) and its tags are ctest labels: tag every case with its module (`[net]`, `[cli]`) so the scoped gate finds it, plus `[slow]`, `[concurrency]` or `[e2e]` where they apply. Shared doubles live in `tests/support/` (`temp_dir.hpp`; `<module>_fakes.hpp` per module). The scripts are tested by `scripts/**/*.test.ts` (`bun test scripts`: a fake Runner for gh and builds, throwaway git repos, the network sealed). Sanitizer canaries (`tests/canary/`) prove ASan/LSan, UBSan and TSan each report a planted bug, and that `_GLIBCXX_ASSERTIONS` is on in the sanitizer builds. `tests/fuzz/` targets (`LOL_FUZZ=ON`: libFuzzer, Clang) replay their corpus as ctest label `fuzz`.

**A test run's `TMPDIR` is on tmpfs**: `bin/test`, `bin/check` and so CI give each run a directory of its own in `/dev/shm/lol-runs-<uid>/` (this user's alone, 0700, or it is refused), and remove it when the run ends, red or green. What a killed run left there the next one removes, once no process of it holds its lock file; nothing outside that directory is ever swept. The tests create and fsync thousands of files; on a disk that is most of their time, and one case's `syncfs` waits for every other case's dirty pages. `/dev/shm` is used only when a probe can write there, execute what it wrote (the fake `gh` and `git` scripts run from `TMPDIR`) and finds enough free space; otherwise the run's directory is in a `lol-runs-<uid>/` of the system temp dir, and the summary line says which. Never under `tmp/lol/`: that is inside this checkout's git work tree, so a test of "not a repo" would find lol's own `.git`. No durability test loses by it: they kill a process, never the machine.

**Several agents in one checkout: `LOL_SEAT=<name>`.** `bin/test`, `bin/check`, `bin/dev` and `bin/mem` then use `build/<preset>@<name>` instead of `build/<preset>` (they export `LOL_BUILD_SUFFIX=@<name>`, which `CMakePresets.json` puts in every preset's `binaryDir`, so configure, build and ctest agree), and log under `tmp/lol/test@<name>/` and `tmp/lol/check@<name>/`. ccache makes a seat's first build mostly hits. Unset (one agent, CI) nothing changes. Two runs in one build dir never mix: the second waits for the first's lock, which its output names. One exception exits 75: a run already inside a `heavy` slot does not wait for a holder that still has to queue for one, because neither would ever move.

### Build speed
Measured on an 8-core box, GCC 16, unless it says otherwise. The files: `cmake/speed.cmake`, `cmake/vcpkg_installed.cmake`, `CMakeLists.txt`.

| Lever | How | Why |
|---|---|---|
| One ccache | shared by the main checkout, every `.claude/worktrees/*` and every seat dir (`base_dir` + `hash_dir=false`) | a new worktree's first build is mostly hits |
| One `vcpkg_installed` tree per dependency set | `~/.cache/lol-vcpkg-installed/<key>`, keyed by `vcpkg.json`, the overlay ports, the manifest features, the triplets and the compiler | a new worktree unpacks nothing; a branch that changes `vcpkg.json` gets its own tree |
| mold, else lld; split DWARF | `LOL_USE_MOLD`, `LOL_SPLIT_DWARF`, on in the debug preset | the linker no longer copies debug info, so relinking `lol_tests` takes 1.5 s |
| Thin archive | `liblol_core.a` lists its objects instead of holding a copy of each, and has no symbol index when mold or lld links (both ignore it); every build but a release one | a full archive is rewritten whole on every edit, and GNU ar takes seconds to index one: the archive step went from 6.7 to 0.1 s (medians of 3, busy box); one `.cpp` edit → `lol_tests` relinked took 11.3 s before and 5.3 s with the index still made (idle box) |
| Asio/Beast compiled once | `src/boost_impl.cpp` (`BOOST_ASIO_SEPARATE_COMPILATION`) | every other file reads their headers only |
| The kernel bench links only its kernels | `lol_kernels`, an object library that `lol_core` and `lol_bench_kernels` share | the bench needs a release LTO build of about 25 files, not of all 200 of `lol_core`: CI's kernel bench step went from 96 to 43 s |
| The test list is made once | `cmake/same_tests.cmake`: ctest makes it again after every link; now only when the binary lists another case or tag | Catch2's script takes a millisecond a case: 3.5 s of CPU an edit for `lol_tests`, 0.5 s now |
| The compiler is probed once a build dir | `provenCxx` in `scripts/lib/cmake.ts`: a build dir that `bin/` configured names the compiler that passed | the probe (a C++23 file) took 2.3 s of CPU in every `bin/test` |
| Long test cases start first | `cmake/discover_tests.cmake` gives a `[slow]` case a ctest `COST` of 100 and `[soak]` 1000, from the tag alone | a long case that starts last runs alone at the end |
| `.clangd` | tracked, points clangd at `build/debug` | an editor finds the compile database with no setup |

Precompiled headers exist (`-DLOL_PCH=ON`, `cmake/pch.cmake`) but are off: measured slower on this tree (see the file).

### clang-tidy cache
clang-tidy costs about 9 times the compile of the same file (48.9 s against 5.4 s for `src/lol/store/kv.cpp`), spread over 237 checks, so there is no check to drop; what repeats is the clean verdict of a file whose inputs did not change. `bin/tidy` keeps those in `~/.cache/lol-tidy`, one cache for every checkout and seat: that file takes 36 s the first time and 1.5 s after. The key is a hash of everything a verdict depends on, listed in one function (`fingerprint()` in `scripts/lib/tidy-cache.ts`) with a test per input (change it → a miss):
- the preprocessed translation unit, by the clang of clang-tidy's own LLVM, and what that clang chose by itself (the GCC it uses, target, header directories, config file);
- the raw bytes of every file it read, system and third-party headers too: a finding can sit in any of them, and a `NOLINT` is a comment, which preprocessing drops;
- the `.clang-tidy` files that govern those files' directories;
- every compile command the database has for the file, clang-tidy's own flags, and the environment variables that reach it (`CPATH` and the like; the rest are taken out);
- the bytes of clang-tidy and of the LLVM libraries it loads (a distro rebuild changes the checks and not `--version`), and the source of the scripts that judge its output.

The paths of the checkout and the build dir are left out, so worktrees and seats share results, except where they can decide a verdict: the code can read its own path (`__FILE__` in every Catch2 test, a `source_location` in what includes Boost.System: those results stay in their checkout), or a `.clang-tidy` holds a path pattern other than lol's own. Only a clean result is stored, and only a proven one: clang-tidy's own list of headers must be covered by the key, and no file and no `.clang-tidy` may have changed since it was hashed, not even back to the same bytes (one that is made and removed again within the run is not seen); otherwise the file is graded and the run says "clean but not cached" and why. Never a finding, never a run that failed or was cut short: a red file is checked again every time. A hit prints the stored warnings that do not gate. Results unused for 14 days are dropped.

One shape of code to avoid, tests included: a `std::move` deep inside nested braces (`json::object{{"data", {{"repository", {{…, std::move(nodes)}}}}}}`). `bugprone-use-after-move` gets very slow with the depth: four levels cost about a second, three moves eight and ten levels deep cost 166 of the 212 s of `tests/forge_tools_test.cpp` (2.4 s without them). Give the inner object a name and move into that, or copy.

The net under the key: CI's nightly, and a run by hand, restore no stored result. They check every file afresh and save what they find as `main`'s newest, so a clean verdict that was wrongly stored on `main` lives a day at most (a push that was running meanwhile can carry it one day more). An open PR keeps its own results until it merges, and `main` never reads them; but a push to `main` whose tree is the one the PR's green run graded takes that verdict, so a wrong clean from a PR's cache is found by the next nightly, not by the merge. The price is the nightly's tidy legs, 3 to 7 min each. A laptop's `~/.cache/lol-tidy` never reaches CI, whose verdict is the one that merges.

## CI (efficient)
- One `ci.yml`, triggers `pull_request`, push to `main`, a nightly run and `workflow_dispatch`. A red or missing nightly opens an issue (`ci/nightly-watch.sh`); the nightly also fuzzes every target for 5 min (`ci/fuzz.sh`), on four machines with a ccache of its own: on one it took 35 min, 15 of them a build from nothing and 20 four rounds of targets (run 51303078284). A PR's newer push cancels its older run; runs on `main` never cancel each other.
- Which legs run is decided by `scripts/ci-scope.ts`, the same module `bin/test --changed` uses; it fails closed. Prose, `ci/`, other `.github/` files, `action.yml` and non-gate scripts run no leg: the `lint` job grades them (`--only public-tree,format,scripts`: the public tree, clang-format, the scripts, the docs tests, the workflows). It waits for nothing, not for the scope either, and installs no package: its three linters come from a cache by checksum, shellcheck is in the runner's image. A push to main whose tree is the very tree its PR's green run graded (one commit on main's previous tip, the PR's head up to date with it, no other PR on that head) takes that verdict for the build legs: `bin/check` reads the tree, never the commit id, so a second grading of the same tree buys no verdict. The `lint` job still runs on main: its public-tree scan has the private-word list a fork PR's run is never given.
- Matrix: Ubuntu 24.04, Bun 1.5.0 for the scripts, `LOL_TEST_SHARDS=24`. Together the legs run every `bin/check` stage; only `asan`, the one stage whose verdict depends on the compiler (warnings, `-Werror`, UBSan), runs on both:

| Leg | `bin/check --only` | Runs on |
|---|---|---|
| `lint` (a job of its own) | `public-tree,format,scripts` (no compiler, no vcpkg) | every change |
| `clang-19` | `asan,e2e` | a change that can break it |
| `gcc-14` | `asan` | the same |
| `tsan` (Clang) | `tsan`: the `[concurrency]` unit tests and the end-to-end suite | the same |
| `tidy-1` … `tidy-8` | `tidy` with `LOL_TIDY_SHARD=k/8` (fewer for a small change) | the same |
| `bench` | `bench`, then the kernel bench | the same |
| `gcc-14-e2e` | `e2e` (the ASan build of `lol`, `lol_e2e_tests` and the fake MCP server) | the nightly, a run by hand, and a change to the gate itself (`ci.yml` or a script a leg runs); it reads `gcc-14`'s ccache and saves none |

- `format` is in `lint`, not in a leg that compiles: a badly wrapped comment is red in under a minute and stops no test from running.
- **The unit tests' shards are slices of a shuffled order** (Catch2's `--order rand` with a fixed seed, so every run has the same slices). In the order of the files, the cases that remove worktrees fell into two neighbouring shards, 232 and 119 s of a 271 s run whose other 46 were long done (GCC, run 51307700466). A red shard's report ends with the command that runs it again.
- **A case in a shard pays for its own memory only.** ASan keeps up to 256 MB of freed blocks, and `fork()` copies the page tables of them all: a program that starts others got four to five times slower at it once that was full (a loop of 100 spawns, GCC and Clang). `tests/process_setup_test.cpp` empties it after each case. What ASan finds is the same: every case still has the whole 256 MB, as in a process of its own.
- The `action` job runs `action.yml` on a real runner with a fake lol. It is skipped for a fork's PR alone, where the action starts nothing.
- **End-to-end once under ASan per PR.** Its cases are the same on both compilers and GCC's ASan runs them 1.75 times slower (815 s against 464 s, summed), so a PR that does not change the gate itself runs them with Clang (and again under TSan); GCC, the release compiler, runs them every night. The risk taken: a memory bug only GCC's code shows, on a path only an end-to-end case reaches, is found at night and not on the PR.
- clang-tidy's scope: on a push to `main` the merge's change against `HEAD^1`, every file in the nightly run; on a PR the changed `.cpp` files and every `.cpp` including a changed header (all of them when `.clang-tidy`, CMake, the presets or a port changed). One leg per 40 files, at most eight, each with about the same weight of files (`shardOf` in `scripts/lib/scope.ts`: by size, lol's own code four times a test's). Every leg works out the same shares from the tree alone, so no file is left out; a file may be another leg's in the next run, so each restores the results of all of `main`'s legs and all of its own PR's into one `~/.cache/lol-tidy` (§ clang-tidy cache). It saves when it has a new clean result, red leg or green: an all-files run of a PR checks only what changed since `main`'s last one. The nightly and a run by hand restore none and check every file.
- **The tests' own code** is compiled with `-O0` by Clang in the sanitizer builds, and checked by clang-tidy without its path analyzer (`tests/.clang-tidy`). lol's code keeps `-O2`, which GCC's flow warnings need, and the analyzer. A test file then compiles 2.5 times as fast (`guards_test.cpp`: 54 → 21 s) and the tests run no slower. GCC keeps `-O2` for the tests too: at `-O0` they ran 258 s instead of 182, at `-O1` it takes Boost's `use_future` for uninitialized. The analyzer, which walks every branch of every `CHECK`, took 236 s for that file where the other checks take 25. The risk taken: a leak or a bad pointer in a test's own code on a path no run takes. On the paths that run, ASan, UBSan, LSan and TSan see it.
- **main's caches are filled after a merge** (`warm.yml`). A merge that takes its PR's verdict compiles nothing, and GitHub lets no PR read another's cache: the first PR after #145 started from objects of before it, 68 of 503 files were a hit, and its legs took 11 to 28 minutes. So on a push to `main` the legs that have a ccache or clang-tidy results run once more, beside everything else: no release and no PR waits for them.
- **Tools come from a cache.** `ci/apt-tools.sh` keeps the `.deb` files under a key of what is asked for, the scripts that ask and the runner's image, and installs them without asking a mirror (the mirrors once held a leg up for 14 minutes). A first run asks them with a time limit per try, past Azure's after the first failure.
- The aggregate `check` job is the one required check.
- Caches via `actions/cache`: vcpkg archives (`~/.cache/vcpkg/archives`, keyed by compiler + `vcpkg.json` + overlay ports; vcpkg removed its `x-gha` provider), the vcpkg clone keyed by its baseline (a warm run never fetches git from github.com; tags save no cache, `cache-prune.yml` deletes theirs), the clang-tidy results (per tidy leg, a PR's own beside `main`'s; a PR's entries never reach `main`) and ccache (per leg, per PR, falling back to `main`'s; saved only when the run compiled something, older entries of each lineage pruned by `cache-prune.yml`, a `workflow_run` workflow whose definition always comes from the default branch, so no PR can change what holds the cache-write token). Each leg writes a job summary: stage times, cache hits, test counts. Targets: a small code PR green in ≤ 4.5 min wall (median of 3 runs) with each leg's `bin/check` ≤ 3.5 min; the nightly as long as its longest tidy leg, which reads no cache (3–7 min); the tidy legs of a CMake-only PR ≤ 3 min each. What is not proven yet is in [00 § Limits](00-thesis.md#limits).
- **Measured** (run 50924243918, 2026-12-21: one sample, warm caches, a change to the CI files and CMake, so every leg ran and clang-tidy's scope was every file; job times from `gh run view --json jobs`, stage times from each leg's `bin/check: green in …` line). Whole run 231 s.

| Leg | Job | `bin/check` | Of it |
|---|---|---|---|
| `clang-19` | 208 s | 164 s | build 16, unit 54, other 8, end-to-end 81 |
| `gcc-14-e2e` | 180 s | 149 s | build 3, end-to-end 141 |
| `tsan` | 159 s | red | tests 100; one racy end-to-end case |
| `gcc-14` | 156 s | 115 s | build 23, unit 74, other 10 |
| `tidy-1` … `tidy-4` | 81–128 s | 27–81 s | cached and checked: 100 and 1, not known, 95 and 1, 114 and 5 (`tidy-2`'s log lost its last lines; its time is the step's) |
| `bench` | 126 s | 62 s | selftest 38, eval harness 24; then the kernel bench |
| `lint` | 85 s | 34 s | scripts tests 17, format 14 |

Since #148 (one sample each, 2026-12-23): every leg with warm caches, 291 s in all (run 51213369233; the longest: `tidy-8` 270 s, `gcc-14-e2e` 261, `clang-19` 249, `gcc-14` 247). The same PR's first run, from `main`'s objects of before a 47,000-line merge, took 1,695 s (run 51203267962): what `warm.yml` is for. It took 17 minutes for `clang-19` after #148, beside everything else.

- `release.yml` on tags: a `preflight` job grades the tag first (`ci/release-preflight.sh`: version, annotated, on main, green, main's own release build of that commit done and not red, never published); static musl in Alpine on native x86_64 + arm64 runners (a PR builds x86_64 only; ccache kept per arch, a PR's own on top of main's; `ci/build-musl.sh` builds as the checkout's owner, not as the container's root, so nothing it leaves needs `sudo` to delete); the bench budgets on the x86_64 binary before signing; Ed25519-signed `SHA256SUMS`; provenance attestation ([11](11-release-and-site.md)). On PRs and main a `budgets` job grades the memory and size budgets of the musl binary (timings reported only).
- Every workflow pins each action to a full commit sha, its release in a comment (`@<sha> # v7.0.1`). A tag can be moved to other code, and `release.yml` signs with what these actions run. `scripts/ci-parity.test.ts` refuses an unpinned `uses:`. Dependabot moves them once a month, and the Bun packages of `scripts/` with them: one PR each, only to releases that are 14 days old (a security update does not wait). The C++ libraries (`builtin-baseline`) and the linters by checksum move by hand.
- **The workflows are linted like code**: actionlint (syntax, expressions, the shell in `run:`) and zizmor (a stranger's text in a command, a token left in git's config, a trigger that runs foreign code with secrets), in the `scripts` stage, over `.github/` and `action.yml`. Offline, so the verdict is the tree's own. An exception is a comment at its line, `# zizmor: ignore[<rule>] <why>`.
- No git hooks: the gate is `bin/check`, run by the agent and by CI.

## Limits
No unity builds (anonymous-namespace helpers collide across test files, and a batch recompiles on any edit in it). include-what-you-use is not run (not packaged here; `misc-include-cleaner` is off). TSan runs only tests labelled `concurrency` or `e2e`, with Clang only, and vcpkg deps are not sanitizer-instrumented. One false alarm that follows from that, inside OpenSSL, is suppressed by function name (`tests/canary/tsan_suppressions.cpp`).
