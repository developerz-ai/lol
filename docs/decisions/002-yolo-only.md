# 002 — Yolo is the only mode

**Context.** The user (busy dev, many repos) runs every other agent with permissions bypassed and still gets stopped by prompts, "should I proceed?" questions and settings files. Five recommended-option questions in one run = five stalled hours.

**Decision.** No permission system, no approval prompts, no allow/deny lists, no ask-user tool. The agent decides, records its decisions in the report/PR, continues. The only brakes are repo-hygiene guards that redirect without asking ([../idea/09-hygiene.md](../idea/09-hygiene.md)), and the one stop: actions that spend money.

**Amendment 2026-12-14.** One bounded exception: `/feature`'s preflight may show one screen of up-front picks (money, real taste), recommended option pre-selected, defaults after 60 s, never mid-run, never in `-p` ([10](../idea/10-ui.md) § Up-front picks). A run can't stall on a human.

**Consequences.** lol is for people who run it on their own boxes and repos. It is not a sandbox; running it on untrusted input is the user's call. Not adding a "safe mode" later: a second mode doubles every prompt and test.

2026-12-14
