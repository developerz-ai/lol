# Findings: commands, MCP, the tool surface

## Commands
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| TS4 P1 | `bash.cpp:476-491`, `tasks.cpp:95-108`, `output.cpp:51-71` | A dev server in the background is killed after 2 min, also one that logs the same line for each request: a repeated line is not new output (e2e, 13 requests then dead) → no silence limit in the background unless `silence_ms` is given; the start line says so. 03, 15 § 3 | quiet server lives past the window |
| PR4 P1 | `bash.cpp:480-489`, `tasks.cpp:286`, `output.cpp:266` | Every session's first background task appends to the same `bg_1.log` → `bash/<session>/<id>.log`, `O_EXCL` | two sessions, two logs |
| TS6 P1 | `executor.cpp` `bound()` | Up to ~150k windows a noisy result is replaced whole by a pointer (e2e at 128k: 425 bytes, no assertion) → keep 2 KB head and 8 KB tail, point at the first log; one shrink function with DZ1 | 4,000 debug lines, then the assertion |
| TS10 P1 | `bash.cpp:554` | The prompt promises a wake-up when a command prints something; nothing does it, and a bounded readiness loop is refused with advice that does not fit (`guards/guards.cpp:529`, e2e) → first, no code: `system.md:58` and the refusal name `curl --retry 30 --retry-connrefused` (runs today, e2e). Then `until`: a regex whose first match wakes the agent (+161 B), a new concept to decide on its own | refusal text; reminder text |
| PR6 P2 | `tasks.cpp:118`, `process.cpp:171-176,791-806` | A scan of `/proc` (19 ms) after every command, every 10 ms while killing → `kill(-pgid, 0)` first; scan at most every 100 ms | bench row for `true` |
| PR7 P2 | `process.cpp:854-872` | The user's `GIT_CONFIG_*` is dropped → keep theirs, add lol's after | COUNT 1 → 3 |
| DZ10 P2 | `toolbox.cpp` `only_reads` | Two `git status` run one after the other → a short list of read-only commands without redirects counts as a read | enter/exit order |
| PR10-14 P3 | `process.cpp:94,278`, `tasks.cpp:245,305,372`, `output.cpp:120`, `bash.cpp:478` | signals blocked around fork, as `proc/spawn.cpp` does; kill all groups, then wait once; scope guards for the three raw registrations; clamp `silence_ms`; `ESC ( B`; adopt at the 16-task cap | one each |

## The surface a model meets
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| TS8 P2 | `tool.cpp` `example_of`, `corrected` | `Try:` often shows a call that fails (`Try: grep {}`, e2e); the model still corrects itself from the field list → repair nested items, validate, else print none; name what was dropped | every `Try:` validates and differs |
| TS9 P2 | `tool.cpp` `kToolAliases`, `kArgAliases` | Call shapes models are trained on are refused, one turn each (e2e) → aliases: `MultiEdit`, `WebFetch`, `WebSearch`, `TodoWrite`, `ls`; `run_in_background`, `-i`, `-C`, `head_limit`, `url`, `query`, `skill`, `todos`, `content`, `completed`, `start_line`; `timeout` is dropped with a note. No schema bytes | table |
| TS7 P2 | `toolbox.cpp`, `ToolSet::call` (`agent/toolset.*`, seat loop) | `task` skips repair: `subagent_type: explore` becomes a worker with `bash`, `edit` and `write` instead of the read-only set (e2e) → every local tool goes through repair and validate | that call |
| TS15 P2 | `toolbox.cpp` | `known` and `only_reads` look at the raw name (`toolbox.cpp:17-27,147,158`): a failing `Bash` or `Read` counts as malformed and runs alone; three in a row give the model up, which bites only with a fallback configured → resolve first | three failing `Read`s switch nothing |
| TS16 P2 | schemas | `thinking` has no `type` → every property has one | surface test |

## MCP
| ID | Where | Problem → hint | Test |
|---|---|---|---|
| TS3 P1 | `mcp/gateway.cpp:371`, `manager.hpp:64`, `client.cpp:110` | Pictures count against the 50 KB text cap, so every screenshot is dropped (e2e; the model can still `read` the file when the server names one) → own cap (5 MB), all pictures; a dropped one is saved and named | 213 KB PNG; change `tests/mcp_http_test.cpp:466,497,514` |
| PR9 P2 | `client.cpp:112-115` | Any image type goes on → png, jpeg, gif, webp with valid base64, else a line | svg |
| PR5 P2 | `client.hpp:25`, `client.cpp:168-176` | Servers on protocol 2024-11-05 are refused → accept it on stdio | fake server |
| PR8 P2 | `manager.cpp:729-744` | A server that died while idle fails the next call → dial first when nothing was sent. Changes `tests/mcp_manager_test.cpp:523` | call succeeds on a new pid |
| PR11 P3 | `manager.cpp:400-446,557-559` | Servers close one by one; `list_changed` can spin → together; at most one refresh a second | 4 stubborn servers |

Budgets (`tests/tools_surface_test.cpp`): registry 8,000 → 8,300 B, whole block 11,400 → 11,750 B, for `until`, `look` and the `read` offset.
