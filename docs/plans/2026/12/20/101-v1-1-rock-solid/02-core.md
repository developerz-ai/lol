# 02 — PR 2: the product, all of `src/`

> Part of [overview.md](overview.md). Depends on: 01. **Hard.** Critical path. 10 seats, one checkout, one big PR.

**Aim:** long runs that end, proof that is true, tools that see, workers that report as they land, ten lols side by side.

**Why one PR:** the seats' files are disjoint but their behaviour is not (loop ↔ hive ↔ tools ↔ session). One branch means one integration, one gate, and no stack to rebase.

**The cost:** review bots skip a PR past about 150 files, so each seat's diff gets a fresh-context review (`cpp-reviewer`) as it lands.

## Waves
1. **Ground** — seat `tests` lands the strict fakes; seats `loop`, `process` and `ui` land the small hooks others asked for in `loop.cpp`, `toolbox.cpp`, `session.cpp`. The coordinator changes the spec lines (03, 05, 07, 15). Nobody builds on sand.
2. **Build** — all seats, P0 → P1 → P2 → P3. A P3 that grows past an hour is dropped and said.
3. **Prove** — fresh agents try to break each area through the real binary, with the findings as their list; the owner fixes. They start with what no sweep reached ([gaps](findings/gaps.md) § Not covered: the interactive paths, a kill inside a compaction, a full disk, two lols in one repo, TSan). Then the long e2e, the soak, the gate.

## Seats
| Seat | Owns | Findings | Strategy |
|---|---|---|---|
| **tests** | `tests/support/**`, `tests/e2e/support/**`, `tests/e2e/{replay,wiring,fake_provider,soak}_test.cpp`, `tests/e2e/fixtures/**`, `tests/fuzz/**` | [tests](findings/tests.md), the test half of CI1 (the `[proc]` tags) and CI12-13 of [devex-ci](findings/devex-ci.md) | A fake must refuse what the vendor refuses. Then replays: each bug here becomes a file, with a ceiling on bytes sent. Then fuzzing |
| **loop** | `src/lol/agent/{loop,run,judge,compact,context,history,commands,user_work,pr_ledger,batch,ask,files,ports,toolset}.*`, `tests/agent_*` (not hive's), `tests/e2e/{feature,ask,batch}_test.cpp` | [agent-loop](findings/agent-loop.md) | Three ideas carry most rows: the user's words are part of the goal · the provider's count is the truth, bytes are the delta · progress is what changed, not what the judge says. Strongest model |
| **provider** | `src/lol/net/**`, `src/lol/provider/**`, `src/lol/app/{model_hub,models,staffed_model,auto_staff}.*`, their tests | [provider-net](findings/provider-net.md), [router](findings/router.md) | Say what the server said, never guess an outage. The router path first: a stable session id per agent and a byte-stable prefix are the cheapest money lol can save |
| **hive** | `src/lol/agent/{subagents,ownership,mailbox,frontmatter,glob,imports,staff,staffing}.*`, `src/lol/app/{worktree,plan_status,plan_handover}.*`, their tests, `tests/e2e/{hive,worktree}_test.cpp` | [hive](findings/hive.md) | Main is never blocked by a worker: background by default, reports one by one. Every claim, slot and mailbox gets an owner object, so Esc anywhere leaves nothing |
| **process** | `src/lol/tools/{process,bash,tasks,output,executor,tool,state,registry,watch,workers}.*`, `src/lol/tools/mcp/**`, `src/lol/proc/**`, `src/lol/app/{toolbox,tool_services}.*`, their tests | [process-mcp-tools](findings/process-mcp-tools.md) | Servers live, prompts fail at once, logs are per session, pictures have their own cap. One repair path for every tool; accept the call shapes models already know |
| **web** | `src/lol/tools/web/**`, `src/lol/app/web_http.*`, their tests, decision 018 | [web](findings/web.md) | Read the whole page or say why not; then `look`, outline before picture |
| **files** | `src/lol/tools/{fs,read,write,edit,edit_match,grep,glob,walk,index,index_git,near,regex_guard,todo*,skill}.*`, their tests | [file-tools](findings/file-tools.md) | Never lose the user's bytes; never claim what was not checked; say what was left out and how to get it |
| **guards** | `src/lol/guards/**`, `src/lol/tools/forge/**`, `src/lol/app/{guard,public_text,tool_facts,run_facts,record_gate,bug_report}.*`, `src/lol/config/scrub.*`, their tests | [guards-forge](findings/guards-forge.md) | One shell tokeniser first: it closes a third of the rows. A table of 100 everyday commands is the spec. For GitHub: ask what is true now, then act |
| **store** | `src/lol/store/**`, `src/lol/config/**` (not `scrub`), `src/lol/update/**`, `src/lol/cli.*`, `src/lol/app/{init,reaper,startup,subcommands,log}.*`, `install.sh`, their tests | [store-config-update](findings/store-config-update.md) | SQLite stays: short locks only, heavy work when alone, busy means wait. Retention by age first. The multi-process stress becomes a `[slow]` test |
| **ui** | `src/main.cpp`, `src/lol/app/{session,repl*,headless,observers,screen_observer,json_events,shell,title,input,pulser,unfinished,run_board}.*`, `src/lol/ui/**`, `vcpkg-ports/isocline/**`, their tests | [session-ui](findings/session-ui.md) | Work per token constant, whatever is open. Every row on screen is known to `Screen`. Every way out (signal, closed pipe, crash) ends clean. Then colour |

[gaps](findings/gaps.md) crosses areas: the coordinator hands each row to the seat that owns the file.

**Split with 03:** everything under `scripts/` is 03's (CI1's `--no-tests=error`, the script that captures a replay). 02 tags the tests and reads replays by hand-made JSON. Whichever PR lands second runs both halves together and is the one that gates them.

## Rules for the hive
- The brief is: the seat's row above + its findings file + who holds what. Seats read the code before trusting a row; a wrong row is struck out in the findings file with the reason.
- A fix in a row is a hint. A better one wins if the row's test still bites.
- A file of another seat: mail its owner the exact change. `session.cpp`, `loop.cpp`, `toolbox.cpp` get the most mail; their owners answer that first.
- Own tests only (`bin/test -L <label>`), one job. No git. The coordinator commits per seat as reports land.
- Strong models on loop, provider, hive, guards; any model on the rest.

**Gate:** `heavy bin/check`, every `bin/ci <leg>`, `bin/soak --steps 2000`, TSan on hive, mcp, tasks, session.

**Done when**
- Every P0 and P1 row is closed with its test; each open P2 and P3 is in the PR body with a reason.
- e2e: one ask, three lines typed mid-run (an addition, a ban, a scope cut), two compactions, four background workers, one on a provider that goes down → `met`, all three honoured, no process, file or lock left.
- 10 writers with random kill -9: 0 lost. 20 steps of one agent: the request prefix is byte-stable, Anthropic and Chat.
- Reverting any fix of 01 turns a test red.
