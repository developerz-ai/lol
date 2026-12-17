# 011 — `/bug` and `lol bug`: a report you send yourself

**Context.** A bug report that says "it stopped" cannot be fixed, and the facts that would help (version, exit, lol's own log) sit in `~/.lol`, beside things nobody should post: prompts, code, hosts, keys. The tracker is public.

**Decision.**
- `/bug [what went wrong]` in the REPL and `lol bug [text]` in the shell write one Markdown file to `~/.lol/reports/` and print a prefilled link to a new GitHub issue. The user reads the file, attaches it and submits. lol sends nothing: no telemetry, no upload, no `gh issue create`.
- It is housekeeping, like `/usage`: lol answers it itself, no model sees it, no run starts. [003](003-five-commands.md) counts the commands that do work, and there are still five. The shell form exists because the REPL is no help when lol does not start.
- What goes in is an **allowlist**, not a redactor. A log line is shown only as far as it matches a line lol is known to write, and what was filled into it only as far as it is a number or an error text from a fixed list; the rest is `…`. A blocklist would have to know every private thing in advance. The key scrubber runs over the result as well.
- A test fails when a log line is added to lol without a decision on which of its parts are public.
- No `--with-session`. A conversation is free text: nothing but a person can tell what in it is private, so there is no safe version to offer.

**Consequences.** Some reports hold less than we want, and we ask in the issue. Like every built-in, `/bug` wins over a repo command of that name. `lol bug …` is no longer a prompt: quote it (`lol "bug in the parser"`).

2026-12-16
