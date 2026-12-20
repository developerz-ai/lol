# Runs that last for days

Start a big task, walk away, come back tomorrow. lol keeps a run going through what goes wrong
on the way: a provider that is down, a reply cut off halfway, a key that expired, a laptop that
slept, a lol that was killed. This page says what you see when that happens and what you do
(mostly nothing).

## The provider is down
lol tries again at once, a few times over 15 seconds. If the provider still fails (a 5xx, a 408,
a 429 without a reset time, no connection), the run waits for it:

```
⏸ waiting for openrouter since 14:05
```

That shows in the status line and the terminal title; `lol -p` prints it on stderr, `--json`
sends a `wait` event and a `wait_over` when it ends. lol asks again after 15 s, 30 s, 1, 2 and
4 minutes, then every 5 minutes, without a last try. When the provider answers, the run goes on
where it was. Esc ends the wait like any other.

lol waits only for a provider that has worked: one that answered in this lol, or the provider of
an unfinished run you resumed (not a model you switch to with `-m`). A new run against a provider that never answered fails after the quick tries, with the
host in the error, so a typo in a URL doesn't look like an outage. A 429 is the exception: the
host answered, so it is waited out (free tiers send it all the time).

Behind a router, lol shows the router's pool in the status line (`pool 4/5 ready, 1 needs login`),
and a refusal the router marks as final (every account needs a login) ends the run at once with
the router's own message: no wait can cure it ([Providers](providers.md#a-router-in-front-of-many-accounts-multi-ai-router)).

What waiting can't cure ends the run with the reason: a refused key, a bad request, an unknown
model, and no credit (402) unless the provider says when it comes back. Top up, then `lol -c`.

## Out of fuel
A usage limit with a reset time ("session limit · resets 1pm", a 429 with a reset) parks the
run until then: `⏸ resumes 13:00`. One timer, no polling; it goes on by itself.

## A reply cut off halfway
A proxy or the network drops the stream in the middle of a reply. None of that reply's tool
calls has run (tools run only from a complete reply), so lol asks the same request again after
2 s, 10 s, 30 s, 1 and 2 minutes. `--json` sends a `restart` event: drop all of the agent's text since its previous `usage` event,
that is, the whole cut reply. The sixth cut before a complete reply ends the run (outages in
between don't reset the count), since each one costs tokens.

After a cut the shown cost stays blank: what the cut reply cost is unknown. `--max-cost` counts
the most it can have cost.

## A key that ran out
A key from a command (`key = "!pass show openrouter"`) is fetched again when the provider
answers 401. When it prints a new key, the run goes on with it; when it fails or prints the same
key, the run ends with the 401 (the command's error is in the log).

## Sleep, reboot, kill -9
- Waits follow the real clock: a wait the machine slept through is over when it wakes.
- A killed or rebooted lol leaves its run in `lol.db`. `lol -c` (or `/resume`) goes on from the
  last complete step.
- lol keeps every session used in the last 7 days, then the latest 4 per repo (the newest, then
  unfinished runs, then finished ones). A run the judge has not yet found done, left open by a
  crash, stays 14 days on top of those, so `lol -c` finds it after a long weekend.

## Long histories
Compaction runs as often as the window needs. The goal, the done-when list, the judge's last
gaps and the todo list come back word for word each time, so the run never forgets what "done"
means.

The repeat guard (the 3rd identical call gets a reminder, the 8th is refused) starts over when
any agent edits a file, a commit lands, you write, or the history is compacted: an orchestrator
that runs the same check after each worker is not in a loop.

## Limits
- A provider that answers one certain request with a 5xx every time looks like one that is down,
  so the run waits; the line that says it waits names the status.
- `lol -p` against a provider that is down waits without end once that provider has worked (see
  above). Wrap it in `timeout` when a script needs a bound.

How it is proven: `bin/soak` runs a run of days in minutes (a clock 2000 times faster, outages,
cut replies, a usage limit, dozens of compactions, a kill -9 and `lol -c`) and checks that every
step ran (once, but for the one in flight at the kill), that the goal and todo list survived every
compaction, that memory and open files stay flat and that `lol.db` stays small. CI runs it with
300 steps.
