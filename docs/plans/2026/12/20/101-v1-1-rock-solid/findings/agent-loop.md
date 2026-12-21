# Findings: agent loop, judge, compaction

## What the user says counts (the biggest one)
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| AL3 P1 | `run.cpp:332,355,371`, `run.hpp:24` | The goal is fixed at the start; a line typed mid-run ("no PR, just commit", "when ready, merge") never reaches the judge → `Goal::add_user_line()`, fed when mail from the user is collected (`said_before` is also taken once, at `run.cpp:332`: take it per round); rendered in `Pins` and in the judge's goal block as "The user added while it ran; these win over the goal". One rule in `prompts/judge.md` (seat prompts) | the judge's prompt holds the line; a cancelled part is no gap |
| AL4 P1 | `loop.cpp:1068-1071`, `compact.cpp:320,433` | That line rides on a tool result, and elision deletes it → a text part of its own, never elided (first check that each dialect sends a text part in a tool turn: `openai_chat.cpp:129`, `openai_responses.cpp:59`; else elision keeps what follows the result's own text); the pin above survives compaction | "never touch db/migrations" is there after elision and after a summary |
| AL11 P2 | `session.cpp:2157-2170,2262-2266` (seat ui edits) | Answers to `ask` are pinned only at a hand-over → `Pins::decisions` | fallback pin without a summary has them |
| CO2 P2 | `loop.cpp:1021` after `run_calls` | Main hears nothing while foreground `task` calls run (true of any long call; Esc still works) → no move in mid-flight: the hive row (two or more `task` calls run in the background) covers it. With seat hive | line typed during two slow tasks is answered before either ends |

## Long runs
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| AL1 P1 | `loop.cpp:381-383`, `compact.cpp:276-294,326,437` | After an elision the estimate forgets the provider's count (18k for a real 80k): the summary never fires and the run lives on refused requests, or dies → smallest: the two elide functions (`compact.cpp:326,437`) take the saved bytes/4 off the last reading instead of zeroing it; a rebuild still zeroes. Bites when what grows cannot be elided (call arguments, text): with results only, elision alone held 120 steps on a 64k window (e2e) | counting model with 3 KB `write` calls: ≥ 1 summary, 0 refused |
| AL8 P2 | `loop.cpp:908-915`, `compact.hpp:149` | A small window with a big prompt dies after its first compaction → subtract the offset from the verbatim keep; a second overflow retries with the last exchange only | 32k window ends `end_turn` |
| AL13 P2 | `loop.cpp:387`, `compact.cpp:470-482` | A due compaction can drop results the model never saw → keep ≥ the last exchange, capped | 85 KB result survives |
| AL5 P1 | `run.cpp:437`, `judge.cpp:392` | A judge that omits `progress` keeps a flailing run going for ever (e2e: 30 rounds, no rung; needs a judge that leaves the field out or always says true) → a missing `progress` counts only when the gaps changed; the third round with the same gaps climbs | Deferred within 8 rounds |
| AL12 P2 | `loop.cpp:519-531` | The doom-loop guard refuses for ever and the turn never ends → 8 refused steps in a row end it, and the ladder takes over | ≤ 16 requests |
| DZ6b P2 | `loop.cpp` `guard`, `record_call` | Polling with a moving argument, or rotating reads, is not seen → calls that changed nothing and whose result was already seen since the last edit: one reminder at N, never a kill | rotation of three reads |
| AL6 P1 | `loop.cpp:945`, `events.cpp:57` | A call cut at `max_tokens` is answered "not JSON; you sent {}", then "ran 8 times" (e2e) → "your reply was cut at N tokens inside this call: nothing ran; send it in smaller pieces", not counted as malformed | 3 cut writes |
| DZ9 P3 | `loop.cpp:947-958` | An empty final reply ends the run as done → ask once more, then a provider failure | e2e |

## Proof
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| AL2 P1 | `loop.cpp:577,694`, `judge.cpp:603` | Edit + test in one reply: the test is called stale, finished work goes round again (e2e: the judge's row says stale) → bump the epoch in `run_one` right after the write, and set `counted_at_epoch_` there too, or the next `guard()` clears the edit's own repeat count (`loop.cpp:509-517`) | `cmds[1].epoch == epoch()`; an edit repeated 8 times is still refused |
| AL14 P2 | `loop.cpp:587,692` | `sed -i` or `git checkout` does not age a pass → a file changed by a command bumps the epoch too | pass, rewrite, evidence says stale |
| AL9 P2 | `run.cpp:436` | The watchdog counts waiting → subtract held time | fake clock in a `pr` wait |
| AL10 P2 | `judge.cpp:344-365` | The first verdict object wins → the last; `met` and `not_met` together is `not_met` | draft, then final |
| AL7 P2 | `loop.cpp:961` | A report continued after a cut is only its tail → join the parts | report has its first line |
| PS16 P2 | `judge.cpp:551` | Judge rounds share no prefix → rules, goal, call log first; diff, PRs, final text last | byte prefix of two rounds |
| AL18 P3 | `run.cpp:226-248` | Five judge tries on a 401 or 402 → stop on what only a human cures; cut a huge goal or final text in the middle | 402 → one try |

## Results and parallel calls
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| DZ1 P1 | `loop.cpp:708-770` | Over the step budget a failing command keeps its 2 KB head; the verdict at the end is lost (e2e) → keep smallest-first; a cut `bash` result keeps head and tail (a `read` keeps its head: paging). One shrink function with TS6 | the last line of the failing one is shown |
| DZ3 P2 | `loop.cpp:636-682` | Waves of 8, and calls that wait on the network count against the disk cap → `web`, `pr`, `mcp` skip it through `own_bound` (`app/toolbox.cpp`, seat process). No sliding window: nine disk reads in one reply are rare | nine `web` calls go out together |
| DZ4 P2 | `loop.cpp:584-609,993-1001` | The same unchanged read is paid each time → same call, same result hash, earlier result still whole in history → one line "unchanged: same as your `read x` N steps above"; duplicates in one reply run once. `elide_superseded_reads` must not take the one-liner for the later read, or both copies go | repeat → one line; after an edit → content; after an elision the content is still there once |
| DZ5 P2 | `loop.cpp:660-663` | A failed edit stops the rest of a `batch` but not of a native reply → same rule; contracts § 3 first | batch skip test, native |
| DZ7-8 P3 | `batch.cpp:69-73,192-197` | 11 calls run none; labels do not say which file → run ten, one slot names the cap; `[3 read src/x.cpp]` | both |
| TS1 P1 | `loop.cpp:898`, `read.cpp:413-433` | A picture over 8000 px (a full-page screenshot) ends the run with exit 2 when the model is known to see; `lol -c` goes on without it (e2e) → `read` checks the size in the header and says so instead of sending; a 400 that names an image drops the pictures of the newest tool turn only, with the provider's words, not "this model cannot see images" (false here, and today's unknown-model path drops every picture with it) | e2e: 400 naming an image, run goes on, older pictures stay |
| TS2 P1 | `history.cpp:52` | Pictures are counted ~100× too dear (base64/16): on a 200k window about 2.9 MB of base64 since the last reply is summarised away unseen, so three 1 MB shots in one reply or one of 2.2 MB (1.4 MB on 128k); one per reply is fine (e2e both) → `min(base64/16, 4784)` needs no dimensions | three 1 MB pictures in one reply, no compaction |

Small ones, with their rows' tests: AL15 a goal that starts with a path is a goal (`commands.cpp:174-204`) · AL16 hash `raw_args` (`loop.cpp:187`) · AL17 a truncated `git status` is an incomplete record (`user_work.cpp:170-180`) · PS5 the repo-command footer (wording in seat prompts, `commands.cpp:24,27`) · PS6 whether a user is there (`context.cpp:155-164`): in the turn, not in the system prompt's Environment, which would change in a REPL when a run is woken and lose the cached prefix · local date (`context.cpp:231`) · a PR's `ci=` is of its current head (`pr_ledger.cpp:147-160`) · evidence probes side by side (`judge.cpp:1118-1236`) · ~~`CommandLog` bounded (`judge.cpp:442`)~~ struck: already bounded, records are a ring of 400 with capped excerpts; only `facts_` grows, per request, 8 bytes a call.
