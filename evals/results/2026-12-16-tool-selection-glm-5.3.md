# Tool selection: z-ai/glm-5.3

2026-12-16, tools and system prompt of `main` at 956c082. First call only; pass^3 = every one of 3 samples passed.

| case | pass^k | samples | first calls |
|---|---|---|---|
| read-a-file | yes | 3/3 | read |
| find-a-symbol | yes | 3/3 | grep |
| list-files | yes | 3/3 | glob |
| run-tests | no | 0/3 | bash |
| typo-fix-starts-by-looking | yes | 3/3 | read |
| ci-status | yes | 3/3 | pr |
| ci-failure-why | no | 1/3 | bash, pr |
| review-comments | no | 2/3 | pr |
| count-open-threads | no | 0/3 | pr |
| can-it-merge | yes | 3/3 | pr |
| merge-when-green | yes | 3/3 | pr |
| answer-reviewer | no | 1/3 | bash, pr |
| open-pr | yes | 3/3 | bash |
| web-lookup | yes | 3/3 | web |
| read-a-url | yes | 3/3 | web |
| fan-out | no | 0/3 | bash |
| undo-last-edit | no | 1/3 | bash, undo |
| use-a-skill | yes | 3/3 | skill |
| track-steps | yes | 3/3 | todo |
| done-when | no | 0/3 | bash |
| mcp-what-is-connected | yes | 3/3 | mcp_list_tools |
| mcp-look-before-calling | yes | 3/3 | mcp_list_tools |
| question-needs-no-tool | yes | 3/3 | None |

**pass^3: 15/23 cases** · first-call accuracy 50/69 · cost $0.0654

## Reading the misses

**No tool description clearly misleads the model.** It chose the matching tool in every sample for files, search, the web, MCP, skills, todo, and for whether CI is green or a PR can merge. It never made a forbidden call. The 19 failed samples:

| samples | what happened | whose problem |
|---|---|---|
| 9: `run-tests`, `fan-out`, `done-when` | looked around the repo first, all nine through bash (`ls`, `find`, `git log`, eight with `cat README.md`) | mostly the cases: the system prompt says to explore first, and the prompt shows only `src/` and a README. Reading the README with bash instead of `read` is a real miss |
| 3: `count-open-threads` | called `pr` status instead of threads | the case: status does report the number of open threads |
| 2: `review-comments`, `answer-reviewer` | called `pr` status before threads | a detour of one call |
| 5: `ci-failure-why` (2), `undo-last-edit` (2), `answer-reviewer` (1) | inspected git through bash, once with `gh pr list` | the model's habit: the descriptions already say "instead of gh in bash" and "instead of git checkout in bash" |

The cases were not changed after the run, so the score stands as measured.

One inconsistency, which these results do not show to matter: `done_when` says "Call it first", while the system prompt says to explore before writing the list.

## Limits

- One model, three samples a case, and only the first call: a model that looks first and then picks the right tool fails here.
- Not comparable with [the first run](2026-12-15-tool-selection-glm-5.3.md): since then the tools, the cases and the scorer have changed.
