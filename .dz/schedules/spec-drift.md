# Weekly brief: spec-drift

Every Tuesday. Read `docs/idea/` against `src/lol/` and make them agree. The spec is the product's contract: a line that describes code that does not exist, or code the spec does not describe, is drift.

## Rows

- `doc-drift`: a line of `docs/idea/` describes code that does not exist or differs from it, and the code is the shipped, better product: the doc changes.
- `code-drift`: the code broke a promise the doc makes: the code changes, failing test first.
- `drift-for-owner`: drift on a one-way door (`docs/decisions/`) or where it is unclear which side is right: reported, nothing changed.

## How
1. One area per run, rotating through `docs/idea/` file by file (start after the area the previous run's report names). Read the doc's claims and confirm each in code: read it, do not grep and assume.
2. For every drift, decide which side is right:
   - The code is the better product and has shipped: change the doc.
   - The doc is a promise the code broke: fix the code, failing test first.
   - Unclear, or a one-way door (`docs/decisions/`): do not change it; list it in the report.
3. Never describe unbuilt behaviour as existing. Something planned stays marked "planned" in the doc; something built but not met stays in `docs/idea/00-thesis.md` § Limits with its number.

## May change
- `docs/idea/**` and the code of the one area this run reads, with its tests. `docs/guide/` when a user-visible line was wrong.
- Never: `docs/decisions/`, a flag, command, `--json` event, config key or `lol.db` shape (the v1 promise, decision 014), a loosened gate.

## Ship
One PR per area, through `bin/check <paths>`, `bin/pr-wait` and `bin/pr-merge`.

## Spend cap
No paid eval or live provider call: $0 of eval spend.

## Report
The area read, each drift found as `file:line → what is true`, which side changed, the PR link, and the open items left for a human with why.
