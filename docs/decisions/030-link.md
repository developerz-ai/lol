# 030 — `LOL_LINK`: a second window on one lol

**Context.** A page in a browser that shows a run needs it as text, questions and progress, and has to let the user type. Reading that off a terminal's screen breaks with every change of the screen, and `lol -p --json` takes no second line and has no terminal to look at.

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

**2026-12-28: `lol -p` has it, too.** The first version ignored the variable there: `--json` was to be enough. It tells, but takes nothing, and it is gone with whoever read stdout. A job of hours that a script, cron or CI started could be neither looked at nor steered: the way out was to stop it and `lol -c`. So the exception goes. No flag, no new file, still `v: 1`; stdout, stderr and the exit codes are what they were, and without the variable nothing is opened and no thread runs.

- *One link, two hosts.* `app/link` knows no prompt and no screen. The REPL's desk sleeps on its descriptor; `app/headless_link` is called on the link's own thread, so a line reaches a run that waits for hours at once.
- *A line belongs to the run at work.* `-p` has one goal, so a line is added to it, and the judge reads it. One that comes while the judge reads makes one more round, also when the verdict was `met`: there is one run, one report and one `measured`, so that exit 0 and a check on `failed` speak for all of it. (At the prompt such a line is the next message.) What comes later still is kept for `lol -c`, or told as `not kept`. Commands and `!cmd` are refused with a `notice`: they need a prompt.
- *It still never asks* ([decision 017](017-ask-at-the-start.md)). A question ends it with exit 4; the state is `blocked`, and `ask` has the command that answers.
- *A signal ends it in order*, which it does not do to a REPL: both files say `stopped`. There is no `bye`, so that its absence means one thing everywhere: lol was taken away, and whoever watches may start it again.
