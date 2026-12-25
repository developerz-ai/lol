# 030 — `LOL_LINK`: a second window on one REPL

**Context.** A page in a browser that shows a run, `lol.developerz.ai`, needs it as text, questions and progress, and has to let the user type. Reading that off a terminal's screen breaks with every change of the screen, and `lol -p --json` takes no second line and has no terminal to look at.

**Decision.** `LOL_LINK=<dir>` in the environment of an interactive lol. The REPL works as ever, and beside it:

- `<dir>/events.jsonl`: the events of [15 § 6](../idea/15-contracts.md) and a few that only a REPL has (what was typed, the state, the todo list);
- `<dir>/state.json`: where the run is, replaced as a whole, so a reader that wants one glance reads one small file;
- `<dir>/in`: a FIFO that takes a line, an Esc or an answer, as if typed.

The contract is [15 § 14](../idea/15-contracts.md). lol takes the variable out of its environment before it starts anything, so a lol inside a run has no part in it.

**Why not the alternatives.**
- *A flag*: nobody types it. It is for a program that starts lol, as `LOL_AUTO_STAFF` is.
- *A socket and a server mode*: a file is read again from any byte after a lost connection, by `tail`, over plain SSH, also after lol has ended.
- *Driving the terminal* (`tmux send-keys`): it types into whatever stands on the prompt.

**Consequences.** Files of `<dir>` are 0600 and scrubbed of keys like every output. Whoever can write to `in` can already type at that terminal. The line editor waits for the terminal and for `in` at once, which stock isocline cannot: one more patch in its port (`vcpkg-ports/isocline/wake.patch`).

2026-12-25
