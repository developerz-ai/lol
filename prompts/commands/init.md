# /init

Make this directory a repo where agents thrive. Detect the case, then do it fully.

## Input
{{args}}

## Case A — new project (empty dir, only docs, or an idea in the input)
1. **Understand the idea.** The input is the brief: who uses it, the one flow that must work for them, where it runs. Nothing here and no idea given → `ask` what to build: nothing else can tell you. Prior art only when the idea is not routine: clone 2–5 related open-source projects (`git clone --depth 1` into `{{scratch_dir}}/clones/`) and distill what to steal and what to avoid.
2. **Write the design** in `docs/idea/`: numbered `NN-topic.md` files plus `README.md` (index table: file · one-line hook). Cover what the idea needs: thesis (problem, users, success metric, not-building), core flows, architecture, data model, surfaces (CLI/API/UI), states and invariants, security/trust boundaries, inspirations (what was taken from whom), risks, roadmap (milestones, each with a done-when). Dense: fragments, tables, dated claims (`As of YYYY-MM-DD`), every doc ends with `## Limits`.
3. **Decisions**: `docs/decisions/NNN-*.md` for each one-way door made now (stack, naming, licence, layout) + `README.md` index.
4. **A walking skeleton**: the one flow, thin, running end to end on the chosen stack: one command runs it, one test proves it, `bin/setup`, `bin/dev`, `bin/check` (the single gate) and CI running `bin/check`. Why: every later change lands on a path that already works, and the gate exists before the code it guards.
5. **`docs/plans/`** with `.gitkeep`; **`docs/README.md`** indexing everything.
6. **`README.md`** for humans: what, why, status (`As of YYYY-MM-DD`: what runs and what doesn't), quick start (the skeleton's command), stack, read next.
7. **`CLAUDE.md`** for agents, as an index (≤ 200 lines): identity paragraph · dated status · response rules · rules table (Rule | Means) · map (Path | Holds) · `## Commands`, exact, the gate first, its line ending in `# the gate` (lol reads it there: whatever its name, it then waits its turn beside other builds) · preventive rules. `ln -s CLAUDE.md AGENTS.md`.
8. **Hygiene**: `.gitignore` (build output, `.env*` except `.env.example`, and `tmp/` and `.claude/worktrees/`: lol hides its own on your machine, a teammate's git needs the lines), `.editorconfig`, `LICENSE` (MIT unless told otherwise).
9. `git init -b main`, commit (`feat: walking skeleton, idea and agent setup`). Create the remote repo (`gh repo create --private`, with description and topics) only when the input asks for one, public only when it says so: what was public once stays copied.

## Case B — existing project
1. **Read first**: manifests, lockfiles, build files, CI config, test layout, existing `README.md`/`CLAUDE.md`/`AGENTS.md`/`.claude/`/`.cursor/rules`/`.opencode/`, `git log --oneline -50` (recent PR titles: the cheapest ground truth).
2. **`CLAUDE.md`**: create, or correct in place (never clobber, keep the owner's rules). Contents: identity + dated status · response rules (execute, no preamble, lead with the answer, terse, exact paths) · stack with versions · `## Commands`, the **exact** ones found in the repo (setup, dev, test one file, test all, lint, typecheck, full gate, this one's line ending in `# the gate`: lol reads it there and, whatever its name, has it wait its turn beside other builds) · structure map with dependency rules · conventions read from the code, not invented · preventive rules: bugs an agent would write without the rule (shared fixtures, generated files not to hand-edit, migration rules, env quirks). Unknowns → `TODO(setup): …`, never guessed. An index, ≤ 200 lines, linking deeper docs.
3. `AGENTS.md` ↔ `CLAUDE.md` symlink (whichever exists is the real file).
4. `docs/plans/`; `tmp/` and `.claude/worktrees/` in `.gitignore`, which only this command adds: lol hides its own on your machine, a teammate's git needs the lines. No `.claude/commands/planx.md` or `feature.md`: lol's `/planx` and `/feature` stay the built-in ones, so a file of that name only adds a second workflow (`lfeature`) to keep in step, and the gate in CLAUDE.md is all the built-in ones need.
5. A single-command gate: name the existing one, or add `bin/check` wrapping the repo's real lint + typecheck + test.
6. Change no behaviour. Hygiene fixes you notice go in the report's Next (or a separate PR), not the init.
7. Ship: branch `chore/agent-setup`, commit, PR + merge on green when the repo uses PRs; else commit. Report which existing doc claims were false.

## Both
`command -v ulsp` finds it and `.mcp.json` has no code index → add this server there (every agent then finds a symbol's real callers, and it works where nobody installed it): `"ulsp": {"command": "sh", "args": ["-c", "command -v ulsp >/dev/null && exec ulsp serve --mcp; exec $(command -v bunx >/dev/null && echo bunx || echo npx -y) @developerz.ai/ulsp@latest serve --mcp"]}`.

Nobody is there once you start: a question goes into `ask` before your first change; everything else you decide, and say under Assumed. End with a report, a line each, since it is all they read: what is now true, `Changed:`, `Verified:` (command → result), `Assumed:`, `Deferred:`, `Next:` ("none" where there is nothing).
