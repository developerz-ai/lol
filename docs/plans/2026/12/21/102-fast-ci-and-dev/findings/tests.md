# Findings: where the tests wait, two flakes, the soak (read-only research, 2026-12-21)

Data sources (no test was run for this): `tmp/lol/plan-fast-ci/raw/ctest.log` (the full debug run that was
in progress, 2674 of 2675 cases timed, + the soak at 56.44 s), the CI job logs beside it
(`raw/run-*.log`, `raw/job-*.log`: gcc-14, clang-19, tsan legs), `tmp/lol/check/last/07-tests.log`,
`build/*/Testing/Temporary/LastTestsFailed.log` (debug, 14:24 today: both flakes failed in the same
run; the failing output was overwritten by a later run, so the failure lines below are derived from
the code, not read from a log).

## 0. Where the wall time goes (debug build, full suite, this box)

| Slice | Cases | Sum of per-case time |
|---|---|---|
| everything | 2674 + soak | 1413 s + 56 s |
| e2e (`lol_e2e_tests` + evals dry run) | 288 | 666 s (median 1.87 s, p90 4.23 s) |
| unit (`lol_tests`, one process per case) | 2386 | 748 s (median 0.07 s, p90 0.42 s, p99 5.1 s) |
| unit cases < 0.1 s | 1417 | 76 s: mostly process start + Catch2 discovery per case |
| cases >= 2 s | 189 | 881 s (62 %) |
| cases >= 5 s | 44 | 450 s (32 %) |

CI legs (gcc-14/clang-19/tsan), `Total Test time (real)`: 100-219 s. The gcc-14 leg ran the soak from
14:10:09 to 14:11:14 (65 s) inside a 218.8 s test step (job-156826722501.log:1498/1627).

The slow cases split into three kinds; only the first is "real waiting" that a fake removes:

1. **Waiting on a timer on purpose** (a timeout, a silence window, a busy timeout, a grace): table § 1.
2. **Real I/O that blocks on the disk**: `/tmp` here is ext4 on /dev/sda1 (not tmpfs), and every
   `TempDir` (tests/support/temp_dir.hpp:19 `temp_directory_path()`, tests/e2e/support/temp_dir.cpp:15
   `$TMPDIR` or `/tmp`) lives there. `write_atomic`'s fallback calls `::sync()` / `::syncfs()`
   (src/lol/tools/fs.cpp:101, :105): "write: a write-only file in a directory that cannot be listed"
   18.4 s and "write: a directory that cannot be listed still takes the file" 13.0 s are nothing but
   a whole-filesystem flush of every other test's dirty pages. The 100k/120k-file walk fixtures
   (19.1 s, 22.5 s) and the 2,000-file codemod (24.2 s) are file creation + removal on that disk.
   Fix: point `TMPDIR` at a tmpfs for ctest (bin/test, bin/check, CI: `/dev/shm` or a `tmpfs`
   mount), and give `sync_dir` its sync function as a parameter so the two write tests assert the
   fallback was *chosen* instead of waiting for it.
3. **CPU-bound big inputs** (not waiting; shrink or keep as [slow]): 200 MB mmap read 14.0 s,
   3×22 MiB edit budget 14.7 s, 8 MiB staged diff 12.2 s, 10 MB judge diff 3.8 s, 300 KB code block
   3.5 s, bench_kernels_summary 23.0 s.

## 1. Inventory: real waits in tests

Per-file counts (grep over tests/*.cpp, tests/e2e/*.cpp; `sh_sleep` = `sleep N` inside a command the
test really runs; guards_test/guards_everyday_test `sleep` strings are parser input, never run, and
are excluded):

| file | sleep_for | sh sleep run | asio timer | poll loop w/ deadline | child procs | git | loopback srv | literal seconds waited (sum) |
|---|---|---|---|---|---|---|---|---|
| tests/tools_bash_test.cpp | 2 | 35 | 0 | 16 | 92 | 11 | 0 | ~12.2 s: silence_ms 5000 (:147) + dots 30×0.1 (:171) + steady 12×0.05 (:196) + 0.4 (:283) + 0.6×3 (:381,:389,:394) + 0.3 (:502) + 0.6 (:524) + 0.2 (:564) + 0.3 (:637) |
| tests/app_command_test.cpp | 12 | 10 | 0 | 12 | 27 | 2 | 0 | ~1.7 s: 200ms×2 (:186,:236), sleep 0.3 (:349), sleep 1 (:486), 1-10 ms polls |
| tests/config_keys_test.cpp | 0 | 3 | 0 | 0 | 3 | 0 | 0 | 6 s: two 3 s deadlines waited out (:152-:160) |
| tests/app_tool_services_test.cpp | 0 | 0 | 0 | 2 | 0 | 0 | 0 | 6 s: `run_until(..., 6000ms)` past the 5 s SQLite busy timeout (:101) |
| tests/app_model_hub_test.cpp | 0 | 0 | 3 | 0 | 0 | 0 | 0 | ~7 s: kListWait 5 s, kPoolWait 2 s (real `cancel_after`, src/lol/app/model_hub.cpp:32,:34,:396,:833) |
| tests/store_db_test.cpp | 0 | 0 | 0 | 0 | 2 | 0 | 0 | ~5 s: busy_timeout waited out (:222-:248), 6.1 s measured |
| tests/app_guard_test.cpp | 5 | 1 | 0 | 16 | 9 | 0 | 0 | 20 ms polls ×5 loops (:65,:88,:242,:293,:328) |
| tests/agent_subagents_test.cpp | 5 | 0 | 10 | 0 | 0 | 1 | 0 | 2-10 ms busy waits (:367,:380,:1000,:1165,:1238); timers 5 ms (:738), 50 ms (:1538), 10 s bound (:1525) |
| tests/tools_process_test.cpp | 3 | 8 | 0 | 0 | 22 | 0 | 0 | 100ms×2 (:229,:246), timeout 200 ms (:350), kill grace + kAfterKill 2 s loops in src/lol/tools/process.cpp:462-:525 |
| tests/app_startup_test.cpp | 6 | 0 | 0 | 5 | 0 | 9 | 1 | 150 ms (:121) + 1-5 ms polls |
| tests/net_client_test.cpp | 4 | 0 | 0 | 0 | 0 | 0 | 18 | 5+20+5+5 ms; Beast servers on 127.0.0.1:0 (allowed by the skill) |
| tests/agent_hive_test.cpp | 1 | 0 | 9 | 0 | 0 | 0 | 0 | 5 ms (:172), timers on the fake executor |
| tests/ui_terminal_test.cpp | 2 | 0 | 0 | 0 | 1 | 0 | 0 | 0.4 s (:289 100 ms, :297 300 ms) |
| tests/ui_repl_test.cpp | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0.4 s (:182) |
| tests/tools_state_test.cpp | 2 | 0 | 0 | 0 | 0 | 0 | 0 | 0.2 s (:383,:406) |
| tests/tools_walk_test.cpp | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0.3 s (:501) — see § 3 |
| tests/store_heavy_test.cpp | 2 | 0 | 0 | 0 | 0 | 0 | 1 | 30 ms + 5 ms loop (:186,:189) |
| tests/mcp_manager_test.cpp | 1 | 0 | 0 | 41 | 0 | 0 | 0 | 20 ms (:608); kRefreshGap 1 s (src/lol/tools/mcp/manager.cpp:45) |
| tests/update_install_sh_test.cpp | 0 | 1 | 0 | 0 | 25 | 0 | 1 | real `sh install.sh` 25×; 14.2 s for the tamper case (:201) |
| tests/update_self_update_test.cpp | 0 | 2 | 0 | 0 | 4 | 0 | 1 | `exec sleep 30` binaries killed, not waited |
| tests/agent_judge_test.cpp | 1 | 0 | 1 | 0 | 0 | 3 | 0 | 50 ms (:133) |
| tests/agent_user_work_test.cpp | 1 | 0 | 0 | 0 | 0 | 1 | 0 | 20 ms "file times are coarser" (:225) |
| tests/app_shell_test.cpp | 0 | 1 | 1 | 0 | 0 | 0 | 0 | sleep 0.5 (:30) |
| tests/tools_look_test.cpp | 0 | 2 | 0 | 0 | 1 | 0 | 22 | sleep 0.4 (:298) |
| tests/app_worktree_test.cpp | 0 | 1 | 0 | 0 | 0 | 26 repos | 0 | real git per case: 25 cases, 0.7-7.3 s each |
| tests/e2e/headless_test.cpp | 2 | 12 | 0 | 1 | 41 | 8 | 8 | sleep 0.5×2 (:120,:1051), bash `sleep 1` (:417), keys `sleep 2` (:1125), up to 600×0.1 loops (:290,:1014), 10/20 ms polls |
| tests/e2e/wiring_test.cpp | 3 | 4 | 0 | 7 | 10 | 6 | 2 | bash sleep 1 (:442), gh sleep 2 (:458), git diff sleep 2 (:853) |
| tests/e2e/session_test.cpp | 3 | 5 | 1 | 0 | 0 | 0 | 1 | 10 ms polls; `exec sleep 60` killed; 10 s timer bound (:129) |
| tests/e2e/repl_test.cpp | 3 | 1 | 0 | 23 | 9 | 0 | 9 | 100ms×2 (:139,:150), 50 ms (:255) |
| tests/e2e/stop_test.cpp | 0 | 0 | 0 | 80 | 23 | 2 | 0 | `stays_quiet` 700 ms ×5 (:39) |
| tests/e2e/paste_test.cpp | 1 | 0 | 0 | 16 | 15 | 0 | 1 | 60ms×5 (:213), stays_quiet 700 ms ×6 (:61), 2 s paste silence (isocline TTY_PASTE_SILENCE_MS) |
| tests/e2e/resume_test.cpp | 2 | 0 | 0 | 9 | 18 | 0 | 7 | 500 ms ×2 (:210,:219) |
| tests/e2e/leftovers_test.cpp | 3 | 0 | 0 | 5 | 2 | 0 | 3 | 100ms×2 (:119,:132), 50 ms loop (:284) |
| tests/e2e/user_work_test.cpp | 3 | 0 | 0 | 3 | 3 | 3 | 1 | 50 ms (:296), 10 ms loop, 100 ms (:420) |
| tests/e2e/model_test.cpp | 1 | 0 | 0 | 12 | 13 | 0 | 8 | 300 ms (:72) |
| tests/e2e/record_test.cpp | 0 | 2 | 0 | 16 | 11 | 2 | 1 | 20 ms hold loop (:43); LOL_TEST_PROBE_S=1 limit waited (:231) |
| tests/e2e/soak_test.cpp | 0 | 0 | 0 | 3 | 3 | 2 | 1 | see § 4 |
| tests/e2e/support/fake_provider.cpp | 1 | — | — | — | — | — | yes | 100 ms per cut reply (:308) |
| tests/e2e/support/repl.cpp | 1 | — | — | 20 ms `within` poll (:44) + 10 ms pump per `press` (:108) | — | — | — | |

Every e2e case spawns the real `lol` (Child, pty or pipes), a `FakeProvider` on loopback and
usually a `FixtureRepo` (git init + add + commit, tests/e2e/support/fixture_repo.cpp:77-:90): that
fixed cost is the 1.87 s median.

### The rows worth acting on (sorted by seconds saved)

| path:line | what waits | s | fake that replaces it | what must stay proven |
|---|---|---|---|---|
| tests/tools_write_test.cpp:221, :206 | `::sync()` / `::syncfs()` in `sync_dir` (src/lol/tools/fs.cpp:101,:105) flushing the whole ext4 | 31.4 | `sync_dir(dir, inside, SyncFs fn)` parameter, a recording fake in tests/support/tools_small_fakes.hpp; plus TMPDIR on tmpfs | a 0300 dir / 0200 file write lands and is reported as success; the fallback path is taken |
| tests/tools_walk_test.cpp:483, :428 | 120k/100k file fixture on disk + 300 ms sleep | 41.5 | `WalkOptions::ahead` (default kWalkAhead, src/lol/tools/walk.hpp:147) so the fixture is ~1-2k files; gate instead of sleep (§ 3) | the bound on entries held ahead of a slow callback; 1 thread == N threads |
| tests/tools_edit_test.cpp:164 | 2,000 files written then edited, each `write_atomic` fsyncs file + dir | 24.2 | TMPDIR on tmpfs (fsync is free there); 200 files prove the same | one call edits every file of a glob, dry run counts |
| tests/e2e/soak_test.cpp:322 | 300 real agent steps through a real lol | 38-65 | § 4 | § 4 |
| tests/e2e/scale_test.cpp:244 | 3×100k lines through real git + compactions | 10-25 | § 4 | § 4 |
| tests/e2e/replay_test.cpp:232 | 11 replays run one after another in one ctest case (`GENERATE`) | 5-16 | none needed: one ctest entry per replay (wall ≈ the slowest one, ~1.5 s) | each replay reaches its recorded end |
| tests/tools_bash_test.cpp:147 | `silence_ms = 5000` waited out on purpose | 5.1 | a fake clock for `Job` silence (src/lol/tools/tasks.cpp:127,:152 read `steady_clock::now()` directly): print pids, then advance the clock | silence kills the command and its grandchildren, no zombie |
| tests/tools_bash_test.cpp:171,:196,:283,:381-:394,:502,:524,:564 | shell `sleep` between outputs | ~7 | same `Job` clock; or keep the 3 that prove process hygiene and move the rest to a scripted fake job | progress dots / steady lines are not silence; ready line returns early; NUL output noted |
| tests/config_keys_test.cpp:152-:160 | two 3 s `shell_runner` deadlines | 6.1 | deadline is already a parameter (`shell_runner({}, 3s)`): use 300 ms and prove "the group is killed" by the pid file, as now | a hung key command times out and its whole group dies |
| tests/app_tool_services_test.cpp:101 | 6 s waiting past SQLite's 5 s busy_timeout | 6-8 | busy timeout as a `Db::open` option (test: 100 ms) | a held write lock is a wait, not a failure |
| tests/store_db_test.cpp:222 | busy_timeout waited out | 6.1 | same option | busy is named, says to wait |
| tests/app_model_hub_test.cpp:327, :230 | `cancel_after(kListWait 5 s / kPoolWait 2 s)` on real steady timers | 9.2 | pass the waits in `ModelHub` deps (it already takes `provider::Clock& clock`, src/lol/app/model_hub.hpp:50) — the timers ignore it | a list that never comes does not fail the turn; slow pool status does not hold the list |
| tests/agent_subagents_test.cpp:1564 | Esc during a spawn: real worktree + timers | 10.1 | the fake executor's timers (agent_fakes.hpp:273,:380) already exist; audit which real waits remain | no ghost holds the name or files |
| tests/tools_bash_test.cpp:587 | 17 `sleep 30` tasks, then their teardown (grace + kAfterKill 2 s polls, src/lol/tools/process.cpp:47,:462-:525) | 8.2 | the cap is a count: a fake job runner at the cap; keep 1 real process for "keeps running" | a foreground command moved to the background at the cap keeps running |
| tests/e2e/paste_test.cpp:207 | 60 ms × 5 + 2 s paste silence + 700 ms quiet | 5.2 | § 3 | § 3 |
| tests/e2e/stop_test.cpp:39, paste_test.cpp:61 | `stays_quiet` = 700 ms of nothing, ×11 | 7.7 | an event the REPL emits when a line was read and nothing was sent (none today); else keep | Esc / a paste does not send |
| tests/e2e/resume_test.cpp:210, :219 | 500 ms "the run winds down" ×2 | 1.0 | wait for the `done` title / idle event (`Repl::done()`) instead | /compact after a resume keeps the history |
| tests/e2e/wiring_test.cpp:458, :853, headless_test.cpp:1125 | fake gh/git/key scripts that `sleep 2` | 6 | keep: they prove lol waits for a slow tool; shrink to 0.5 s where the limit is LOL_TEST_PROBE_S | the gate/verdict is reported however slow git is |
| tests/e2e/support/fake_provider.cpp:308 | 100 ms per cut reply (`reset_after`) | 0.1 × cuts (soak: ~10) | shutdown(SHUT_WR) + wait for the client's read, or SO_LINGER 0 right after send | a reply cut mid-stream is retried |

## 2. Seams that exist, and the time code that bypasses them

Exists and is used by fakes:
- `provider::Clock` (src/lol/provider/seams.hpp:45; `now()`, `sleep_for()`), `SystemClock(speed)`
  (:71); fake in tests/support/provider_fakes.hpp:180-:196. Takers: Router (router.hpp:75, backoff
  router.cpp:236, park :274), Catalog (catalog.hpp:135), ModelHub (model_hub.hpp:50, outage gaps
  model_hub.cpp:633), auto_staff, public_doc. Session builds `SystemClock{test_clock_speed()}`
  (src/lol/app/session.hpp:507).
- `GhRunner` / `ProcessGhRunner` (src/lol/tools/forge/gh.hpp:122,:154): forge tests use a fake.
- Bash windows as services: `svc.bash.fast_fail_window`, `foreground_window` (src/lol/tools/bash.cpp:706,:727), set by tests (tools_bash_test.cpp:590,:599).
- `config::shell_runner(env, deadline)` takes its deadline.
- Env knobs for e2e: `LOL_TEST_CLOCK_SPEED` (pulser.cpp:171), `LOL_TEST_PULSE_S`, `LOL_TEST_STATUS_S`, `LOL_TEST_PROBE_S`, `LOL_TEST_PICKS_S`.

Reads `steady_clock::now()` or sleeps directly (count of `steady_clock::now()` per file), with the
slow tests that depend on it:

| file | now() | what | slow tests held by it |
|---|---|---|---|
| src/lol/tools/process.cpp | 14 | kill grace loops polling kPoll 50 ms, kAfterKill 2 s (:46-:47, :462-:525), kErrDrain 500 ms (:537), deadline checks (:629,:710) | every tools_process/tools_bash/app_command/app_guard kill test (≈40 cases, 30+ s) |
| src/lol/app/session.cpp | 8 | run/wake deadlines, kMcpShutdown 1 s (:67) | every e2e REPL/headless exit (288 cases pay the shutdown) |
| src/lol/tools/tasks.cpp | 6 | silence window (:127,:152), `Job::wait_for` (:298) | silence kills (5.1 s), dots/steady lines (3.4 s, 0.6 s), until/ready (3.4 s) |
| src/lol/app/repl_desk.cpp | 6 | REPL timing | e2e REPL cases |
| src/lol/app/command.cpp | 5 | kLastOutput 200 ms (:31), back-off pause up to 10 ms (:195) | app_command_test (12 sleeps) |
| src/lol/app/model_hub.cpp | (asio cancel_after) | kListWait 5 s, kPoolWait 2 s, real timers although `deps_.clock` is there | hub never-comes 5.05 s, slow pool 4.11 s |
| src/lol/store/db.cpp | 2 | busy_timeout (5 s) | heavy queue lock 8.0 s, busy lol.db 6.1 s, stress 15.9 s |
| src/lol/tools/web/fetch.cpp | 4 | fetch deadlines | web tests (20.9 s label total) |
| src/lol/config/keys.cpp | 3 | key command deadline (injectable already) | keys hang 6.1 s |
| src/lol/ui/terminal.cpp | 3 | kRestOfKey 30 ms, kPasteSilence 2 s (:408-:411), drop_input 100 ms/3 s (:111-:112) | pickers, paste |
| isocline (vcpkg-ports/isocline/paste.patch:128) | — | TTY_PASTE_SILENCE_MS 2000, esc delays 100/300 (src/lol/ui/repl.cpp:265) | paste e2e |
| src/lol/tools/mcp/manager.cpp:45, http.cpp:38 | — | kRefreshGap 1 s, kCancelNotice 2 s | mcp manager 5.9 s, mcp stdio cancel 2.1 s |

Top offenders by slow tests depending on them: process.cpp kill/grace loops > SQLite busy_timeout >
tasks.cpp silence clock > model_hub real cancel_after > session shutdown waits.

## 3. The two flakes

### 3a. walk: "a slow callback does not let the helpers list the whole tree ahead of it" (tests/tools_walk_test.cpp:483)

What it does: pool of 4 (:485), 300 dirs × 400 files = 120,000 files written with `std::ofstream`
(:487-:494), first callback sleeps 300 ms (:501), then `files == 120000` (:505) and
`peak_ahead <= kWalkAhead + 10×401 + 300` = 69,846 (:510).

Timing assumptions, in order of likelihood:
1. **Wall time vs the ctest TIMEOUT 120 s** (CMakeLists.txt:175). The case is 22.45 s on this box
   unloaded (ctest.log:4915) versus 3.7-12.4 s on CI's tsan leg: the time is the fixture, not the
   walk — 120k creates + 120k unlinks in `TempDir`'s destructor on ext4 `/tmp`. The same suite runs
   `::sync()`/`::syncfs()` from the write tests (fs.cpp:101,:105) and 40 kill -9'd SQLite writers
   (store_stress) at the same time; a whole-FS sync while 120k inodes are dirty stalls every create.
   With a second suite on the box (as at 14:24 today, when both flakes failed together in
   build/debug/Testing/Temporary/LastTestsFailed.log) 5× is enough to cross 120 s.
2. **The bound margin is empirical, not derived.** The bound is check-then-act: a helper reads
   `held_` in `too_far_ahead()` (src/lol/tools/walk.cpp:634,:649) and only adds its listing to
   `held_` after the whole directory is read and sorted (walk.cpp:812). So every lister that passed
   the check while `held_ <= kWalkAhead` may land one more directory, and `release()` wakes all of
   them on each crossing (walk.cpp:652-:656). `crew_helpers()` = min(cores, 8) − 1 = 7 on this box
   (src/lol/tools/workers.cpp:8-:11), 7 helper jobs posted to a pool of 4 plus the emitter. The
   margin was raised from 5 to 10 directories after a failure (commit 404587a,
   `4 + 1` → `10`); nothing in the code makes 10 a hard limit, it is "what we saw".
3. **The 300 ms sleep is assumed long enough for the helpers to reach the bound.** On a starved box
   they do not, and the case passes without testing anything (vacuous, not red).

Fix that removes the timing and keeps the proof:
- Make the bound a parameter: `WalkOptions::ahead` (default `kWalkAhead`). The test sets
  `ahead = 2,000` on 40 dirs × 100 files (4k files, < 0.5 s on any disk).
- Replace the sleep by a gate: the first callback blocks on a latch the test releases once the
  helpers are parked: the walk signals from the backpressure wait itself (an optional
  `std::atomic<std::size_t>* parked` in WalkOptions, a parameter, not an interface, incremented by
  a lister as it blocks on the ahead limit), and the callback waits (30 s cap) until `parked`
  equals the helper listers run: the emitter is the thread inside that callback, so it never
  parks and is not counted. A counter that merely stops rising is not proof: a descheduled lister
  stops it too, and the test would release the callback without exercising backpressure.
- Assert the derived bound: `peak <= ahead + (listers) × (max dir entries) + root entries`, with
  listers = helpers actually run + 1 (report it in WalkStats), instead of a magic 10.
- Keep the 120k-file version as the existing `[slow]` "100k-file tree" case only.

### 3b. e2e: "a slow paste, its marks cut, is one paste; one without an end does not hang" (tests/e2e/paste_test.cpp:207)

What it does: writes `"\x1b[20"`, `"0~ab\rc"`, `"d\r"`, `"ef\x1b[2"`, `"01~"` with
`sleep_for(60ms)` between (:210-:213), checks nothing was sent for 700 ms (`stays_quiet`, :61-:64,
:215), presses Enter, expects one message `ab\ncd\nef` (:218). Second half: a paste without an end
mark, which must end by itself after isocline's 2 s silence (vcpkg-ports/isocline/paste.patch:128,
`tty_read_paste` → `tty_fill(tty, TTY_PASTE_SILENCE_MS)`), then Enter.

The timing assumption: the start mark is cut after `ESC [ 2 0`. Until `0~` arrives, isocline is
inside its escape-sequence reader, which waits **300 ms** for each following byte
(`ic_set_tty_esc_delay(100, 300)`, src/lol/ui/repl.cpp:265; the paste end mark, by contrast, is
read in paste mode with the 2 s silence). The test assumes the gap between its two writes stays
under 300 ms, but each `press` is `pump_until(60s, raw_terminal())` → at least one
`wait_for_output(..., 10ms)` (tests/e2e/support/repl.cpp:105-:115) plus the 60 ms sleep: ~70 ms
nominal, unbounded when the test process is descheduled (ASan/TSan, `ctest -j` on a loaded box). Past
300 ms, `ESC[20` is decoded as an unknown key, `0~ab` is typed text and the `\r` in piece 2 is
Enter: a run starts → `stays_quiet(repl, 0)` fails (:215) and the asked text check (:218) fails.
Only the reader's wait counts: if `lol` itself is starved, the bytes are already queued and
`select` returns at once, so it is the **writer's** lateness alone that breaks it.

Fix (no weaker proof):
- Product: give a *started* CSI sequence the same patience as a paste: `ic_set_tty_esc_delay(100,
  2000)`. The comment at repl.cpp:263-:264 already says "only a lone Esc is told by the short
  wait"; a key's bytes come together, so the longer follow-up wait costs nothing in use, and a
  slow ssh line that cuts a paste mark no longer turns a paste into keys. The test's margin becomes
  2000 ms vs ~70 ms.
- Test: drop the `sleep_for(60ms)`; instead write a piece, then wait for a reader-side
  acknowledgment that `lol` consumed every byte of it before writing the next. The lowest layer
  that reads the terminal reports the running count of bytes it has read, whichever reader asked
  (the escape-sequence reader takes `ESC[20`, the paste reader the rest), and the test writes the
  next fragment only once that count covers the whole previous one: a read that returns part of a
  fragment (only `ESC`) releases nothing. The seam is the seat's choice (e.g. a test-only fd the e2e hands
  lol); never the log, which keeps failures and decisions only.
  Not the slave's `FIONREAD`: right after a master write it can still read 0
  before the bytes reach the input queue, so both pieces could go out before lol read either.
- Second half: if the 2 s silence becomes a parameter of the paste reader (it is a `#define`
  today), the unit-level test of `tty_read_paste` can prove "no end does not hang" with a pipe and
  50 ms; keep one e2e for the wiring.

## 4. Soak, scale, replays

### "a run of days survives outages, cuts, limits and a kill" (tests/e2e/soak_test.cpp:322) — 56 s here, 30-65 s in CI

Not dominated by sleeps. Default 300 steps (:58). Time ≈ 300 steps × ~180 ms of real work:
- each step is a real HTTP turn to `FakeProvider` + a real tool: ~200 `bash` steps spawning `/bin/sh`
  with `seq` of 2,001 lines (:229-:234) whose output fills the 50k window, so compactions
  (≥ steps/30 = 10, :389) and the judge are extra turns;
- 17 subagent runs (`step % 17`, :212-:216), 13 background bashes, 27 writes, 20 `pr_write` →
  the fake `gh` shell script (`with_fake_gh`), one real `git worktree add` (:200);
- one SIGKILL at half, a restart with `-c` that resumes from lol.db (:344-:359);
- `follow()` samples /proc every 50 ms (:297) (no added time, only granularity).
Sleeps that do exist: 2 usage limits parked for 1 h of the sped clock = 3600 s / 2000
(`kSpeed`, :43, `LOL_TEST_CLOCK_SPEED`, :337) = 1.8 s each (~3.6 s); ~10 cut replies × 100 ms
(fake_provider.cpp:308) = 1 s; outage backoffs 1/2/4/8 s ÷ 2000 ≈ 0. So ≈ 5 s of the 56 s is
waiting, ≈ 50 s is 300 real steps.

It is tagged `[e2e][slow][soak]`, but `[slow]` only keeps it out of `bin/test`'s FAST selection
(scripts/lib/scope.ts:97); the gate runs it in the debug e2e step and in the tsan leg
(`TSAN_LABELS = 'concurrency|e2e'`, scripts/check.ts:84), so CI pays it twice.

Make it faster without losing coverage:
- `LOL_SOAK_STEPS` default 300 → 90 in the gate (every rule in `Days` still fires: outages every 67
  calls, cuts every 31, a limit at 211 calls — a 90-step run makes ~200+ calls with compactions and
  judges, check the 211 one; or lower the moduli with the step count), the 300-step and the
  thousands-step runs stay in `bin/soak` (scripts/soak.ts). ≈ 56 s → ~17 s.
- Run it in the debug e2e leg only, not under TSan (exclude `soak` from TSAN_LABELS); TSan races are
  better found by the 4-worker soak at :643 (4.2 s).
- Replace the `seq 2000` bash steps by a `bash` that prints from a file the fixture writes once
  (the window still fills; fewer forks), and the 100 ms per cut (fake_provider.cpp:308).
- Order: CI has no ctest cost data, and this box's `CTestCostData.txt` is unusable for names
  with spaces (47,299 of 47,411 lines in build/debug/Testing/Temporary/CTestCostData.txt are
  three-field lines like `cli: 0 0`, the name cut at its first space), so ctest starts tests by
  number: the soak started 4,984th of 5,050 start lines in ctest.log and finished last
  (2675/2675). Give the long cases an explicit `COST` (a `TEST_INCLUDE_FILES` script run after
  `catch_discover_tests`' own, tests/e2e/CMakeLists.txt:20, or a separate `add_test` for the
  `[slow]` e2e cases) so they start first and overlap the short ones.

### "a program of three 100k-line PRs through compactions reaches met" (tests/e2e/scale_test.cpp:244) — 7-25 s

No sleeps. Real `sh codemod.sh` (`seq 1 100000 | sed`, :255-:258), real git add/commit/diff of
300k lines, ≥5 compactions with 24k-token window (:34), the judge reading big diffs, fake gh
merges. CPU + git + disk. Options: keep as `[slow][scale]` but outside the per-PR gate; or
kLinesPerPr 100k → 20k with the window scaled (24k → ~5k) so compactions still happen ≥5 times:
it then proves the same flow (proof survives compactions) at a fifth of the bytes; the 100k version
stays for release.

### "every replay in fixtures/replays reaches its recorded end" (tests/e2e/replay_test.cpp:232) — 5-16 s

11 replays (tests/e2e/fixtures/replays/*.json) run **sequentially** in one ctest case via
`GENERATE` + `DYNAMIC_SECTION` (:235-:236); each is FixtureRepo + one real `lol -p` run (~1 s).
Fix: one ctest entry per replay (e.g. a TEST_CASE per file generated at configure time, or
`add_test(... lol_e2e_tests "e2e: every replay..." -c <name>)` per JSON in tests/e2e/CMakeLists.txt).
Wall drops to the slowest replay (~1.5 s); nothing proven changes.

## 5. Tags and labels

- Labels come from Catch2 tags: `catch_discover_tests(lol_tests DISCOVERY_MODE PRE_TEST
  ADD_TAGS_AS_LABELS PROPERTIES TIMEOUT 120)` (CMakeLists.txt:174-:175) and
  `catch_discover_tests(lol_e2e_tests ... ADD_TAGS_AS_LABELS TEST_PREFIX "e2e/" PROPERTIES TIMEOUT 300)`
  (tests/e2e/CMakeLists.txt:20-:21); `e2e/evals_judge_dry_run` is a plain add_test with
  `LABELS "e2e;slow;evals" TIMEOUT 600` (tests/e2e/CMakeLists.txt:27-:30). Canaries, fuzz corpora,
  bench and the `lol -v` checks are add_tests with their own labels (CMakeLists.txt:177-:258).
- Tag strings counted in tests: `[slow]` 51 in tests/*.cpp + 10 in tests/e2e/*.cpp (61 cases; 12
  of them in update_install_sh_test.cpp, 7 in agent_user_work_test.cpp); `[e2e]` 288 in tests/e2e
  (every case) + 6 in tests/*.cpp; `[concurrency]` 154 + 1; ctest's label summary of the last scoped
  gate: concurrency 147 cases / 137.6 s, e2e 40 / 88.2 s (tmp/lol/check/last/07-tests.log:3793).
- Selection: `bin/test` = `-LE 'slow|e2e|fuzz'` (scripts/lib/scope.ts:97); the scoped gate selects
  `-L ^(modules)$` (scripts/check.ts:394), which *includes* `[slow]` cases of those modules (that is
  why the 22 s walk case ran in 07-tests.log); tsan runs `-L 'concurrency|e2e'` (check.ts:84,:281);
  the asan stage runs everything, optionally as `LOL_TEST_SHARDS` Catch2 shards (check.ts:147-:193).
- Gaps: many cases ≥ 4 s carry no `[slow]` (e.g. the two write cases 13-18 s, codemod 24 s, edit
  budget 14.7 s, mmap 200 MB 14.0 s is tagged, install.sh tamper 14.2 s is not, task Esc 10.1 s,
  replays 12 s, worktree app cases 3-7 s). `[slow]` today means "skip in the inner loop" only;
  nothing gives those cases a separate, parallel, early-started tier.
- One ctest process per unit case: 1,417 cases under 0.1 s cost 76 s of process start alone; the
  shard runner (`LOL_TEST_SHARDS`, scripts/shard-run.ts) exists for asan only — using it in the
  debug and tsan steps too removes most of that.

## 6. Checked by the coordinator (run, 2026-12-21, 8-core box, other agents' builds queued through heavy)

| Claim | Result |
|---|---|
| tmpfs `TMPDIR` cuts the disk-bound cases | **Confirmed.** The ten slowest disk cases, `ctest -j4`: ext4 39.4 s wall / 137 s summed → `/dev/shm` 25.0 s / 88 s. codemod 11.0 → 1.5 s, the two write cases 6.9 / 5.8 → 0.03 s, walk 23.1 / 23.3 → 5.2 / 4.1 s, stress 18.1 → 12.9 s. Whole fast tier `-j8`: 55.5 → 53.8 s wall, 409 → 370 s summed (the long poles left are CPU: bench_kernels_summary, edit budget, task Esc). e2e `-j8`: 87 s disk vs 105 s tmpfs: **no gain** (noise on a shared box): e2e cases are not disk-bound |
| "every e2e exit pays kMcpShutdown 1 s" (§ 2, session.cpp row) | **Struck.** `session.cpp:440-441` races the shutdown against the 1 s timer; with no MCP server `m->shutdown()` returns at once. e2e minimums in CI are 0.04 s (clang ASan) and 0.25 s (gcc ASan): no 1 s floor |
| e2e fixed cost | A median case alone (debug, "a context overflow does not cost the pictures"): 0.95-1.11 s wall, 0.34-0.48 s user, 0.66-1.14 s sys, 17.6k minor faults, 7 `git` and 13 `sh` execs. Sys time dominates: the e2e suite `-j8` took 173 s user + 229 s sys for 87 s wall (58 % of 8 cores). `perf` is not permitted here (paranoid 4): the seat profiles it on CI or with `strace -c` |
| CTestCostData unusable | **Confirmed.** `build/debug/Testing/Temporary/CTestCostData.txt`: 47,815 of 47,817 lines have three fields (`cli: 0 0`), names cut at the first space |
| soak is CPU, not sleeps | **Confirmed.** Alone, debug: 45.6 s wall, 22.7 s user + 14.3 s sys |
| both flakes' tests as described | **Confirmed** at `tests/tools_walk_test.cpp:483-511` (already `[slow]`, still run by the scoped gate, the asan stage and TSan via `[concurrency]`) and `tests/e2e/paste_test.cpp:207-218` with `ic_set_tty_esc_delay(100, 300)` at `src/lol/ui/repl.cpp:265` |
