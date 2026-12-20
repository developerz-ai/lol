# Findings: compiler, scripts, CI

Measured 2026-12-20 on `a29bb59`. CI numbers come from run logs. Local numbers come from a busy 12-core box (load 20–50), so compare them with each other only. "est." = computed, not run. CO4 (`bin/test` red on a fresh clone) and CO5 (`bin/setup` and `bin/doctor` on the linters) are in [urgent.md](urgent.md).

## Where it stands
| What | Now | Target in `docs/idea/12` |
|---|---|---|
| PR verdict, last 20 green runs that built | median 7.4 min, p90 12.8, max 18.3 | ≤ 7 |
| main verdict, last 18 green | median 13.5 min, p90 18.9, max 35.6 | ≤ 10 |
| Job medians, last 20 green runs | clang-19 418 s, gcc-14 326 s, tsan 191 s, tidy 49–69 s (453 s when a wide header changes); queue 3 s | |
| Release, tag to verified | 5.9–7.3 min | |
| Caches | 5.6 of 10 GB, 42 entries | |
| First clone to green, one-file rebuild | not measured (a second full build was ruled out) | |

## Gates that can be green without testing
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| CI1 P1 | `scripts/lib/includes.ts:12-16`, `scripts/test.ts:84`, `scripts/check.ts:315` | A change to `src/lol/proc/*.cpp` selects `-L ^(proc)$`. No test has the tag `[proc]` (0 of 1,950) and `--no-tests=ignore` makes that green, in `bin/test --changed` and in `bin/check <paths>` → tag the spawn tests `[proc]`; `--no-tests=error` when labels were chosen | every directory under `src/lol/` has ≥ 1 tagged case |
| CI2 P2 | repo settings; `scripts/doctor.ts` | Merge rules live in `bin/pr-merge` only → back them with GitHub's own (**owner's step**) | `bin/doctor` notes when the two differ |
| CI3 P2 | `scripts/check.ts:264-265` | `bin/check nosuchfile.cpp` prints "scoped gate passed", exit 79 (run). Same for a path typed relative to the wrong directory → exit 64 for a path that neither exists nor is deleted in git | typo → 64; deleted file → 79 |
| CI4 P2 | `scripts/lib/scope.ts:83`, `scripts/test.ts:69`, `scripts/check.ts` `scoped` | A changed `tests/e2e/*_test.cpp` is never compiled or run: `--changed` picks "every fast test", which excludes e2e; `bin/check <that file>` lints it and reports `modules: none` → build `lol_e2e_tests` and run the cases of that file | scope test for an e2e path |
| CI5 P2 | `.github/workflows/ci.yml:35`, `pages.yml` | A PR that touches only `docs/guide/` skips `guide.test.ts` in `ci`; it runs in `pages`, which `check` does not need → run `bun test scripts` in the `public-tree` job (8 s) | parity test: every docs test runs in a job `check` needs |
| CI6 P2 | `CMakeLists.txt:76`, `CMakePresets.json:30-40` | `_GLIBCXX_ASSERTIONS` is on in Debug only, and CI builds no Debug: an empty `optional`, a bad `span` index or `front()` on an empty vector can pass the whole gate → define it when `LOL_SANITIZE` is set | canary: `*std::optional<int>{}` must abort |
| CI7 P2 | `.github/workflows/ci.yml:9` | The nightly full clang-tidy has never run: 0 `schedule` runs in the repo's history. The cron landed on 12-19; its first slot (03:17 UTC, 12-20) had not fired two hours later. Pushes lint only their own change, so nothing lints every file → check it on 12-21; add `workflow_dispatch`; a red or missing nightly must reach someone | a `schedule` run whose four tidy jobs ran to the end and whose log counts every `.cpp` |
| CI8 P3 | `scripts/shard-run.ts`, `scripts/lib/shards.ts:100` | The shards print how many cases ran, but nothing compares that with the count ctest listed → pass `split.unitCases`, red when fewer | fake binary that runs 3 of 4 |
| CI9 P3 | `scripts/pr-wait.ts:96` | A review policy that cannot be found is read as none → red for lol's own repo | 404 without `--repo` → 1 |

## Flaky and slow
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| CI10 P1, issue #127 | `bin/setup:49`, `ci/build-musl.sh:18` | tidy-2 is not a bad shard. Its failure (run 50431882634) is `git show <baseline>:versions/baseline.json`: vcpkg is a `--filter=blob:none` clone, so configure fetches blobs from github.com again, and that timed out after 302 s. tidy-3 lost `bin/setup` the same way (run 50391496919, 300 s). Every leg clones on every run → cache the vcpkg checkout by baseline, or fetch that one commit with `--depth 1` and no filter; 3 tries, 60 s each | configure with github.com blocked passes on a warm cache |
| CI11 P2 | `.github/workflows/ci.yml:114` | `apt-get update` fails on a 403 from a Microsoft apt source lol does not use (2 runs on main) → remove that source first, retry twice | – |
| CI12 P2, QA7 | `tools_bash_test.cpp:312`; `app_command_test.cpp:186,236,483`; `net_client_test.cpp:674,1056,1061`; `mcp_manager_test.cpp:293`; `mcp_stdio_test.cpp:274` | Wall-clock margins on a full 4-core runner. Also seen red: `tools_bash_test.cpp:151` (no pid printed within 2 s) and the e2e "`-m <name>` finds a newly shipped model" under TSan, 5 times (latest 12-18). CI side: never retry silently; on red, rerun the failed case alone and print "passes alone: flaky", still red. The tests: [tests.md](tests.md) | digest shows the line |
| CI13 P2, QA8 | `headless.cpp:197`; `wiring_test.cpp:671,788`; two hanging-git tests; `bench_kernels_summary` | Each leg that runs e2e sits in sleeps: 39, 30, 27, 21, 10, 10 s cases. All 4 slots stay taken (0.96 busy), so a sleep costs a slot. ctest has no history on a runner: an 8 s case starts last, alone → `COST` on the long ones; shorter waits are in [tests.md](tests.md) | – |
| CI14 P2 | `release.yml` `bench` only | Memory budgets are first graded at the tag → run `bench/run.sh --budgets-only` on the musl binary `release.yml` already builds on a PR. Grade `idle_rss_mb`, `stream_rss_mb`, `binary_mb`; report the timings. About 45 s beside the long pole. Room today: 14.3 of 25, 56.2 of 80, 16.3 of 17 MiB | fake over the RSS budget → red |

## Supply chain and caches
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| CI15 P1 | `release.yml` | Release hardening: the release skill's preconditions become a first job that grades the tag before anything is built. GitHub settings to match (**owner's step**) | dry run on a branch tag stops in the first job |
| CI16 P2 | `release.yml:93`, `cache-prune.yml:38-42` | A tag run saves ccache (~620 MB) and bun (~70 MB) under the tag's ref, which nothing else can restore: about 2.7 of the 5.6 GB now. A few more releases and main's caches are evicted → no save on tags; prune every `refs/tags/*` cache, and `vcpkg-*` older than the newest per prefix | jq filter over a fixture list |

## Scripts
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| CI17 P2 | `scripts/pr-wait.ts`, `pr-merge.ts`, `pr-resolve.ts`, `pr-reply.ts`, `integrate.ts` | Without `gh` they exit 1 ("cannot read the review policy: gh: not found"), though `-h` promises 75 for most → one `needGh()` as in `pr-threads.ts:179` | each script, PATH without gh → 75 |
| CI18 P2 | `scripts/lib/cmake.ts`, `scripts/lib/log.ts` | Configure, build and ctest steps have no time limit: a stalled download holds a `heavy` slot for ever → 15 min for configure, 60 for build, printed as "timed out" | fake step that sleeps |
| CI19 P2 | `bench/lib.sh:4`, `scripts/doctor.ts:138` | `bench/run.sh` and `bench/selftest` make `build/bench`; doctor then says FIX `rm -rf build/bench` and exits 1 (run) → allow `bench` and `dist-linux` by name | doctor with `build/bench` → 0 |
| CI20 P3 | `scripts/doctor.ts` `builds` | A build dir from six days earlier with a 7-line `.ninja_log` is "ok" → compare `lol-deps.sha256` with the current set; note the age | stale record → note |
| CI21 P3 | `bench/run.sh` | No `-h` (exit 2), no check for vcpkg: it starts to compile instead of exit 75 → `need_vcpkg` first, 64 for bad usage | – |
| CI22 P3 | `scripts/test.ts:68` | `bin/test --chnged` goes to ctest as an argument, after a full build → refuse an unknown `--long` flag that is close to ours | typo → 64 |
| CI23 P3 | `scripts/lib/log.ts`, `scripts/lib/exit.ts` | Ctrl-C prints "build is red" and then "interrupted" → only "interrupted". Children do die (run) | – |

## Run only what the change can break
Local knows this already (`scripts/lib/scope.ts`): `bin/test --changed` and `bin/check <paths>` on two `.md` files end in under 1 s with nothing built. CI has its own, cruder copy: a regex in `ci.yml`.

| ID | Where | Problem → hint | Test |
|---|---|---|---|
| CI24 P1 | `ci.yml` `changes` | Its docs list lacks `.claude/`, `CLAUDE.md`, `SECURITY.md`: the PR of this plan changed only Markdown and one YAML, and ran all 7 build legs → `changes` asks the module the local scripts use (`scripts/ci-scope.ts` over `scope.ts`), one list for both. `prompts/*.md` and `skills/*.md` are compiled in: they stay code | table: path → legs; a Markdown-only PR builds nothing |
| CI25 P1 | `ci.yml` `build` `if:` | `code` is yes or no: one line in `scripts/` or `site/` builds everything on gcc, clang, TSan and 4 tidy runners → the job says which legs: prose → public-tree and docs tests; `scripts/`, `bin/` → the scripts leg; tests only → no bench; no `.cpp` or `.hpp` touched → no tidy; C++ → all. Unknown path, or the detection failed → all (fails closed, as today) | same table; a path nobody listed → all |
| CI26 P2 | `ci.yml` `build` `if:` | A push to main always runs everything, also after a docs merge and on the tree the PR just passed → same scope on main; a merge whose tree equals the PR's graded merge tree takes that verdict (`bin/pr-merge` already demands an up-to-date head). The nightly runs all | fake run list: equal tree → skipped with the run's link; other tree → all |
| CI27 P2 | `ci.yml` tidy matrix | 4 tidy runners start, each installs LLVM, also when 0 to 5 files need linting → shard count from the size of the scope, 0 to 4 | scope of 0, 5, 200 files |
| CI28 P2 | `scripts/ci.ts`, `bin/check` | Nothing tells a dev which legs CI will run → `bin/ci --list` marks them for the current change, and why | snapshot |

Do not skip modules' tests in CI by label: on a PR the saving is seconds (the build is the cost), and the gate would no longer be the whole gate.

## Speed levers
| Lever | Before → after | Basis |
|---|---|---|
| Move `bench`, `format`, `scripts` and the kernel bench out of clang-19 into a leg of their own | clang-19 418 → ~262 s: bench selftest 34, eval harness 77, format 8, scripts 9, kernel bench 28. gcc-14 (326 s) is then the long pole: PR ~7.4 → ~5.7 min | stage times measured, sum est. |
| 12 Catch2 shards through 4 slots, not 4 fixed ones | shards end at 21, 49, 68, 68 s; even is 52 s: −16 s on clang-19 and gcc-14 | measured, gain est. |
| Split gcc-14's e2e (165 s) into its own leg, or cut its sleeps (CI13) | gcc-14 326 → ~200 s plus one more setup | est. |
| Eval harness tests in 4 processes | 77 → ~25 s. Their CPU is ~46 s; `test_m7` forge cases dominate | est. |
| main takes the PR's verdict when the tree is equal (CI26) | main rebuilds what the PR built: 13.5 min → under 1. **Never** by restoring objects a PR uploaded: an equal tree does not vouch for them, so main builds only from caches main wrote | est. |
| `-O1` in the asan preset | `agent/batch.cpp`: GCC 21.2 → 14.7 s CPU (−31 %); `app/repl.cpp` 29.4 → 21.4 (−27 %); `agent/judge.cpp` 65.2 → 41.9 (−36 %). `batch.cpp` with Clang 17.6 → 15.0 (−15 %). Cold gcc build 1,772 s. Cost: GCC's `-O2` flow warnings, which caught a real one on 12-18: keep `-O2` on one leg | three files, GCC 16 |
| PCH for `debug` (`LOL_PCH`) | 16 files with GCC 16: 129.8 → 110.3 s CPU (−15 %), plus 20 s and 272 MiB for the PCH. Standard headers only, 6 files: 37.1 → 30.6 s (−17 %), 7 s and 125 MiB. `cmake/pch.cmake` measured a loss on a full build: measure a full build again, standard headers only, before turning it on | sample |
| Thin archive for `liblol_core.a`, debug only | archive step 7.6–9.7 → 3.5–4.8 s on each relink; 521 → 47 MB | measured on a copy |
| Drop `.debug_gnu_pubnames` and `pubtypes` (nothing reads them) | 340 of `lol_tests`' 564 MiB. Stripped from the objects: archive 5.4–6.3 s, binary 208 MB. GCC 16 ignores `-gno-pubnames` beside `-gsplit-dwarf`; Clang obeys. `-Wl,--gdb-index`: 279 MB, link 1.5 → 2.3 s | measured on a copy |
| Unity build | – | refused in `docs/idea/12` § Limits; stays so |

**Costliest headers** (24 files, Clang front end, 259 s): `<chrono>` 1.8 s a file, `<filesystem>` 1.8, `<format>` and `<sstream>` 1.2 each. Ours: `tools/builtin.hpp` 6.3, `agent/ports.hpp` 4.6, `tools/tool.hpp` 4.5, `net/https_client.hpp` 3.7, `provider/error.hpp` 3.5. Template instantiation is 99 s of the 259.
**Widest headers** (`.cpp` files rebuilt, of 395): `net/error.hpp` 132, `net/url.hpp` 128, `net/proxy.hpp` 126, `net/https_client.hpp` 123, `provider/message.hpp` 120. `https_client.hpp` is both: a forward declaration or a pimpl there pays most.
**Costliest files** (debug build under load, relative): `agent_subagents_test`, `agent_hive_test`, `app_model_hub_test`, `agent_judge_test`, `net/https_client.cpp`. `agent_staff_test.cpp` held the cold gcc leg's log for 41 s.

## Compiler and linker
| Topic | Finding | Hint |
|---|---|---|
| musl's malloc under threads P2 | Small strings and maps, 100k rounds a thread, static musl against mimalloc 2 in the same container: 1 thread 1.3 / 1.1–1.4 s; 3 threads **7.3–7.4** / 1.5–1.8 s; 8 threads **15.8–16.6** / 2.8 s. A session has up to 4 I/O and 8 blocking threads (`session.cpp:361`, `session.hpp:442`). `docs/idea/12` § Allocator says "not measured" for this case and rejected mimalloc on memory (idle 43–45 of 25 MiB; 27 with THP off) | Synthetic: not yet a lol problem. Time `scale_test` with 6 and 12 workers on the musl binary under `perf`; only if the malloc lock shows, try arenas on the hot path first, then mimalloc with THP off |
| Hardening of v1.0.0 x86_64 | Good, read from the binary: static PIE, full RELRO, BIND_NOW, non-executable stack, stack protector. Alpine's GCC sets `_FORTIFY_SOURCE=2` by default. No CET, which static musl could not use | nothing to do |
| Crashes cannot be read P3 | The shipped binary is stripped, the symbols are thrown away (`ci/build-musl.sh:32`); it has a build id | build with `-g1`, `objcopy --only-keep-debug`, keep the file as a workflow artifact |
| LTO | Full `-flto`; the link is 73 of the 132 s musl build on a warm cache. Not on the long pole | leave it |
| Size | 16.28 of 17 MiB; `docs/idea/12` still says "< 15 MB" | fix the doc; CI14 shows growth on a PR |
| `-fno-omit-frame-pointer` in release | Kept on purpose: `perf` works on the shipped build | leave it |
| ICF, visibility | Not measured | – |
| PGO | Not measured. Start and first token are dominated by processes, TLS and fsync (`docs/idea/12`) | not now |
| Extra Clang 22 warnings on part of `src/` | 15 places: 11 `-Wshadow-uncaptured-local`, 3 `-Wswitch-enum`, 1 unused field (`screen_observer.hpp:63`). None is a bug. `-Wthread-safety` needs annotated mutex types first | remove the field; add no flag |
| GCC against Clang | Only GCC fails on `-Wshadow` for locals, `-Wdangling-reference` and `-Wmaybe-uninitialized` (3 red runs) that a Clang box passes | say so in `bin/check`'s summary when the local compiler is Clang |

## Checked and fine
Actions pinned by sha, with a test · workflow token permissions · PR caches cannot reach main · `changes` fails closed · `check` grades every job it needs · sanitizer canaries · the tidy filter's self-test · revert-guard · Ctrl-C kills the whole process group · scripts from a subdirectory · no network: a clear error at once, exit 1 · `bun test scripts`: 350 pass in 10.5 s.

## Not covered
A full local build before and after any lever · `bin/integrate`, `bin/mem` and `bin/soak` end to end · scripts in a dirty tree and inside a worktree · aarch64 · `site/` beyond its workflow.
