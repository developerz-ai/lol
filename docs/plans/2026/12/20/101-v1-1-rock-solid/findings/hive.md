# Findings: the hive: workers that report as they finish

## How it should feel
A long job reports as it goes. Main launches workers, stays reachable, uses each report when it lands, re-aims or adds workers, answers a typed line at once. Most parts exist; these are missing:

| ID | Where | Problem → hint | Test |
|---|---|---|---|
| CO2, DZ6 P2 | `subagents.cpp:1625-1630` | Several foreground `task` calls: main waits for the slowest, and five reports land at once → two or more `task` calls in one reply run in the background; each report wakes main. Cheapest first step: `system.md:92` says several tasks go out with `background: true`. Spec 05 first | the fast report is used before the slow one ends |
| PS14 P2 | `subagents.cpp:547,1118` | A worker without `files_owned` can only read, and nothing says so; its request still offers `bash`, `edit` and `write` (e2e) → the description says it, and the tools it cannot use are not offered | one spawn, right role |
| HV16 P3 | `subagents.cpp:1085`, `mailbox.cpp:161` | A name with a space cannot be mailed → slug it; delete `route_user` (dead) | `@worker:my-dir` |
| new | `subagents.cpp` `task_schema` | Findings retyped by main cost twice → a read-only worker may own one report file (`files_owned: ["docs/plans/…/04-x.md"]`); its final message is a few lines | explore role writes only there |

## Defects
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| HV1 P1 | `session.cpp:577` (seat ui), `worktree.cpp:571-578` | `lol -w` kills the project's setup after 2 min, every time → 30 min and a heavy slot, as the hive does (`worktree.cpp:1397-1423`) | the timeout the setup gets |
| HV2 P2 | `subagents.cpp:1093-1111,1566,1602-1624` | Esc during a spawn leaves a ghost that holds its files until restart → a scope guard until `run_member` takes over | cancel in `limits()`, spawn again |
| HV3 P2 | `subagents.cpp:1322-1350` | The audit blames a worker for main's commits and others' commands → same bytes: skip; another's claim: name its owner | HEAD moves, bytes do not |
| HV4 P2 | `worktree.cpp:495-504,1057,1141` | A worktree name is dead after pruning, or silently joins a merged branch → prune git's record; rename a trashed branch `lol/trash/<secs>-<name>`; merged → a fresh branch | quarantine, then same name |
| HV6 P2 | `worktree.cpp:472`, `session.cpp:594,1149` | Inside `lol -w a`, worktrees nest → the main checkout's root | linked root |
| HV7 P2 | `worktree.cpp:314-334,376-383` | Any comment with "setup" makes a line the setup (`db:reset`) → the command is a setup script, or the comment begins with setup, install, bootstrap | both lines |
| HV5 P2 | `frontmatter.cpp:160-190` | `description: >` reads as ">" and invents fields → block scalars | folded, literal |
| HV8 P2 | `plan_status.cpp:44-53,173,254,470,587-600` | A multi-line proof is appended to `status.yml` every round; escapes and an inline list break it → normalise before comparing; read escapes; convert the list | twice = once |
| HV9 P3 | `ownership.cpp:35-103`, `subagents.cpp:1000,1046` | `files_owned: ["."]` owns nothing → the tree; empty is refused | four claims |
| HV10 P3 | `subagents.cpp:1150,1228-1236,1382` | Mail "delivered" that nobody reads → leave on cancel; append late mail to the report | post while git blocks |
| HV11 P3 | `subagents.cpp:1097-1101,1269-1275,1567` | Members are never dropped → cap 64 idle ones; pin live spill files | 200 spawns |
| HV12 P3 | `glob.cpp:84-101`, `imports.cpp:694` | Brace groups explode → the 256 cap for imports too | 40 groups |
| HV13-15, 17 P3 | `worktree.cpp:1141`, `plan_handover.cpp:33`, `imports.cpp:179,218,661` | delete only `lol/<name>`; the branch's own remote; skip `.claude/worktrees`; symlinked checkouts; `~/.claude.json` over 1 MiB is named | one each |
| PS12 P2 | `staffing.cpp:235` | Auto staff orders a review after every slice → "a risky slice can get" | brief text |
| PS7 P1 | `subagents.cpp` render | Workers have `skill` but no index → render it (template in seat prompts) | golden |
