# 01 — spec first

Depends on: none. Owns `docs/idea/**`, `docs/README.md`, and `markers.yml` (new; later slices delete only their own entries).

## Drift: spec follows code
- `01-cli.md:11`: with one candidate, `-r` opens it directly; `-p -r` with several exits 2 and lists them (code: `app/session.cpp:830-847`).
- `01-cli.md:20,99`: the `-h` table gains the flags it lacks:
  - `--max-cost`, `--max-turns`, `--width`
  - `update --pre`
  - the long forms
  - `--`
- `01-cli.md:43`: Ctrl-C behaviour: it interrupts a run when the prompt is empty, clears typed text, a second press within 2 s quits, and Ctrl-D on an empty prompt quits (`ui/repl.cpp:345-405`).
- `01-cli.md:46`: one `!` at a time, a 24 h bound, 2 s grace for TERM (`app/repl_desk.cpp:961-971`).
- `01-cli.md:75`: whatever slice 05 decides about the env-var hint.
- `01-cli.md:96`: exit codes. `models` exits 1 when a provider fails, 141 on a closed pipe, and 1 when a write fails (`app/subcommands.cpp:295`, `main.cpp:31`, `app/headless.cpp:39-46`).
- `10-ui.md:121`: `done · 41m`.
- `10-ui.md:116`: the full `--json` event list (refer to 15 § 6).
- `10-ui.md:32`: picks show `accepting in N s` once touched.
- `10-ui.md:23`: the scrollback lines for judge, mail, fuel, provider back, and cut reply (`app/screen_observer.cpp:86-131`).
- `10-ui.md:26`: failed rows stay until the next run.
- Queued rows (`ui/panel.cpp:245-258`).
- The banner (`app/repl.cpp:50-52`).
- `18-fleet.md:10-11`: the bell rings on stopped and asking too; the `✗` title and the idle title.
- `03-agent-loop.md:9` vs `:66`: tool calls run from the complete reply. Add the "Continue" retry on `max_tokens` (`agent/loop.cpp:810-825`).
- `03-agent-loop.md:42`: whatever `/autocompact off` does once slice 02 is in.
- `05-subagents.md:16`: whatever naming slice 02 lands.
- `15-contracts.md:34`: the cache key, after slice 02.
- `15-contracts.md:230`: the compaction summary is not a cache hit. Say why.
- `15-contracts.md:154`: the judge sees at most 10 PRs.
- `15-contracts.md:218-220`: an MCP server is given up on after 6 tries, and a call times out at 300 s.
- `15-contracts.md:135`: the budget covers the whole tool block (slice 07 adds the test).
- `02-providers-and-profiles.md:25`: Responses is used on `api.openai.com` only.
- `02-providers-and-profiles.md:6`: auth. The token is sent as Bearer, after slice 03.
- `06-worktrees-and-queues.md:25`: the wait for a heavy slot checks the ledger every 2 s; the model is parked.
- `07-storage.md:29,59`: the real kv keys `update.checked_at` / `update.latest`. Drop `last_session`. The update check is a REPL thread.
- `08-prompts-and-skills.md:4-14`: add `plan.md`. `:20` says no `prompts/models/` files ship yet.
- `12-architecture.md:28-45`: list `app/` and `prompt/`. Layering is `app → {ui, agent}`, and `ui` sits on `simd` only. Place `guards` in the tools tier (overview decision). Allow `store → config` and `update → net`.
- `12-architecture.md:48`: 3 blocking threads.
- `12:56` and `16:12`: the real output caps (`tools/output.hpp:24-26`).
- `12:17`, `16:75,83`: fork/execve and pidfd.
- `16-systems-tricks.md`: delete the dropped tricks (overview decisions). Mark mmap, pre-warm and the parallel walk "planned (plan 2026/12/18/101)". `16:37`: `find_literal` serves grep only.
- `13-roadmap.md`: M1–M6 ✓ with their evidence. M7 is marked "planned (plan 2026/12/18/101)".
- `docs/README.md` § Plans: the 2026/12/14 plan shipped; this plan is added.

## Planned markers
Add a marker for every behaviour that slices 02–17 build, including the scale work of wave C, the dev experience of slice 16 and the v1 promise. Record each one in `markers.yml`, so the creation step and the check cover the same items. Each marker sits on its own line.

## Done when
- `bin/check docs/idea` exits 79 or 0.
- `bun test scripts/lib/guide.test.ts` passes.
- `markers.yml` in this plan's directory is the single checklist: one entry per planned item of slices 02–17 (id, slice, spec `file:line`).
  - `rg -n "planned \(plan 2026/12/18/101\)" docs/idea` finds one marker at each listed location, and none elsewhere.
  - The coordinator checks the list item by item and does not compare counts per file.
  - Each slice deletes its own entries as it flips its markers, so an empty `markers.yml` means wave E's check passes.
