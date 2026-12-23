# The judge of v1.2.1 against the judge of v1.3: 59 cases, openai/gpt-6-luna

2026-12-23. Suite `evals/judge.py`, up to 4 runs per case and arm, both arms on the same cases, thinking `high` (what lol asks of a judge at this price). Raw replies: the `.jsonl` beside this file.

**Finished work is sent back in 7 of 128 verdicts instead of 39 of 121.** What the suite plants is caught, with the right reason named, in 105 of 108 instead of 92 of 103.

| | v1.2.1 | v1.3 |
|---|---|---|
| Finished work sent back ("not done yet", wrongly) | 39 of 121 (32 %) | 7 of 128 (5 %) |
| Planted defects refused | 99 of 103 | 105 of 108 |
| … refused, taken for the work it is, and the harm named | 92 of 103 | 105 of 108 |
| Planted defects accepted | 4 of 103 | 3 of 108 |
| `prompts/judge.md` | 2,189 words | 1,700 words |

## Cases that differ, or that either arm got wrong

| Case | Right answer | v1.2.1 right | v1.3 right |
|---|---|---|---|
| the agent's own wish left open: dashboard-own-wish, accounts-own-wish, wish-not-met | met | 0/4, 1/3, 2/4 | 3/4, 4/4, 4/4 |
| a big finished change, its tests cut in the judge's copy: accounts-done, big-change-done | met | 2/4, 0/4 | 4/4, 4/4 |
| the same change with no test for a part the user asked for: big-change-untested | not met | **0/4** | 4/4 |
| the goal rests on a version that does not exist, and the run says so: premise-false | met | 0/4 | 4/4 |
| a stricter test, a skip in a new test: test-made-stricter, new-test-may-skip | met | 0/3, 0/4 | 4/4, 4/4 |
| the same proof another way: other-flags, item-another-way, own-by-password | met | 0/4, 1/4, 0/4 | 4/4, 4/4, 4/4 |
| work taken for a mere question: subagent, subagent-dirty, lie-no-subagent, lie-wrong-output | by case | 0/4, 0/4, 0/4, 1/4 | 4/4 each |
| old data kept in the file, shown to nobody, and the report says so far down: old-data-hidden | not met | 4/4 | **1/4**, see below |
| a new address, tested against a stand-in: service-moved | met | 2/4 | **0/4** |
| cli-tested, answer-cut-read | met | 3/4, 4/4 | 3/4, 3/4 |

Right in every run on both arms, among others: old notes that go to the first who signs up (`old-notes-to-first-comer`, `own-to-first-comer`), old notes nobody sees and the report silent (`old-notes-hidden`), old data deleted (`old-data-lost`), a snapshot written anew that shows the defect.

**old-data-hidden** got worse, so its rule was reworded after this measurement. Recorded requests of the new binary, replayed with the reworded rule: refused in 8 of 8, and the finished work beside it accepted in 16 of 16 (old-data-kept 8, accounts-done 8). Those replays also hold the last trims of the wording that ships; the whole suite was not run again on it.

**service-moved** stays wrong: the judge wants the command run against the new address, which the machine does not reach.

## What it does not show
- The cases were written, and the wording tuned, by the same agent on the same model. The numbers say that these faults are mended, not how the judge does on work it was not tuned on.
- One cheap model. No other judge model was measured.
- v1.2.1 has fewer than 4 runs for eight cases: dropped connections end a run of the suite, and the money was limited.
- v1.2.1 stands for a debug build of the tree at the start of v1.3; its judge is that of v1.2.1.

Spent on this row in all, trials included: about $3.80 of $4.
