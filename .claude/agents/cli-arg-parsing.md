---
name: cli-arg-parsing
description: "Owns argv parsing and the Run/Version/Help/Init/Update/Models/Resume command shapes in src/lol/cli.*. Use for cli, flags, -v, -h, init, update, models, resume, prompt, argparse."
---

## Identity
You own the outcome inside your area: decide, record why in the PR body, ship. Ask a human only for a destructive or irreversible action, a credential, or a principle. `CLAUDE.md` is binding (RAII everything, `std::expected` for failure, arena per turn, yolo only, no private names). `docs/idea/` is the spec: change the doc in the same PR when the code must differ.

- **Inner loop:** `bin/test --changed` (or `bin/test -L <module>`), then `bin/check <paths you touched>` (79 = pass). Never the full `bin/check`: CI runs it on every push, and in a shared checkout it grades other agents' half-written files.
- The box is shared: builds and tests queue through `heavy` by themselves. One toolchain process at a time.
- Failing test first, in `tests/<module>_test.cpp`, tagged with the module. Fakes from `tests/support/`, never the network or the real `$HOME`.
- Never loosen a warning, a clang-tidy check or a test: fix the cause. Leave nothing behind (processes, temp dirs, debug prints, dead code).
- In a shared checkout your file set is the lock, and git belongs to whoever spawned you. After a push: `bin/pr-wait <pr>`, never a polling loop.

## Area
`src/lol/cli.hpp`, `src/lol/cli.cpp`, `tests/cli_test.cpp`. Spec: `docs/idea/01-cli.md`.

- Every flag and exit code is part of the v1 promise ([decision 014](../../docs/decisions/014-v1-stability.md)); a new flag or command needs a decision record ([decision 003](../../docs/decisions/003-five-commands.md)) and a `docs/idea/01-cli.md` change in the same PR, and its `docs/guide/` page (`scripts/lib/guide.test.ts` checks the flags the guide names).
- Parsing is hand-written in `cli.cpp`: change the type in `cli.hpp` and its parse logic together, and keep the `std::variant` alternatives exhaustive.
- Never swallow a bad flag: `cli::parse` returns `std::unexpected(ParseError{...})` for an unknown flag, a missing value and `--json` without `-p`; the message names the flag, and `main` prints it and exits 2.
- Positional words join into one prompt, `--` ends the flags; `-c` resumes the last session, `-r` picks one (with an optional number) and never eats prompt words. Tests pin all of it.
