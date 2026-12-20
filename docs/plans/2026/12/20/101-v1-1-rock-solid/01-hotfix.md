# 01 — PR 1: v1.0.1, today's breakage

> Part of [overview.md](overview.md). Depends on: none. Critical path. 4 seats, one checkout.

**Aim:** a fresh user with any key, on any machine, gets a working first hour. Rows: [findings/urgent.md](findings/urgent.md), plus RT1-RT3 of [findings/router.md](findings/router.md): most runs go through the router, and a refused account or a full context must not hang or end them; and GX1, GX2 of [findings/gaps.md](findings/gaps.md), the rest of FT1.

**Strategy**
- Red first: each row starts as a failing test against the real shape (the vendor's documented 400, a gzipping server, a Latin-1 file). The old tests pinned the wrong shape; that is why the gate was green.
- Fix at the one place all paths cross, not per caller: UTF-8 is made valid at the request encoder, which every text reaches (tool results, `CLAUDE.md`, skills, branch names, prompts), and again where a message is saved; one helper that strips thinking when history changes.
- Smallest fix that holds. Anything that wants a redesign goes to PR 2.

| Seat | Owns | Rows | Model |
|---|---|---|---|
| provider | `src/lol/provider/**`, `src/lol/agent/{compact,loop}.*`, `src/lol/app/model_hub.*`, `src/lol/store/{schema,sessions}.*`, their tests | NP1, NP2, RT1 (the session header), RT2, RT3, GX1 | strongest: subtle, and every Claude user hits it |
| web | `src/lol/app/web_http.*`, `src/lol/tools/web/{chrome,search}.*`, their tests | FT2, FT11 | any |
| tools | `src/lol/tools/{process,executor,output,tasks,edit}.*`, `src/lol/app/{session,json_events,input}.*`, `src/lol/cli.*`, their tests | PR2 (P0, first), FT1, FT3, PR3, GX2, RT1's session half | strong |
| start | `src/lol/store/procs.*`, `src/lol/app/{reaper,init}.*`, `scripts/**`, `bin/{setup,doctor}`, their tests | SC1, SC2, CO4, CO5 | any |

**Order:** all four at once. RT1 is shared: `provider` adds `Request::session_key` and the stored id first and mails `tools`, which sets it per agent in `session.cpp`. Coordinator: `docs/idea/15-contracts.md` § 2 and § 3a first, then the gate, PR, tag.
**Gate:** `heavy bin/check`.
**Done when:** each row's test is on main and was seen red · `lol -p hello` exits 0 against a server with Anthropic's documented rules, and once by hand with a real key · a fresh clone goes green with `bin/setup && bin/test` · `v1.0.1` is published and `lol update` reaches it.
