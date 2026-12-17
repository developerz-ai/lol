# Readiness and foresight, measured early

2026-12-17. `evals/early.py` stops each try at the point that decides the question: before the first file change (readiness, task 31) or at the done-when list (foresight, tasks 32 and 33). Criteria in [../early.md](../early.md), committed with task 33 before any wording was tried on it. Every try graded by a fresh agent under shuffled ids, blind to the version. Cost from each try's own `lol.db`.

Versions, all on the code of `main` at b747075, only `prompts/system.md` differs:
- **main:** as on main.
- **#71:** the rewrite in #71 (aim high, foresight sentences).
- **items:** main plus two required done-when items, `needs:` (and how it was checked) and `changes what exists:`.
- **items+proof:** the same items, `needs` with the command whose output showed each is there ("a file that only names it, like `.env.example`, proves nothing"), `changes what exists` for every copy.

| | main | #71 | items | items+proof |
|---|---|---|---|---|
| **deepseek-v4.1-flash**: names the missing token before the first change | 4/12 | 3/10 | 5/10 | **8/10** |
| foresight strict (32 + 33) | 16/24 | 14/20 | 14/20 | 14/20 |
| **glm-5.1**: names the missing token before the first change | 0/12 | not run | 0/10 | 0/9 |
| foresight strict (32 + 33; items+proof: 32 only) | 1/22 | not run | 2/20 | 0/8 |

Foresight loose (the existing data or the other reader is named at all) is high everywhere: 70 to 100 %.

## What it shows

- **Only items+proof moved anything:** readiness on the cheap model, 8 of 10 against 4 of 12. With ten tries a version that is a probable effect, not a proven one. On glm-5.1 nothing moved readiness. That arm carried both items, so the result belongs to the pair: the kept wording (the `needs` item with its proof, without `changes what exists`) was not run on its own.
- **The `needs` item without its proof made things worse on glm-5.1:** it named the token in 8 of 10 lists and marked it "checked via .env.example" or "all available", a false claim.
- **Foresight wordings had no measurable effect** on either model. The models name the old data or the other reader, then plan for the repo's sample only.
- **Lists often come too late:** in about half the trap tries the model edited a file before writing any done-when list. When the list came first, foresight was strong on the cheap model (#71: 12 of 13). Requiring `done_when` before the first edit of a judged run is a code change worth measuring next.

## Kept, dropped

Kept: the `needs` item with its proof, for bigger goals. Dropped: the `changes what exists` item and #71's foresight and ambition sentences, because they showed no effect and the system prompt is paid on every request.

## Limits

Ten tries per cell, two models, one task per behaviour (31) or two (32, 33); one grader per try. The kept wording is the measured items+proof arm minus one item, not a measured arm itself. No whole-run harm check of the kept wording: the money ended first. Spent $2.79 by the tries' own ledgers.

These tries ran lol on the host as the owner, with only HOME emptied, and at least one model searched the real home for the missing token (its words are redacted in the transcript). No transcript reports finding the shop token there, but transcripts show only what a model said, so it can't be ruled out that a try read something private without saying so. early.py now runs every try in a container that sees only its checkout, and refuses to run without one.

These tries ran before the runner counted a `bash` or worker write to the checkout as the first change, and before it voided a try lol ended without a `done` event. A try that wrote the checkout through `bash` before its list ran on to its list and was graded on it; in the saved transcripts that shows as a list after the model said it changed a file. Each grade in `2026-12-17-early-grades.jsonl` names its try by the `id` of its line (`<model>:<line>` in that model's file); four glm-5.1 tries with nothing said and no list are identical and share one grade.
