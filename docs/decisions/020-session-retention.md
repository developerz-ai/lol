# 020 — Session retention: a week by age, then the latest 4

**Context.** Retention kept the latest 4 used sessions per repo, by count only ([07](../idea/07-storage.md) § Retention). Count alone loses work in real use: four quick `lol -p` runs (a script, a check, a question) push out the long session of the morning; ten windows open on one repo leave four after a reboot, though every one of them was in use an hour ago. A session costs a few hundred kB in `lol.db`; a lost conversation costs the dev the context they built in it. The unfinished-judged-run rule (14 days, outside the 4) already said the same thing for one kind of session.

**Decision.**
- **A used top-level session used in the last 7 days is never pruned.** Past the week, the latest 4 per repo stay (the newest, then the unfinished runs, then the finished ones, as before). The 4 count the week's sessions too: once a repo is quiet for a week, it holds 4.
- The 14-day rule for an unfinished judged run stands, and stays outside the 4.
- `/resume`, `lol -r` and `lol -c` see every session retention keeps: `sessions::latest()` returns all of them, newest first; `lol -r N` takes any N of that list, and the picker scrolls.
- Unused sessions (no message, no run) go as before; a session a window holds is never deleted.

**Why not the alternatives.**
- *A bigger count (10, 20):* still loses the long session to a burst of short ones, and keeps stale ones in a quiet repo for ever.
- *Age only:* a repo left for a month would come back with nothing to resume.
- *A setting:* lol has no settings for this (fewest concepts); a week covers a working week with its weekend.

**Consequences.**
- A busy repo may hold dozens of sessions for a week: `lol.db` grows with use, then shrinks to 4 per repo. The daily maintenance enforces it, and `VACUUM` gives the space back.
- Only the daily maintenance (since v1.4; before, every new session did it as well, on the way to its first request: a repo left for a holiday paid for dozens of deletes there). So a session can stay on the list up to a day past its week. Each goes in a transaction of its own: a run beside it saves in between, and a job cut short by the end of a `lol -p` keeps what it did.
- The resume list can be longer than 4: the picker scrolls, `-r` takes any index (a number after `-r` is always an index, never a prompt).
- Tests that pinned count-only pruning advance the fake clock past the week first.

2026-12-20
