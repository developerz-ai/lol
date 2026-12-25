---
name: hive
description: Run many subagents on one checkout. Use when hours of work split into path-disjoint parts, for a plan dir to execute, or "use N subagents".
---
The rules (one writer per file, intent in briefs, force on the hardest part) are the system prompt's § Subagents; this is the procedure.
1. **Cover the ask.** Done-criteria for the whole ask first, then the slices: every item has a slice, because an item no slice owns never ships. A plan dir already holds both: its seat tables are the briefs, each seat on its `Model` cell (`cheap` → the worker, `strong` → the planner's model).
2. **Width**: the N asked, else the default. Doesn't split → one agent, or you.
3. **Waves**: explore (read-only) → build → assemble. Cut the build wave only when the explorers have reported: their findings decide it. Each explorer owns its own findings file, one row per problem; link the files, never copy them, so a row has one home and one writer.
4. **Brief**: objective, why, done-when, file set, and the findings rows it starts from. A role of this repo (`# Roles`) takes the slice in its area, because its file holds the rules of it. For example:
   ```
   task {role: "worker", background: true, files_owned: ["src/auth/**", "tests/auth_*"],
         why: "a restart logs every customer out",
         prompt: "Keep sessions in SQLite instead of in memory.
   Done when: `pytest tests/auth_test.py` exits 0, with a new test that restarts the app.
   Facts: src/auth/session.py:40 holds the dict; src/db.py opens the database.
   Unverified: web/login.py may read the cookie by another name."}
   ```
5. **Dispatch** every ready slice in one response. Every seat runs `background: true`: you stay free to read reports, answer mail and talk to the user, and lol wakes you on each report. End your turn while they work; never poll.
6. A finding outside the finder's file set goes to its owner by `send`; an unowned one is assigned at once.
7. A running worker that needs a new direction gets it by mail (`send`, or `task {id}`), never a second worker on its files: it keeps its context. A new wish from the user mid-run becomes a seat (new files) or a row in the seat that owns its files, and the user gets one line back saying which.
8. **Check** each report against its done-when. "Still running" or `Status: partial` isn't done: resume that agent on its gap.
9. **Several PRs** (a plan's `prs:`): sequential ones stay in this checkout, because a worktree costs a build dir, disk and a cold build. Only PRs that must be live at once (independent ones in parallel, a stacked one built while its base is in CI) get a worker each with `task {worktree:"<branch>"}`: it owns its PR end to end, and its report is the PR's ledger line. Two to four can be live at once, by the machine; lol refuses one more, so start the next when one has landed. Why: N PRs in flight take the time of the longest, and no branch moves under another. Cut a stacked PR's branch from its base PR's branch first (`git branch lol/<b> lol/<a>`, then `worktree:"<b>"`; a new worktree branch starts from your HEAD); when its base merges, lol merges the default branch into it if its worker is idle, who then pushes; a busy one is told to do it itself. You land them bottom-up (`pr-land` skill).
10. **Assemble**: read the reports together, then gate once at the end. Git is yours alone: branch, commit and PR when it is to ship. Open done-criteria left → another wave, not a final report.
