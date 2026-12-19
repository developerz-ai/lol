# 002 — Yolo is the only mode

**Context.** The user (busy dev, many repos) runs every other agent with permissions bypassed and still gets stopped by prompts, "should I proceed?" questions and settings files. Five recommended-option questions in one run = five stalled hours.

**Decision.** No permission system, no approval prompts, no allow/deny lists, no ask-user tool (beyond the one early `ask` the amendments below allow). The agent decides, records its decisions in the report/PR, continues. The only brakes are repo-hygiene guards that redirect without asking ([../idea/09-hygiene.md](../idea/09-hygiene.md)), and the one stop: actions that spend money.

**Amendment 2026-12-14.** One bounded exception: `/planx` may show one screen of up-front picks (money, real taste), recommended option pre-selected, defaults after 60 s, never mid-run, never in `-p` ([10](../idea/10-ui.md) § Up-front picks). A run can't stall on a human.

**Amendment 2026-12-16.** The exception is for any bigger goal in the REPL, not only `/planx`: one screen, at most 4 picks, once per run and only before the first change. It exists so that the user can leave early, not so that lol can check in: never approval, never "should I proceed". 60 s without a key take the recommended options. `-p`, `--json` and subagents have no way to ask; a woken or continued run takes the recommended options at once.

**Amendment 2026-12-19 ([017](017-ask-at-the-start.md)).** In the REPL `ask` may come in several rounds, all before main's first change. With no user at the keyboard (`-p`, `--json`, a woken run) `ask` ends the run with exit 4 and the questions, instead of taking the recommended options. Workers never ask; they report the gap to main.

**Consequences.** lol is for people who run it on their own boxes and repos. It is not a sandbox; running it on untrusted input is the user's call. Not adding a "safe mode" later: a second mode doubles every prompt and test.

2026-12-14
