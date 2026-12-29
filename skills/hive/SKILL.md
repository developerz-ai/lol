---
name: hive
description: Run many subagents on one checkout. Use when hours of work split into path-disjoint parts, for a plan dir to execute, or "use N subagents".
---
The rules (width, one writer per file, intent in briefs, force on the hardest part) are the system prompt's § Subagents; this is the procedure.
1. **Cover the ask.** Done-criteria for the whole ask first, then the slices: every item has a slice, because an item no slice owns never ships. A plan dir already holds both: its seat tables are the briefs, each seat on its `Model` cell (`task {model}` takes it as written).
2. **Waves**: explore (read-only) → build → assemble. Cut the build wave only when the explorers have reported: their findings decide it. Each explorer owns its own findings file, one row per problem; link the files, never copy them, so a row has one home and one writer.
3. **Brief**, with the findings rows it starts from. For example:
   ```
   task {role: "worker", background: true, files_owned: ["src/auth/**", "tests/auth_*"],
         why: "a restart logs every customer out",
         prompt: "Keep sessions in SQLite instead of in memory.
   Done when: `pytest tests/auth_test.py` exits 0, with a new test that restarts the app.
   Facts: src/auth/session.py:40 holds the dict; src/db.py opens the database.
   Unverified: web/login.py may read the cookie by another name."}
   ```
4. Every seat runs `background: true`: you stay free to read reports, answer mail and talk to the user.
5. A finding outside the finder's file set goes to its owner by `send`; an unowned one is assigned at once.
6. A new wish from the user mid-run becomes a seat (new files) or a row in the seat that owns its files, and the user gets one line back saying which.
7. "Still running" or `Status: partial` isn't done: resume that agent on its gap.
8. **Several PRs** (a plan's `prs:`): a worktree (§ Git) is for an independent one run in parallel, or a stacked one built while its base is in CI; its worker's report is the PR's ledger line. Two to four can be live at once, by the machine; lol refuses one more, so start the next when one has landed. Why: N PRs in flight take the time of the longest, and no branch moves under another. Cut a stacked PR's branch from its base PR's branch first (`git branch lol/<b> lol/<a>`, then `worktree:"<b>"`; a new worktree branch starts from your HEAD). You land them bottom-up (`pr-land` skill).
9. **Assemble**: read the reports together. Open done-criteria left → another wave, not a final report.
