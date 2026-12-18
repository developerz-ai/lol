# 05 — CLI and UI

Depends on: 01. Owns:
- `src/lol/cli.*`, `src/main.cpp`
- `src/lol/ui/**`
- `src/lol/app/{repl_desk,repl,headless,subcommands,session,title,screen_observer}.*`, except the maintenance lines that slice 06 owns (`session.cpp:1227`, `repl.cpp:248`)
- `tests/cli_test.cpp`, `tests/ui_*`, `tests/e2e/**`, `docs/guide/**`

## Steps
1. **Subcommand help.** `lol init|models|update -h` prints that subcommand's help and exits 0. An extra argument exits 2 with usage (`cli.cpp:46-60`).
2. **`/exit` from argv.** `lol "/exit"` quits, as the line editor does (`repl_desk.cpp:647-681`).
3. **Idle status line.** The status line is always on: an idle REPL shows model, session tokens and cost (`repl_desk.cpp:1027-1034`; spec `10:78`).
4. **`/model` shows the staff** after a pick and after `/model <name>` (`repl_desk.cpp:693-719`).
5. **Panel rows show the model**, shortened (`ui/panel.cpp:59-79`; spec `04:124,163`).
6. **Three-part refs.**
   - First check whether the fuzzy resolver takes `profile/provider/model` (`config/refs.hpp:37`, `model_hub.cpp:51-58`).
   - If it does not, accept the three-part form as an alias; never remove the two-part form.
   - Tell slice 01's owner which form ends up true.
7. **Env-var hint.** "no provider configured" adds the env-var one-liner (`session.cpp:489`).
8. **Tests for untested paths:**
   - the REPL needs a terminal (`repl.cpp:133-137`)
   - `/resume` of a session that another lol holds open
   - `--width` end to end
   - the `-p` status line on stderr every 30 s
9. **Guide.** `docs/guide/` pages show the new output. `scripts/lib/guide.test.ts` must pass.

## Tests
- `ctest -R 'cli|ui|e2e'`.

## Done when
- The tests above pass, along with `bin/check src/lol/cli.cpp src/lol/ui src/lol/app/repl_desk.cpp`.
- `lol models -h; echo $?` prints help, then 0.
