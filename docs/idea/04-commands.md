# 04 — The three commands

Prompts live in `prompts/commands/*.md`, embedded in the binary. A repo's own `.claude/commands/planx.md` or `feature.md` **wins** over the built-in (it carries that repo's real commands); lol appends its doctrine footer either way.

## `/planx <goal>` — plan only
Writes a plan another agent (or a later `/feature`) executes with no other context. No source edits.

```
docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/     1NN: highest committed that day + 1, else 101
  overview.md      goal · context (path:line) · slices in order · done when · risks
  01-<area>.md     one per path-disjoint area: depends on · files to change (path:line — what, why) · steps · tests · done when
  status.yml       the only tracker
```
- Explore read-only first with `explore` subagents in parallel; every claim in the ask is a premise to check against code + `git log`; a disproved one goes under Risks with the `file:line`.
- Slice = exclusive file set = what one subagent owns in `/feature`. Two slices needing one file are one slice.
- Reference, never paste code. Fragments, tables. No checkboxes in `.md`.
- `status.yml`: `plan, title, status, owner, worked_by, percent, current_focus, slices[], evidence[], works[], tried_failed[], deviations[], next_step, last_updated`.
- Skip for a one-file fix: say so and do nothing.

## `/feature <goal>` — idea to merged, never stops early
`/feature` = Claude Code's `/feature` + `/goal`. There is no separate `/goal`.

1. **Restate** the goal in one line; turn it into a **done-when** list the judge will check (verifiable: a command, a test, a URL, a merged PR).
2. **Distrust the paperwork.** A plan path or status.yml in the prompt → check it against the code and `git log` first; say which claims were false; fix the doc in the same change. Resume from `next_step`.
3. **Explore** in parallel (`explore` role) → ranked worklist.
4. **Diagnose** bugs to root cause before editing: reproduce, name the mechanism, then fix.
5. **Slice** into path-disjoint sets; small → do it with one worker; big → hive ([05](05-subagents-and-teams.md)).
6. **Build primitive-first**, failing test first.
7. **Gate**: the repo's own check (`bin/check`, `make check`, `bun run verify`, `cargo test`…, discovered from CLAUDE.md/README/CI config), wrapped in the heavy queue ([06](06-worktrees-and-queues.md)). Red → fix the cause; never loosen a lint rule, skip a test, or narrow the gate.
8. **Clean-up pass** on the diff with a fresh context: debug prints, dead code, tests of the framework, stray files.
9. **Ship**: branch, commit, push, one PR (big PRs fine; one area per PR), watch CI, fix red, merge on green when the repo allows it. No git remote/PR flow → stop at a commit.
10. **Re-check** the original symptom after merge; leave docs and status.yml true.
11. **Report**: changed · verified (commands run) · PR/merge · deferred + why (never omitted).

Scope comes from the words: "draft", "no PR", "don't push", "just the plan" end the run there.
The one stop: anything that spends money. Everything else: decide, record the decision in the PR body, continue.

## `/init [idea]` — make any repo agent-ready
Detects which case it is.

### New project (empty dir, or only an idea)
From the idea (argument + any pasted text), after researching prior art (clone 2-5 related repos into `./tmp/lol/clones/`, distill):
```
README.md            what · why · status · quick start (even if "nothing runs yet")
CLAUDE.md            response rules · rules table · map · commands · status line
AGENTS.md -> CLAUDE.md
docs/README.md       index of every doc
docs/idea/README.md  index
docs/idea/NN-*.md    thesis, users+flows, architecture, data model, surfaces, risks, roadmap, inspirations…
docs/decisions/      one record per one-way door (stack, naming, licence)
docs/plans/          empty, .gitkeep
.claude/commands/planx.md, feature.md   adapted to this repo's real gate
.gitignore .editorconfig LICENSE(MIT unless told)   tmp/ ignored
```
Then `git init`, first commit. (`gh repo create --private` only when the idea or the user asks for a repo.)

### Existing project
Claude Code's `/init`, done properly: read the tree, build files, CI config, test layout, recent `git log`; then write or **update** (never clobber):
- `CLAUDE.md`: stack + versions, exact commands (setup/dev/test/lint/gate), layout map, conventions observed in code, preventive rules (bugs an agent would write without the rule), status. Under ~200 lines; index, don't inline.
- `AGENTS.md` symlink if absent.
- `.claude/commands/planx.md`, `feature.md` with the repo's real gate command.
- `docs/idea/` only when the repo has no design docs and the code shows a non-obvious design worth recording.
- `tmp/` in `.gitignore`.
Existing `.claude/` content is kept; lol merges, and reports what it added or changed.

## Limits
`/feature` merges only when the forge lets it (required checks, reviews); a refused merge is reported, never forced with admin flags.
