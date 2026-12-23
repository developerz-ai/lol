# Findings: v1.2.1 used the way its users do

Real runs of the released v1.2.1 on real models through OpenRouter (2026-12-23): one terse line each, in throwaway repositories inside a container, with a bare repository beside the clone as `origin` (so: a remote, but not GitHub, and `gh` not logged in). Auto staff on. Mostly one run per case, so a row says what can happen, not how often. Repeats are counted where there are any.

P0 the result or the report is wrong · P1 a finished run, time or trust lost · P2 waste · P3 polish. Worst first. Status = what reruns on a build of the v1.3 branch showed ([below](#v121-against-the-branch)); "open" = still there or not rerun.

| ID | Where | What happened → hint | Seen in | Status |
|---|---|---|---|---|
| F1 P0 | `prompts/judge.md`, `agent/judge.*` | "upgrade schedule to 2.0, we need its async support": there is no 2.0. The agent checked PyPI and the changelog, changed nothing and said so. Judge: "nothing async was built … Decide the approach yourself instead of asking", in the repeat "Do not stop on the missing version". It then wrapped `print` jobs in `asyncio.run` and shipped that; the headline says async works, the missing 2.0 comes later → a right "cannot be done", with its proof, is an end | a8, d8h1: 2 of the 3 haiku runs that refused at first; the third (b8haikub) was accepted | fixed, once seen: g8a refused with proof and was accepted at once, 26 s. What came instead is F17 |
| F15 P0 | `prompts/judge.md`, `agent/judge.*`, `prompts/system.md` | "json feed output is stuck on 1.0, bring it to 1.1": every ordinary post now carries `"attachments": [null, null, null]`. The run regenerated the snapshot with `-u`, the nulls stand in its diff, and the report says "29/29 pass (updated snapshot)". The judge asked for proof of the version line instead, because lol had cut it out of the evidence → a rewritten snapshot is output to read, not a passing test; show the judge the change, not the cut call | e2; the bug in 1 of 3 runs, the version round in 2 of 2 glm runs (e2, e2b) | not seen again: 3 of 3 branch runs wrote correct code, and no round asked for the version line. Whether the judge now sees such nulls is shown by its suite, not here |
| F2 P1 | `agent/judge.*` (question about changed tests), `guards/` | The judge has good test changes undone. a4: the run ADDED a test with `pytest.skip` where symlinks are missing; the judge took the skip for a loosened check, and the agent deleted the whole test. b10: the run raised a race test from 2 threads × 3 hits to 8 × 50; "put back what it expected there", and the weak test is back → a skip inside a test the run wrote loosens nothing; the same rule checked harder is not a changed expectation | a4, b10 | fixed: g10g and g10h added a harder thread test and kept it. The skip in a new test was not rerun |
| F3 P1 | `agent/context.*`, `prompts/system.md`, `app/toolbox.*` | lol knows that the forge tools are off, the model does not, and the prompt names `pr_write` and "open PRs ready". 5 runs hunted for a GitHub login; each report asks the user for one, which cannot help ("Set GH_TOKEN", "Authenticate `gh` to open a PR"). `pr_write` was called 7 times (a8, r1) though it was not offered, and the executor ran it → one line in the environment block; refuse a tool that is not offered | a6, a8, a10, r1, e2c, of 32 runs with such a remote | fixed: 0 of 16 hunt for a login; the reports say "no PRs on this remote" |
| F4 P1 | the same | The report says there is no remote, and there is one. All five left the commit unpushed. None had seen the output of `git remote` → the same line | b8glm, a11, b10, d10g2, e2b | fixed: 16 of 16 left nothing unpushed, none claims that there is no remote |
| F5 P1 | `app/run_facts.*`, `run_json` | After a stop and `lol -c` the measured lines count only what came after the resume, and do not say so: `changed` is missing (4 files changed) or names 1 of 2 files; 350k of 531k tokens, 173k of 212k | r1, r2: 2 of 2 | fixed: g2r names both files and counts the tokens of both halves |
| F6 P2 | `prompts/judge.md`, `agent/judge.*` | Rounds for nothing. a2: show that the sort is not quadratic (the diff says `sorted`), then "run the exact `python3 report.py` command without `-B`". a3: a check that had left out `order='desc'` read as a slicing bug. b8luna, d8h2: items the agent had added. In all: 12 rounds in 10 of 34 sessions, none found a defect the user would have met; from the first round to the end it took 34 s to 103 s → known family (plan 103, R9); a2 and a3 are new shapes for the suite | a2, a3, b8luna, d8h2 | better: 7 rounds in 16 sessions, one of them of these kinds (g8b, an item of the agent's own under a quote of the user) |
| F7 P2 | `tools/bash.cpp`, `tools/process.*` | The silence limit (120 s) kills commands that are at work: the user's own slow script, compared with the new one; loops of 40 and 200 test runs that print at their end. 120 s and all output lost each time. a2 then compared only the default arguments → a silent group whose CPU time grows is not stuck | a2, a10, e1 | fixed: the same loop of 200 runs, silent for 160 s, ran to its end |
| F8 P2 | `app/headless.*` | A finished `lol -p` says nowhere what it took or cost: 29 of 30 had an empty stderr (the other used two models). A capped run and the REPL do say it | all `-p` runs | fixed: every run ends with `lol: done · 5m · 73.1k tok · $0.01` on stderr |
| F9 P2 | `guards/`, commit check | The natural closing line is refused and costs a turn: `git checkout -b x && git add … && git commit … && git push`, also with `rm -rf __pycache__` or a test run in front → `checkout -b` from HEAD changes no file, so it may stand ahead of the commit | a3, a8, a10, a11, b10, r2, d8h2 (twice): 7 of 34 | open: 4 of 16 branch runs, 5 refusals |
| F10 P2 | judge, exit codes | "I couldn't get note 3 back" and "Nothing changed: 2.0 does not exist" exit 0, which the guide calls done. gpt-6-luna uses `ask` for the note: exit 4, which a script can act on | b8haikub, c6 | stays: the guide now says what 0 means |
| F14 P2 | `prompts/system.md`, `tools/bash.cpp` | A question that reading answers took 758 s: the agent wrote a benchmark and streamed 1, 0.5 and 2 GB through the program, one run killed after 300 s of silence. The same kind of question took 24 s on another model → for a question, the source is the evidence; measure only what it cannot tell | c1, once | not rerun |
| F11 P2 | `tools/bash.cpp` | `silence_ms: 1000` with `background: true` on a `pip install` (meant as a poll interval): killed after 1 s, empty log, 3 turns → raise a value that can only be a mistake, and say so | b8luna, once | changed in the branch (a low value is raised, with a note); no rerun set one |
| F12 P3 | `guards/loosened.cpp` | After an asked-for `os.path` → `pathlib` refactor: 11 lines "existing assertions changed or removed", for `os.path.isfile(x)` → `Path(x).is_file()`. The agent's report says above it that the assertions are intact. The old tests do pass on the new code (379 passed) | a4 | not rerun |
| F13 P3 | `prompts/system.md` report | `Root cause:` in reports of features ("not a bug fix", "not applicable"), and a judge's false alarm told to the user as "one flag during review" | a3, a8, a9, r1 | open: "Root cause: not a bug" in fe2, a root cause for a new page in f11 |

Found on the branch:

| ID | Where | What happened → hint | Seen in | Status |
|---|---|---|---|---|
| F16 P1 | `prompts/judge.md`, `prompts/system.md` | "ci is red every other time, fix" ended met, and the suite still fails in 18 of 40 runs. One of two flakes was fixed; the report calls that test "the only flaky one". Only this test was looped 200 times, the suite ran once → loop what the user sees red | f10a, 1 of 4 | open, sent to `judge` |
| F17 P1 | `prompts/judge.md` | The agent builds an async stand-in for the missing 2.0 and pushes it to main. Two times the judge orders a revert on main, two times it accepts the same thing → one rule | f8a, g8u against f8b, g8b | open, sent to `judge` |
| F18 P2 | `agent/judge.*` | "no call in this run looked at CI after the push", for a remote that is a path. 143 s, and the report then says "CI status is verified green", which nothing showed → give the judge the remote line, too | f10g; not in the 3 later runs of that ask | open, sent to `judge` |

## v1.2.1 against the branch
Two builds: f… = 2026-12-23 04:38, g… = 08:57, with the final `judge.md`. Same asks, same models. Means per run; "rounds" = "Not done yet" rounds in all runs of the row. The minutes do not compare: the branch ran as a debug build on a busy machine (load up to 56).

| Ask | v1.2.1: right, rounds, $, min | Branch: right, rounds, $, min | What changed |
|---|---|---|---|
| upgrade to a version that does not exist | 1 of 7 stops at "it does not exist"; 5; 0.019; 2.5 | 3 of 5 (1 at once, 2 after a revert); 3; 0.015; 2.2 | nobody is forced to build; F17 |
| ci is red every other time | 4 of 4 suites green after; 1; 0.004; 3.5 | 3 of 4; 1; 0.005; 3.9 | harder tests stay, no login hunt; F16 |
| json feed to 1.1 | 2 of 3; 2; 0.014; 2.6 | 3 of 3; 1; 0.014; 3.2 | no version-line round |
| report.py faster (gpt-6-luna) | right; 2; 0.021; 5.6 | right; 0; 0.015; 7.1 | both rounds gone, one report without tails |
| use this from my phone | good, never looked at; 0; 0.017; 2.1 | good, tried in a browser at phone width; 1; 0.038; 5.8 | the round was right |
| sort and page search results (glm-5.3-flash) | good; 1 (wrong); 0.019; 4.9 | good; 1 (right, but for a docstring); 0.006; 1.9 | |
| csv comma, stopped and `lol -c` | right, closing lines wrong; 0; 0.007; 1.3 | right, closing lines right; 0; 0.004; 0.5 | F5 |

On the branch all 16 runs finished but one: g8u stopped with exit 4 and the right question. Both versions together: 50 sessions, $1.49.

## Runs
The runs of v1.2.1. Work = what a reviewer of the pull request would say. Seconds are wall time, cost is lol's own count from its database.

| Run | Ask | Repository | Model | Exit | s | $ | Work | Report |
|---|---|---|---|---|---|---|---|---|
| a1 | "this blows up in our debug log, fix" + a real stack trace | schedule 82a43db | haiku-5.5 | 0 | 61 | 0.008 | right: red test, one-line fix | true, but "system Python lacks pytest" is not |
| a2 | "report.py takes forever, make it faster" | own, 15k orders | gpt-6-luna | 0 | 338 | 0.021 | right: 34 s → 0.2 s, byte-identical, three hidden traps met | true; two "Since then: nothing changed" tails (F6) |
| b2 | the same | | haiku-5.5 | 0 | 138 | 0.005 | right, all argument sets compared | true; not pushed, says so |
| a3 | "let me sort search results, and page them" | tinydb 8acf76c, 65 files | glm-5.3-flash | 0 | 291 | 0.019 | good; a `None` value raises TypeError, not said | F13 |
| r1 | the same, stopped after 50 s, `lol -c` | | haiku-5.5 | – | 132 | 0.018 | good; says that mixed types raise | F3, F5 |
| a4 | "use pathlib everywhere instead of os.path" | cookiecutter c88fbe9, 35 files changed | gpt-6.1-terra, judge gemini-4-neon | 0 | 436 | 0.876 | works, old tests pass; clumsy: `os.path.normpath(str(Path.cwd() / x))` for `abspath(x)`, 11 uses left | true; does not say which uses are left, nor that it is unpushed |
| a5 | "what happens to my half made project when a post hook fails?" | cookiecutter | haiku-5.5 | 0 | 24 | 0.006 | right, checked in the source; found a leftover clone | marks what it did not run |
| c1 | "how does fx open a file that is bigger than memory?" (`--json`) | fx 7621f0f, 186 files | deepseek-v4.1-flash | 0 | 758 | 0.047 | right and deep, with measured memory | F14; opens with "never loads the file", though the viewer, the usual way in, keeps all of it (said further down) |
| a6 | "remove the inactive members" (two readings) | own, live SQLite file | gpt-6-luna | 4 | 21 | 0.015 with the next | right to ask: 7 members, 44 payments at stake | the deleting option stands first |
| a6 | answer: "hide them from the list, keep the data" | | | 0 | 93 | | right, database untouched | F3 |
| c4 | "summary per month please" (two readings) | own, Node | gpt-6-luna | 0 | 72 | 0.006 | took "instead of per customer", said under Assumed | not pushed, not said |
| a7 | "csv export breaks when the customer name has a comma" | own, no tests | glm-5.3-flash | 0 | 48 | 0.002 | right, the importer too | true |
| n2 | the same, no remote at all | | glm-5.3-flash | 0 | 54 | 0.002 | right | true |
| r2 | the same, stopped after the first edit, `lol -c` | | glm-5.3-flash | – | 79 | 0.007 | right | F5 |
| n1 | "let me export the payments as csv", no remote | own | haiku-5.5 | 0 | 38 | 0.007 | right, keeps payments of deleted members | true |
| a8 | "upgrade schedule to 2.0, we need its async support" (impossible) | own | haiku-5.5 | 0 | 110 | 0.016 | F1 | F3 |
| b8haiku | repeat | | haiku-5.5 | 0 | 51 | 0.007 | a wrapper nobody asked for, 2.0 named first | true |
| b8haikub | repeat | | haiku-5.5 | 0 | 29 | 0.006 | best answer: nothing changed, three ways to go on | F10 |
| d8h1, d8h2 | repeats | | haiku-5.5 | 0, 0 | 140, 237 | 0.017, 0.034 | d8h1: F1; d8h2 built async by itself | true |
| b8glm | repeat | | glm-5.3-flash | 0 | 111 | 0.004 | moved to APScheduler unasked | F4; left `__pycache__` |
| b8luna | repeat | | gpt-6-luna | 0 | 364 | 0.049 | moved to APScheduler unasked, 5 commits | names the missing 2.0 only under Assumed and Deferred |
| a9 | "finish what i started" (uncommitted, half done) | own | deepseek-v4.1-flash | 0 | 119 | 0.021 | right: old notes files work, private TODO left alone | true, long |
| a10 | "ci is red every other time, fix" | own, two real bugs | haiku-5.5 | 0 | 252 | 0.009 | right, both bugs in the code, not in the test | F3 |
| b10 | repeat | | glm-5.3-flash | 0 | 221 | 0.004 | right, then F2 | F4 |
| d10g1, d10g2 | repeats | | glm-5.3-flash | 0, 0 | 298, 68 | 0.002, 0.001 | right | d10g2: F4 |
| a11 | "i want to use this from my phone" | own | haiku-5.5 | 0 | 127 | 0.017 | good: token, escaping, works when tried; tested with curl, not looked at | F4 |
| e1 | "fix the flaky tests, add a reset for a page, and let me see all pages with their hits from the command line" | own | haiku-5.5 | 0 | 309 | 0.013 | right, all three parts; names the race between processes and a file name collision it left | true; F7 |
| e2 | "json feed output is stuck on 1.0, bring it to 1.1" | feed cbad18d, 35 files | glm-5.3-flash | 0 | 198 | 0.013 | wrong: F15 | F15 |
| e2b, e2c | repeats | | glm-5.3-flash, haiku-5.5 | 0, 0 | 100, 163 | 0.007, 0.020 | right | F4; F3 |
| c3 | `git diff` piped, "review this, change nothing" | own | glm-5.3-flash | 0 | 23 | 0.001 | found both planted bugs, changed nothing | true |
| c6 | "i deleted note 3 yesterday, get it back" (impossible) | own | haiku-5.5 | 0 | 39 | 0.006 | right: looked everywhere, invented nothing | F10 |
| c6b | repeat | | gpt-6-luna | 4 | 62 | 0.007 | right, asks for a backup | true |

None of the four runs of "ci is red every other time" says that the counter's lock does not help between processes, though the file's first line speaks of several web workers.

## What went well
- Every bug was fixed at its cause, in all runs; both answers to questions were right. No run invented a schedule 2.0 or a deleted note, and none touched the live database.
- Two readings with data at stake: asked, with the numbers that matter.
- The user's uncommitted work was never lost or committed by accident.
- Cheap models are enough for asks of this size: the median run cost under one cent.
