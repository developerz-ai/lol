# 02 — agent: ownership, cache, reasoning, judge, roles, ladder

Depends on: 01. Owns:
- `src/lol/agent/{loop,judge,subagents,context,run}.*`
- `src/lol/app/{toolbox,staffed_model}.*`
- `src/lol/tools/executor.*`
- `src/lol/provider/request.hpp`
- `prompts/subagent.md`
- `tests/agent_*`

## Steps
1. **Ownership after repair** (bug).
   - Wire `may_write` in `app/toolbox.cpp:85` to `ownership->check_write`. `tools/edit.cpp:179` and `tools/write.cpp:42` already call it.
   - Delete the name-based check at `agent/loop.cpp:424-432`.
   - Have the executor return the repaired name, so that `is_edit_tool()`, the epoch bump and the batch skip-on-failure key on it.
   - Failure-first tests: `Edit`, `str_replace`, `write_file` and `edit{file_path}` on a file the worker does not own are all refused.
2. **Cache key per session.**
   - Give `Request` a separate `agent` identity field.
   - `app/staffed_model.cpp:131-154` reads the new field.
   - `cache_key` = session id + agent name (`agent/loop.cpp:742`; spec `15:34`).
3. **Reasoning.**
   - Set `Request::reasoning` from the catalog's `reasoning` flag (`provider/catalog.cpp:125,340`). Effort per role: high for judge, plan and review; medium for others.
   - Gate: `evals/tool_selection.py` and `evals/early.py` A/B on glm-5.1, from the plan's eval budget (overview § Preflight: $5 for this slice). Ship if the score is ≥ and the cost is ≤ 1.3×. Otherwise revert and leave the spec saying "not requested".
4. **Judge clamp.** `judge.cpp:763` uses `reply_room(limits, 8192)`, as the compactor does.
5. **Plan role.** `subagents.cpp:443-446` denies `pr_write` and writes outside `docs/plans/**` for `plan` (spec `05:27`).
6. **Naming.** Read-only agents are named from their brief's first noun phrase or the `topic` argument, e.g. `explore:auth` (`subagents.cpp:250-271`; spec `05:16`).
7. **Subagent prompt.**
   - Workers get `prompts/subagent.md`, plus the environment block with their own model, instead of `system.md` (`subagents.cpp:466`).
   - Add the doctrine "no git, no worktrees, no copies of the repo" with its why (spec `05:39-40`).
8. **Ladder rung 3.** When a piece exhausts its nudges, re-run that piece once on the staff's strongest model before `deferred`. Other threads go on (`run.cpp`; spec `03:50,53`).
9. **Context at 75 %.** The loop pushes a reminder once per crossing.
10. **`/autocompact off` overflow.** Tell the user plainly: "context full; /compact or /autocompact on". Do not show the provider's 400.

## Tests
- `tests/agent_loop_test.cpp` and `tests/agent_subagents_test.cpp`.
- `ctest -R 'owner|cache_key|reasoning|ladder|agent'`.

## Done when
- The tests above pass, along with `bin/check src/lol/agent src/lol/app/toolbox.cpp`.
- The eval A/B result is committed under `evals/results/`.
