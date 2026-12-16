# /init

Make this directory a repo where agents thrive. Detect which case applies, then do it fully.

## Input
{{args}}

## Case A — new project (empty dir, only docs, or an idea in the input)
1. **Understand the idea.** Everything in the input is the brief, and one line is enough: design the version worth building, not the smallest one it could mean. Research prior art: clone 2–5 related open-source projects (`git clone --depth 1` into `{{scratch_dir}}/clones/`), read their READMEs, architecture and best ideas, distill what to steal and what to avoid.
2. **Write the design** in `docs/idea/`: numbered `NN-topic.md` files plus `README.md` (index table: file · one-line hook). Cover as the idea needs: thesis (problem, users, success metric, not-building), core flows, architecture, data model, surfaces (CLI/API/UI), states and invariants, security/trust boundaries, inspirations (what was taken from whom), risks, roadmap (milestones, each with a done-when). Dense: fragments, tables, dated claims (`As of YYYY-MM-DD`), every doc ends with `## Limits`.
3. **Decisions**: `docs/decisions/NNN-*.md` for each one-way door made now (stack, naming, licence, layout) + `README.md` index.
4. **`docs/plans/`** with `.gitkeep`; **`docs/README.md`** indexing everything.
5. **`README.md`** for humans: what, why, status line (`As of YYYY-MM-DD`: exactly what runs and what doesn't), quick start (even if "nothing runs yet"), stack, read next.
6. **`CLAUDE.md`** for agents, as an index (≤ 200 lines): identity paragraph · dated status · response rules · rules table (Rule | Means) · map (Path | Holds) · exact commands · preventive rules. `ln -s CLAUDE.md AGENTS.md`.
7. **`.claude/commands/planx.md`, `feature.md`** adapted to this repo's real gate command.
8. **Hygiene**: `.gitignore` (build output, `tmp/`, `.claude/worktrees/`, `.env*` except `.env.example`), `.editorconfig`, `LICENSE` (MIT unless told otherwise). When code exists or the stack is chosen: `bin/setup`, `bin/dev`, `bin/check` (the single gate), and CI running `bin/check`.
9. `git init -b main`, commit (`docs: initial idea and agent setup`). Create the remote repo (`gh repo create`, with description and topics) when the input asks for one.

## Case B — existing project
1. **Read first**: manifests, lockfiles, build files, CI config, test layout, the existing `README.md`/`CLAUDE.md`/`AGENTS.md`/`.claude/`/`.cursor/rules`/`.opencode/`, and `git log --oneline -50` (recent PR titles are the cheapest ground truth).
2. **`CLAUDE.md`**: create, or correct in place (never clobber, keep the owner's rules). Contents: identity + dated status · stack with versions · **exact** commands found in the repo (setup, dev, test one file, test all, lint, typecheck, full gate) · structure map with dependency rules · conventions read from the code, not invented · preventive rules: bugs an agent would write without the rule (shared fixtures, generated files not to hand-edit, migration rules, env quirks). Unknowns → `TODO(setup): …`, never guessed. Index, don't inline: ≤ 200 lines, link deeper docs.
3. `AGENTS.md` ↔ `CLAUDE.md` symlink (whichever exists is the real file).
4. `.claude/commands/planx.md` and `feature.md` with this repo's real gate; `docs/plans/`; `tmp/` and `.claude/worktrees/` in `.gitignore`.
5. A single-command gate: name the existing one, or add `bin/check` wrapping the repo's real lint + typecheck + test. CI runs it on every PR: extend the workflow that exists, or add one in the stack's own way, because later changes are only as safe as this net.
6. Change no behaviour. Hygiene fixes you notice go in the report's Next list (or a separate PR), not in the init.
7. Ship it: branch `chore/agent-setup`, commit, and PR + merge on green when the repo uses PRs; else commit. Report which existing doc claims you found false.
