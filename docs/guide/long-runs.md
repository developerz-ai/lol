# When you walk away

Start a big task with `/goal`, leave, come back tomorrow. The run ends when a judge finds the task done, or with a reason you can read. In between it gets through this by itself:

| What happens | What lol does | You do |
|---|---|---|
| the provider is down | waits, asks again, goes on | nothing |
| a usage limit | switches to a [fallback](models-and-cost.md#a-model-that-stands-in-when-one-goes-down), or waits until the time the provider names | nothing |
| a model that declines a request | goes on with one of another maker on the same account ([more](trouble.md#during-a-run)) | nothing |
| a reply is cut off | asks for it again | nothing |
| a key expired | runs the key's command again, if it has one | with a plain key: put in a new one, `lol -c` |
| no credit left (402), and no word on when it is back | ends, with the reason | top up, `lol -c` |
| the laptop slept | goes on when it wakes | nothing |
| a crash, a reboot, a kill | keeps the run in its database | `lol -c` |
| a question only you can answer | asks before its first change, takes its own pick after 60 s | nothing |

`lol -c` goes on from the last finished step, with the same goal and the same list of what must be true at the end. An unfinished run is kept for 14 days ([Sessions](sessions.md)).

## The provider is down
lol tries again a few times over 15 seconds. Then, on a 5xx, a 408, a 429 without a reset time or no connection, the run waits:
```
⏸ waiting for work since 23:49 (503): goes on by itself
▶ work answers again
```
It asks again after 15 s, 30 s, 1, 2 and 4 minutes, then every 5 minutes, and never gives up. Esc ends the wait.

- **Only a provider that has worked is waited for**: one that answered in this lol; one whose model list lol knows, once another provider has answered; or that of an unfinished run you go on with, unless you pick another with `-m`. For any other, the run ends after the quick tries with the host in the error, so a typo in a URL doesn't look like an outage. A 429, or an answer that says when to come back (`retry-after`), is waited out even then: the host did answer.
- **A model with a [fallback](models-and-cost.md#a-model-that-stands-in-when-one-goes-down)** switches to it instead of waiting.
- **Behind a router**, a refusal the router marks as final (every account needs a login) ends the run at once with the router's own message: no wait can cure it ([Providers](providers.md#pool-your-subscriptions-and-keys)).
- **What waiting can't cure ends the run**: a refused key, a bad request, an unknown model, no credit. If the provider says when the credit is back, it is a usage limit (below).

## A usage limit
A limit with a reset time parks the run until then:
```
⏸ work.router/glm-5.4 is out of fuel until tomorrow 00:50 (1h00m): team plan. Goes on by itself
```
It names the model and, behind a [router](providers.md#pool-your-subscriptions-and-keys) that says it, the account. Another account of the router may be free and still not help: it does not serve that model. If you would rather go on now with another one: Esc, `/model <name>`, then type a line.

An agent that works for the main one waits an hour at most. Is its model back later than that, the main agent is told which one is empty and until when, and gives the work to another.

## A reply cut off halfway
Nothing of a cut reply has run, because tools run only from a complete one. lol asks again after 2 s, 10 s, 30 s, 1 and 2 minutes; after the sixth cut in a row it asks for shorter replies (when they were long ones), then the next model of the agent's list, and then again after 10, 30 and 90 minutes. A line you type ends such a wait. Only then does the run end, saying what it tried, and `lol -c` goes on. What a cut reply cost, no provider says: lol estimates it from the bytes, so the cost reads `~$1.23` from then on, and `--max-cost` counts it on the high side.

## A key that expired
A key from a command (`key = "!pass show openrouter"`) is fetched again when the provider answers 401. A new key: the run goes on. The same one, or an error: it ends with the 401.

## Long histories
When a conversation outgrows the model's window, lol sums up the older part, as often as needed. The goal, your own lines, the done-when list, the judge's last gaps and the todo list come back word for word each time, so the run never forgets what "done" means.

## Leave it in a script
`lol -p` waits the same way, without end once its provider has worked: wrap it in `timeout` when you need a bound. The waits are said on stderr, and as events with `--json` ([Scripts](scripts.md#json)).

One case fools it: a provider that answers one certain request with a 5xx every time looks like one that is down, so the run waits. The line that says so names the status.

How it is proven: `bin/soak` runs a run of days in minutes, through outages, cut replies, a usage limit, dozens of summaries and a `kill -9`, and checks that every step ran, that the goal survived, and that memory, open files and `lol.db` stay small. CI does it for every change to the code.
