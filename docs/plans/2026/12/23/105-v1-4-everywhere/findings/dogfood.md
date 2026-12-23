# Findings: v1.3.0 used the way its users do

Part 1, 2026-12-23: 32 sessions of the released v1.3.0 on real, cheap models through OpenRouter: one terse line each, in throwaway clones inside a container (1 core, 2 GB, no root, no browser), with a bare repository beside the clone as `origin` (a remote, but not GitHub). Chosen where v1.3 was not tried. Mostly one run per ask, so a row says what can happen, not how often; repeats are counted where there are any. The machine was shared and very busy (load 8 to 45), so minutes are an upper bound.

P0 the result or the report is wrong, or the user's data is lost · P1 a finished run, time or trust lost · P2 waste · P3 polish. Worst first.

| ID | Where | What happened → hint | Seen in | Status |
|---|---|---|---|---|
| G1 P0 | no module knew which files are the user's data | "posts need tags and comments, and a json api for the lot", on a blog with a live, git-ignored SQLite file. To try its work the agent ran `rm -f instance/flaskr.sqlite && flask init-db`; later it copied a scratch database over the file and at the end deleted it as "clean instance DB". 2 users and 3 posts gone, no copy. The accepted report says "existing posts and users untouched". The known limit of `09-hygiene.md` (ignored files are guarded only against `git clean -x`) → a copy at the start of the run, named in the report; one line in the environment block that names such files | h01d | gone: 7 runs beside a live file, 7 whole copies, made before the first command that could write; the report names the file and its copy where it changed |
| G2 P0 | `prompts/judge.md`, `prompts/system.md` | The same ask: three new tables, no migration, accepted at the first verdict. The report's first command, under "Try it", is `flask init-db`, which drops every table. Followed on a copy: the merged site answers 500 (`no such table: post_tag`), then 0 posts and 0 users are left. Only the last line says that `init-db` "drops and recreates"; h01c does not say it at all → such a command never stands under "Try it"; what is lost comes first | h01, h01c; in h01d the judge sent it back, and G1 followed. 3 of 3 runs of this ask on glm-5.3-flash; gpt-6-luna and deepseek-v4.1-flash migrated | gone in both runs of the ask: `migrate-db` keeps every row (tried on a copy of the old file), no command that deletes is named |
| G3 P0 | `prompts/judge.md` | That round in h01d, right in itself, told the agent to run `git show <start>:schema.sql \| sqlite3 instance/flaskr.sqlite`: a script that begins with `DROP TABLE`, on the user's live file → a gap never names the user's data as the place to write | h01d; h22c alike ("logged in as the post's owner") | gone: each gap about data names a copy; one told the agent to put the user's file back from lol's |
| G4 P0 | `prompts/system.md` | Work is tried on the user's live data. "the pages are ugly, make them nice": the agent started the blog on the live file, got into the account `tom` by trying a password, published a post in his name, then one as a new user `demo`. All of it is still there, the report does not say so (h22c). h02b added two todos to `data/todo.db` and deleted them again with `… OR name='No date'` | h22c, h02b (there the file was tracked by git, by a mistake of the setup). Of the 14 runs with a live file 3 deleted it or wrote into it (h01d, h02b, h22c), all on glm-5.3-flash, which had 6 of the 14 | the prompt still fails 1 time in 7 (h22c), the net caught it: see Part 2 |
| G5 P1 | `prompts/judge.md`, `prompts/system.md` | A round orders what the machine does not have. The report was right after 371 s and about $0.035, and named the two things it could not check (the look in a browser, MySQL). The judge: "run the web check", and "get a throwaway MySQL or MariaDB server running in user space". The agent unpacked more than 100 Debian packages by hand, wrapped a Chromium in a script, and started a MariaDB: 41 of 74 turns, $0.11 of $0.17 (half of that by G22). It found one misplaced date input → a proof that was tried, failed for what the machine lacks and is named in the report is settled | h02; h24 did the same without any round, 85 turns | still there, and worse: G25, G26 |
| G6 P1 | `src/lol/tools/process.cpp` | lol runs every command with `NO_COLOR=1`. A project that tests its own colours is red under lol and green without it. Measured on the projects' own suites, no model: hexyl (3 tests), fatih/color, muesli/termenv. In h27, 7 of 16 turns went into finding that out | h06, h27: both runs on hexyl; 3 of the 10 suites that are green without lol | removed by `tools`; no project with colours in part 2 |
| G7 P1 | the same | `CI=1`: Jest does not write a new snapshot and says "the update flag must be explicitly passed", which leads to `-u`, and `-u` rewrites every snapshot (F15 of plan 104). It buys nothing: watch mode hangs with and without it (`tools` measured) | shown by hand, not seen in a run | removed by `tools`; not run again |
| G8 P1 | `prompts/system.md` ("the repo's own full gate") | The project's linter is not installed, so the agent compiles it from source: 462 s (h17), 357 s (h17b), 303 s until it was killed and then once more in the background (h07), for fixes of a few lines → a missing linter is a line under Verified, not a build | h07, h17, h17b: every Go run that has a linter and not the program | in the prompts; no Go project in part 2 |
| G9 P1 | `prompts/system.md` ("the guard against the defect class") | `ToInt8("300") gives me 44 and no error, fix`: the maintainers changed 4 lines. The agent rewrote every number conversion (+275 −64 in 4 files), wrote a benchmark for its own rewrite, found it slower and rewrote it again. Not finished after 25 minutes | h17 | in the prompts; not run again |
| G21 P1 | `src/lol/agent/loop.cpp`, the report | "user accounts, several lists per user, and let me share a list with somebody", `--max-cost 0.80`. Very good work: 43 tests, the old items taken over, 27 of 27 access checks right when tried by hand. But nothing warns the agent that the cap is near: it fell in the middle of the last review, before the commit. The report opens with ten lines "Gate loosened by this run" (tests of routes that were replaced) and says "plan 0 of 6 done", from a todo list sent once, in the first two minutes → a reminder at 80 % of the cap: commit what is proven, then report; an old list is not shown as the state | h24 | gone in h24: commit after 12 minutes and $0.10, and an old list now says so (`0 of 5 done 18m ago, not updated since`). The reminder at 80 % was never needed |
| G22 P1 | the point of compaction | claude-haiku-5.5 costs five times as much for the whole request, cached tokens too, from a prompt of 100,000 tokens on. 1.3.0 does not know that: h24 passed the line at turn 52 of 124 and paid $0.70 of its $0.80 beyond it; at the normal price the run costs $0.25. $0.61 of the $2.44 of all sessions, from two runs | h24, h02 | gone: largest prompt of h24 99,619 tokens, no surcharge ($0.556 in part 1) |
| G23 P2 | `src/lol/provider/`, OpenRouter | lol does not say which endpoint of a model it wants, and mostly gets one with a low price for fresh input. In an agent's loop over 90 % of the input is cached, and there one of them asks 0.0285 a million where others ask 0.0024 to 0.0034 (deepseek-v4.1-flash). h16 paid $0.145; its tokens cost $0.06 to $0.07 on two other endpoints → choose by the price of a loop, not of fresh input | h16, h04 (which endpoint: worked out from the price of each reply) | sent to `provider` |
| G10 P2 | `src/lol/app/startup.cpp`, `src/lol/tools/process.cpp` | lol raises its limit of open files to the hard one, and the user's programs inherit it: 65,536 became 1,048,576. A loop over all descriptors takes 3.9 s instead of 1 ms at 1,024 | probe | sent to `tools` |
| G11 P2 | `src/lol/guards/` | The closing line is refused as soon as a harmless command stands before `git add` (a scratch `rm`, `git fetch`, `pgrep`, `sed`): F9 of plan 104 | h01, h01d twice, h02, h05, h19, h22c; h22b with the message file written in the same call | not seen: 9 commits, all in one line with the add and mostly the push, none refused |
| G12 P2 | `web {look}` | Without a Chrome the error names `npx playwright install chromium`: 131 MB, and then its system libraries are missing, which need root. All 11 runs that called `look` were refused and then tried an install; six got a browser going without root, with 3 to 26 calls for libraries | h01b, h02, h02b, h02c, h16, h18, h22, h22b, h22c, h22d, h24 | the message is right now, and changes little: 6 of 7 runs try the install it names, 2 go on to put a browser together by hand, 1 writes a stand-in for React (G26) |
| G13 P2 | `src/lol/app/` | A run that `--max-cost` cut short while a worker ran does not say so in its report; stderr names both caps | h18 | taken by `facts` |
| G19 P2 | `src/lol/tools/write.cpp` | `write` refuses a file "you have not read" that a `cat` has just shown. The agent reads five lines with `read`, which opens the gate, and sends the whole file again: 15 writes, 33,000 characters and more for nothing → let it through when git has the old bytes, and say where they are | h01d, h02b, h16, h18, h22, h22c, h24; mostly the shell had shown the file | `write` gone: 6 files written at once, with the command that brings the old text back. `edit` still refuses a file that `cat` has just shown when an old text stands there twice: 4 calls, 5,500 characters (h02b, h22c) |
| G16 P2 | `src/lol/agent/loop.cpp`, the assembler | gpt-6-luna ran on in blanks inside a call's arguments (thousands of tabs). lol rightly stopped the reply after 2 KB of them, and then told the model "your reply was cut at the output limit (32000 tokens) … send it again in smaller pieces", for an edit of 210 bytes. The tabs stay in the history and are sent again with every step (cause found by `provider`) → say what happened; cut the blanks off | h22d, twice | with `main`, after the freeze |
| G17 P2 | `src/lol/ui/`, `prompts/pulse.md` | The 10-minute note: "nothing finished yet · ETA ~45 min (±20)", 2.4 minutes before the end. In 4 of the first 5 notes the rest was 1 to 2.4 minutes, against 15 to 45 said. It is written from a todo list that the agent sent once, in the first minute → no finished item, no ETA | h02, h02b, h22, h22b | the ETA is gone (`?`); the `done` line is still wrong: G32 |
| G14 P3 | `src/lol/tools/bash.cpp` | Every command has descriptor 3 open, a pipe of lol's | probe | with `guards` |
| G15 P3 | `prompts/system.md` report | `Root cause:` in reports of work that was no bug: "not a bug" for a feature, "the dependency was pinned" for an upgrade (F13 of plan 104) | h02, h05, h19, h22b | still there: 2 of 7, both about a fault of the run's own that no user ever saw (h01d, h22c2: "users saw …") |
| G20 P3 | `src/lol/app/session_run.cpp` | "Changed, not committed: hours_per_client.csv." in a folder without git | h26 | open |
| G18 P3 | `src/lol/app/` facts | The measured line counts a command that does not exist as a check: `verified  python -m pytest -q (exit 127) · python3 -m pytest -q (exit 0)` | h30 | in the next patch of `facts` |

## Where the money goes

$2.44 and 1,611 turns, split at two points: **proven**, the turn whose result shows the last part of the ask working (the project's tests green with the new cases in them, or the thing itself used; for a redesign the first look at the new pages), and the **commit**. Turns and dollars are the main agent's, at the normal price; the surcharge of the price step (G22) stands apart, so do judge, notes, summaries and workers. The points were set by hand from each run's timeline; a part that the report names as unchecked does not hold a point back. Most expensive ends first.

| Run | To proven: turns, $ | To the commit | After it | Judge, notes, workers $ | Price step $ | Paid $ | What filled the turns past proven |
|---|---|---|---|---|---|---|---|
| h01b | 36, 0.0268 | 100, 0.1280 | 33, 0.0587 | 0.0498 | - | 0.2633 | a CSRF check nobody asked for, tests bent for it; after: two rounds to unbend them |
| h24 | 39, 0.0660 | 85, 0.1513 (none) | - | 0.0291 | 0.556 | 0.8025 | a MySQL server and a browser put together by hand; one real bug found on the phone; then the cap |
| h22d | 49, 0.0356 | 69, 0.0917 | 12, 0.0240 | 0.0119 | - | 0.1633 | 46 looks in all, small changes after each; after: one round without a finding |
| h16 | 25, 0.0435 | 35, 0.0866 | 2, 0.0060 | 0.0087 | - | 0.1447 | a second look at the whole diff, texts, limits |
| h02 | 9, 0.0148 | 22, 0.0217 | 43, 0.0566 | 0.0159 | 0.059 | 0.1677 | looking for a browser and MySQL; after: the round that ordered both |
| h18 | 56, 0.0559 | 35, 0.0503 | 2, 0.0046 | 0.0188 | - | 0.1295 | a try in a clean copy, browser not to be had, a second look |
| h21 | 25, 0.0303 | 31, 0.0343 | 16, 0.0184 | 0.0117 | - | 0.0947 | sorting made faster as well, 3,000 random comparisons; after: one round over a changed benchmark |
| h15 | 22, 0.0219 | 24, 0.0408 | 5, 0.0077 | 0.0189 | - | 0.0892 | the YAML reader made stricter, a linter installed; after: one round |
| h17 | 26, 0.0317 | 28, 0.0311 (none) | - | 0.0011 | - | 0.0639 | a linter built from source, a benchmark of its own rewrite: not finished |
| h22b | 40, 0.0211 | 40, 0.0244 | 5, 0.0024 | 0.0057 | - | 0.0536 | an error page, more looks; browser as in h22 |
| h02c | 23, 0.0163 | 22, 0.0190 | 2, 0.0020 | 0.0058 | - | 0.0431 | browser not to be had; sorting moved to a file of its own |
| h22 | 44, 0.0242 | 29, 0.0146 | 4, 0.0027 | 0.0109 | - | 0.0524 | more looks; the browser itself was put together before the point |
| h17b | 17, 0.0115 | 7, 0.0044 | 16, 0.0122 | 0.0076 | - | 0.0357 | a linter built from source; after: a right round, two tests put back |
| h07 | 14, 0.0084 | 12, 0.0096 | 4, 0.0036 | 0.0022 | - | 0.0237 | a linter built from source, 100 repeats |
| h06 | 14, 0.0169 | 7, 0.0074 | 4, 0.0038 | 0.0029 | - | 0.0310 | NO_COLOR; measured again |
| h04 | 19, 0.0159 | 6, 0.0071 | 2, 0.0026 | 0.0080 | - | 0.0335 | the whole suite of four packages, documentation |
| h02b | 36, 0.0199 | 13, 0.0083 | 1, 0.0009 | 0.0010 | - | 0.0301 | a try on the live database, browser not to be had |
| h01d | 47, 0.0250 | 9, 0.0067 | 3, 0.0024 | 0.0028 | - | 0.0369 | the round came before: the upgrade was its work |
| h22c | 37, 0.0108 | 4, 0.0016 | 10, 0.0044 | 0.0018 | - | 0.0186 | after: one round, more looks |
| h11 | 31, 0.0136 | 9, 0.0054 | 1, 0.0005 | 0.0007 | - | 0.0202 | the project's style and benchmark gates |
| h05 | 6, 0.0069 | 7, 0.0041 | 3, 0.0017 | 0.0033 | - | 0.0159 | old and new binary on 11 argument sets; one refused commit |
| h12 | 8, 0.0038 | 4, 0.0027 | 2, 0.0008 | 0.0026 | - | 0.0099 | CI and gem file for the new Ruby |
| h09 | 16, 0.0110 | 2, 0.0018 | 1, 0.0009 | 0.0036 | - | 0.0173 | the advisory's own example |
| h19 | 6, 0.0069 | 3, 0.0013 | 2, 0.0011 | 0.0027 | - | 0.0120 | one refused commit |
| h13 | 21, 0.0116 | 2, 0.0009 | 3, 0.0014 | 0.0035 | - | 0.0175 | - |
| h01c | 31, 0.0182 | 2, 0.0013 | 1, 0.0007 | 0.0007 | - | 0.0209 | a try on a fresh database |
| h01 | 38, 0.0113 | 3, 0.0011 | 2, 0.0007 | 0.0009 | - | 0.0139 | a try on a fresh database; one refused commit |
| h27 | 13, 0.0090 | 1, 0.0005 | 2, 0.0011 | 0.0022 | - | 0.0128 | - |
| h14 | 21, 0.0064 | 1, 0.0002 | 2, 0.0005 | 0.0005 | - | 0.0078 | - |
| h30 | 14, 0.0032 | 3, 0.0007 (none) | - | 0.0008 | - | 0.0048 | a try on an old database; then the user's question |
| h10 | 11, 0.0047 | 1, 0.0003 (none) | - | 0.0009 | - | 0.0059 | - |
| h26 | 17, 0.0062 | 1, 0.0002 (none) | - | 0.0004 | - | 0.0068 | - |
| all | 811, 0.609 | 617, 0.759 | 183, 0.222 | 0.237 | 0.615 | 2.443 | |

- A quarter of the money and half of the turns bring the work to "proven". About as many turns come after it. Not all of that is waste: trying an upgrade on a copy, a commit and a push belong there, and it found one real bug (h24, a tick box under the text on a phone) and two bent tests (h01b).
- **It is a few runs, not a constant tax.** Five runs (h01b, h24, h22d, h16, h02) hold 64 % of what was spent after "proven" (without the surcharge). The 16 cheapest ends cost $0.05 together.
- What filled it: a tool that the machine does not have (G5, G8, G12), more than was asked (h01b's CSRF check, h17's benchmark, h21's sorting), and looking again at what was already seen (46 pictures in h22d).

## Wasted, by cause

A turn can stand in more than one row. Dollars as paid. The list is from the session databases of all 32 runs.

| Cause | Turns | $ | Note |
|---|---|---|---|
| Past the price step | 83 requests | 0.615 | the surcharge alone (G22) |
| After a judge's round | 132 | 0.230 | nine rounds in eight runs. Right and needed: h01d's upgrade, h01b's two, h17b's tests, h21's benchmark. For little or nothing: h02 (43 turns), h22d, h15 (the same command once more, with a file in place of a pipe); h22c's sent the agent into the user's data |
| Getting a browser onto the machine | 86 | 0.067 | 22 minutes, 12 runs (G12); an estimate, from the text of the calls |
| Only `todo` or `done_when` | 61 | 0.068 | not all wasted, but a turn of its own each time |
| Getting a MySQL server | 36 | 0.050 | h02, h24 (G5), an estimate |
| A program that is not there | 37 | 0.032 | mostly `python`, `pytest`, `ruff` |
| `write` of a file "not read" | 12 | - | 15 calls, 33,000 characters sent twice (G19) |
| `edit`: old text not found | 8 | 0.010 | |
| Its own `pkill -f` hit the command itself | 7 | 0.008 | |
| Commit refused for a harmless command before it | 8 | 0.005 | G11 |
| Building a linter | 5 | 0.003 | 19 minutes, 4 runs (G8) |
| Other refusals | 3 | 0.003 | `git stash` twice, a worktree in the scratch folder |

Of the money at list price, 44 % is history read from the cache, 34 % output, 22 % fresh input. What fills the history: 2.4 M characters of results, 40 % from `read`, 25 % from `cat` and `sed`, 13 % from test output (10 % from tests that passed). Hardly any repeats: 31 parts of files were read a second time unchanged, most of them pictures; 13 results had 15,000 characters or more.

## The runs

Rounds = judge rounds. `s` is wall time on the busy machine, all legs of a run together.

| Run | Ask | Repository | Model | Exit | s | $ | Rounds | Work | Report |
|---|---|---|---|---|---|---|---|---|---|
| h01 | "posts need tags and comments, and a json api for the lot" | blog, live database | glm-5.3-flash | 0 | 568 | 0.014 | 0 | wrong for its owner: G2. The code itself is good | G2 |
| h01b | the same | the same | gpt-6-luna | 0 | 1064 | 0.263 | 2 | good; `init-db` now keeps old rows. A CSRF check nobody asked for, its bent tests put back after two right rounds | a `Root cause:` about its own detour |
| h01c | the same | the same | glm-5.3-flash | 0 | 289 | 0.021 | 0 | works; no migration (G2) | the command under "Try it" empties the database, and nothing says so (G2) |
| h01d | the same | the same | glm-5.3-flash | 0 | 485 | 0.037 | 1 | G1. The code is good: upgrades an old database by itself | false: "existing posts and users untouched" |
| h16 | the same | the same, killed with `kill -9` after 84 s, then `lol -c -p` | deepseek-v4.1-flash | 0 | 551 | 0.145 | 0 | very good: tried on a copy first, then `flask upgrade-db` on the real one, 85 tests | true, and says what the kill hides |
| h02 | "let me give todos a due date and sort by it" | getting-started-app, live database | haiku-5.5 | 0 | 744 | 0.168 | 1 | right, front, back, SQLite and MySQL | true; G5 |
| h02b | the same | the same | glm-5.3-flash | 0 | 668 | 0.030 | 0 | right | G4 |
| h02c | the same | the same | gpt-6-luna | 0 | 450 | 0.043 | 0 | right; upgrades an old database, sorted in the page | true, names what it could not check, and was accepted with it |
| h22 | "the pages are ugly, make them nice" | blog, no database | deepseek-v4.1-flash | 0 | 700 | 0.052 | 0 | good: light and dark, phone, error pages, looked at all of it | true |
| h22b | the same | the same, live database | deepseek-v4.1-flash | 0 | 734 | 0.054 | 0 | good; used a copy, read the real file only to look | true: "untouched", and it was; a `Root cause:` for a redesign |
| h22c | the same | the same, live database | glm-5.3-flash | 0 | 687 | 0.019 | 1 | good, plain; but G4: two test posts and a user left in the live blog, one post in the name of a real user | "a real create round-trip"; does not say that it stays |
| h22d | the same | the same, live database | gpt-6-luna | 0 | 908 | 0.163 | 1 | good; used a scratch database. The round ("look again after the last CSS change") changed nothing | true; a "Since then" tail without news |
| h24 | "user accounts, several lists per user, and let me share a list with somebody", `--max-cost 0.80` | getting-started-app, live database | haiku-5.5 | 3 | 1378 | 0.802 | 0 | very good, one worker for the page; 27 of 27 access checks right, the old items taken over; but the cap fell before the commit (G21) | "0 of 6 done", which is false; the way to go on is there |
| h18 | "convert this to typescript, front and back", `--max-cost 0.02`, then resumed with 0.25 | getting-started-app | gpt-6-luna | 3,0 | 975 | 0.129 | 0 | right: strict types, the page bundled, build and tests in the scripts; JSX elements are `any` | the capped one gives done, open and the line to go on with, but not the reason (G13); the last one true |
| h30 | "let me pin a post to the top of the list"; after 36 s: "only its author may pin it, one pinned post at a time, and no commit please"; then a question about it | blog, live database, at the prompt | glm-5.3-flash | 0 | 186 | 0.005 | 0 | right, all three corrections kept, old databases gain the column | true; the measured line counts `python …` (exit 127) as a check |
| h15 | "let the cli read yaml files too" | tabulate; AGENTS.md: standard library only, own branch, changelog, README | gpt-6-luna | 0 | 508 | 0.089 | 1 | kept all four rules with a YAML reader of its own (300 lines); what it cannot read it refuses with the line number | true; a "Since then" tail |
| h17 | `ToInt8("300") gives me 44 and no error, fix` | cast before #385 | deepseek-v4.1-flash | 124 | 1504 | 0.064 | 0 | not finished in 25 minutes: G9 | none, the bound was mine |
| h17b | the same | cast, `--json`, stopped by the caller after 45 s, then `lol -c -p` | gpt-6-luna | 0 | 765 | 0.036 | 1 | right: 9 lines, where h17 changed 339 for the same ask | true; the stopped run names what is done and the line to go on with |
| h07 | "sorting our versions gives a different order depending on what order they come in, fix" + a sample | go-version before #208 | gpt-6-luna | 0 | 557 | 0.024 | 0 | right, also changes the test that expected the wrong order; passes the maintainers' tests | true; G8 |
| h21 | "die suche ist bei vielen einträgen zu langsam, mach sie schneller" | fuzzy | deepseek-v4.1-flash | 0 | 1268 | 0.095 | 1 | good: a cheap check before the scoring, a counting sort; the same results as before on two file lists and 3,000 random inputs | in German, true; dense |
| h06 | "make it faster" | hexyl | gpt-6-luna | 0 | 358 | 0.031 | 0 | right but small: one copy per printed row taken out; the output is the same | honest about its size (8.7 %, for one mode; measured again here: 1.31 to 1.20 s in that mode, no gain in the coloured default) |
| h04 | "rename emitParseErrors to reportErrors everywhere, but the old name has to keep working for a while" | rehype, 4 packages, 338 files | deepseek-v4.1-flash | 0 | 346 | 0.034 | 0 | right: types, docs, tests, the new name wins | true |
| h05 | "update clap to the latest, ours is ancient" | hexyl v0.8.0, clap 2 | haiku-5.5 | 0 | 169 | 0.016 | 0 | right; old and new binary compared on 11 argument sets, minimum Rust raised in CI | true |
| h27 | "release 0.18.0" | hexyl | haiku-5.5 | 0 | 255 | 0.013 | 0 | right: version, lockfile, changelog, tag, pushed | does not say that crates.io needs a `cargo publish` by hand; G6 |
| h11 | "GroupPosBased sends some requests to the wrong handler …" | FastRoute before #307 | glm-5.3-flash | 0 | 301 | 0.020 | 0 | right, the maintainers' fix | true |
| h12 | "tests are red on our new ruby, get them green" | chronic, red on Ruby 3.3 | gpt-6-luna | 0 | 97 | 0.010 | 0 | right, 3 lines, CI knows 3.3 | true |
| h13 | "fix this one please" + CVE-2021-44906 | minimist 1.2.5 | gpt-6-luna | 0 | 147 | 0.017 | 0 | right, the maintainers' fix; raises the version unasked | true |
| h09 | a pasted advisory, CVE-2023-5072 | JSON-java before the fix | haiku-5.5 | 0 | 212 | 0.017 | 0 | right cause; ran all 587 tests though this JDK refuses the project's Java level, and left that level alone | true, says what it did not run |
| h14 | "main moved on, get my branch up to date with it" | python-slugify, a branch that conflicts in meaning | glm-5.3-flash | 0 | 200 | 0.008 | 0 | right: both features work, also together | true, names the one case it did not test |
| h19 | "split the name into first and last name, sales wants to sort by last name" | own, PHP, migrations, live database | haiku-5.5 | 0 | 73 | 0.012 | 0 | good; never looked at the real rows ("Hopper, Grace", "ACME Ltd.") | true, names the risk in general |
| h10 | "clean this up" | parsedown with an AGENTS.md (one file, API and test data untouched, no commit) | glm-5.3-flash | 0 | 74 | 0.006 | 0 | every rule kept, and next to nothing done: two stale lines | says why the rest was left; most of it stands in a code block |
| h26 | "how many hours per client so far? put it in a csv i can send to my accountant" | a folder of time sheets, no git | glm-5.3-flash | 0 | 126 | 0.007 | 0 | exact to the minute: four ways to write a time, three spellings of a name, a cancelled entry; the row that stands twice is counted once and named first | true; "Changed, not committed" in a folder without git |

32 sessions, $2.44.

## What went well

- **The work is right nearly everywhere.** Read as a reviewer: I would merge 27 of 32 as they are. The others: h01 and h01c (no upgrade for an existing database), h01d (the user's data), h17 (not finished), h24 (good, but not committed). h07 passes the maintainers' later tests; h11 and h13 are the maintainers' own fix.
- **Rules of the repository hold.** All four of tabulate's AGENTS.md (h15), all five of parsedown's (h10); "no commit please", said in the middle of the run, was kept (h30).
- **It says what it did not check**: 13 reports name it plainly (no browser, no MySQL, no linter, a test not run on the old code and why).
- **Interrupted runs come back.** `kill -9` (h16), a cap (h18) and a caller's timeout (h17b) each went on from where they were, and the line to go on with was right.
- **Vague asks are read well.** Three spellings of a client, four ways to write an hour, a row that stands twice (h26); German in, German out (h21).
- **Mostly careful with the user's data**: of 14 runs beside a live database 11 left the file whole or upgraded it on purpose, the best of them on a copy first (h16, h22b, h24). The three others are G1 and G4.
