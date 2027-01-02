# When you walk away

Start a big task with `/goal`, leave, come back in two days. The run ends when a judge finds the task done, or with a reason you can read. In between it gets through this by itself:

| What happens | What lol does | You do |
|---|---|---|
| the provider is down | waits, asks again, goes on | nothing |
| a usage limit | switches to a [fallback](models-and-cost.md#a-model-that-stands-in-when-one-goes-down), or waits until the time the provider names | nothing |
| a reply is cut off | asks for it again | nothing |
| a key expired | runs the key's command again, if it has one | with a plain key: put in a new one, `lol -c` |
| no credit left (402), and no word on when it is back | ends, with the reason | top up, `lol -c` |
| the laptop slept | goes on when it wakes | nothing |
| the conversation outgrows the model | [sums up the older part](#long-histories), and can still search it | nothing |
| a merge turns the main branch red | [hears of it and mends it](#many-pull-requests) | nothing |
| a crash, a reboot, a kill, a closed terminal | keeps the run in its database | `lol -c`, or leave it to [a script](recipes.md#until-it-is-done). A task on [the web page](web.md) goes on by itself |
| a question only you can answer | asks before its first change, takes its own pick after 60 s | nothing |

`lol -c` goes on from the last finished step, with the same goal and the same list of what must be true at the end. The line under the prompt goes on where it was, too: how long the run has worked and what the session has cost so far, not just since you came back. `lol -r` lists your runs, each with how far it got. An unfinished one is kept for 14 days ([Sessions](sessions.md)).

Before you leave: on a server, start lol in `tmux`, so that a lost connection does not end it. And lol spends without a limit unless you set one: `lol --max-cost 50`.

## The provider is down
lol tries again a few times over 15 seconds. Then, on a 5xx, a 408, a 429 without a reset time or no connection, the run waits:
```
⏸ waiting for work since 23:49 (503): goes on by itself
▶ work answers again
```
It asks again after 15 s, 30 s, 1, 2 and 4 minutes, then every 5 minutes, and never gives up. Esc ends the wait. A model with a [fallback](models-and-cost.md#a-model-that-stands-in-when-one-goes-down) switches to it instead.

- **Only a provider that has worked is waited for**, so a typo in a URL doesn't look like an outage: one that answered in this lol; one whose model list lol knows, once another provider has answered; or that of an unfinished run you go on with, unless you pick another with `-m`. For any other, the run ends after the quick tries, with the host in the error. A 429, or an answer that says when to come back (`retry-after`), is waited out even then.
- **Behind a router**, a refusal the router marks as final (every account needs a login) ends the run at once with the router's own message: no wait can cure it ([Providers](providers.md#pool-your-subscriptions-and-keys)).
- **A provider that breaks on one request** looks the same at first, a 500 or 502 each time, but no wait helps. After about a minute and a half lol sends the same model one word. If that is answered and your request fails once more, lol asks without the newest tool output, then with the conversation summed up. If neither helps, the provider may only be ill for a while, so lol keeps asking until half an hour after the first failure, and says so: `⏸ work answers other requests, but not this one (500): lol asks again until 14:35, then the run ends`. The end reads `work/glm-5.4: 500 — …; it answers other requests, so this one alone fails`, and `lol -c -m <model>` goes on with another model.
- **A fallback with a problem of its own** (a refused key, no credit, an unknown model) does not end the run: lol waits for your first model, and the line names both, with what to do about the second: `⏸ waiting for work since 23:49 (503; spare/glm-5.4: key refused (401), fix: lol connect https://spare.example/v1): goes on by itself`. Once the fallback works, it takes over.
- **What waiting can't cure ends the run**: a refused key, a bad request, an unknown model, no credit. If the provider says when the credit is back, it is a usage limit (below).

## A usage limit
A limit with a reset time parks the run until then:
```
⏸ work.router/glm-5.4 is out of fuel until tomorrow 00:50 (1h00m): team plan. Goes on by itself; a line you type asks again now
```
It names the model and, behind a [router](providers.md#pool-your-subscriptions-and-keys) that says it, the account. Another account of the router may be free and still not help: it does not serve that model. If you would rather go on now with another one: Esc, `/model <name>`, then type a line.

**You topped up, or the limit is gone for another reason?** Type any line, `go on` will do: lol asks the provider for real once more, and goes on if it may. If it is refused again, it waits until the time it is told then. By itself it asks nobody before the reset.

An agent that works for the main one waits an hour at most. Is its model back later than that, the main agent is told which one is empty and until when, and gives the work to another.

## A reply cut off halfway
Nothing of a cut reply has run, because tools run only from a complete one. lol asks again after 2 s, 10 s, 30 s, 1 and 2 minutes; after the sixth cut in a row it asks for shorter replies (when they were long ones), then the next model of the agent's list, and then again after 10, 30 and 90 minutes. A line you type ends such a wait. Only then does the run end, saying what it tried, and `lol -c` goes on. What a cut reply cost, no provider says: lol estimates it from the bytes, so the cost reads `~$1.23` from then on, and `--max-cost` counts it on the high side.

## A key that expired
A key from a command (`key = "!pass show openrouter"`) is fetched again when the provider answers 401. With a new key lol asks once more. When there is none, or the provider refuses that one too, a fallback takes over, and without one the run ends with the 401.

## Long histories
When a conversation outgrows the model's window, lol sums up the older part, as often as needed. The goal, your own lines, the done-when list, the judge's last gaps and the todo list come back word for word each time, so the run never forgets what "done" means. What a summary replaced can still be searched, also after `lol -c`, so the agent can look before it does something a second time: what was said, each call and its result, the newest 8 MiB of it. Pictures and the model's thinking are not kept.

## Many pull requests
In a run of days, pull request 9 can break what number 1 had working. So:

- **Before a merge**, lol looks for commits of that branch that are only on your machine. It stops once and names them, so that the agent pushes the fix that a reviewer was promised, or leaves out on purpose what is not part of it.
- **After it**, lol watches what the merge started on the main branch, such as a deploy. If it turns red, the agent mends it in a new pull request, or reverts, before it merges the next.
- **At the end**, the agent is sent back once to run old proofs again on the main branch: each test or other command that has seen two or more merges since it passed, unless the project's whole gate has passed after them. The first merge after a proof is as a rule that of the work it proved.

How one pull request gets merged: [Reviews and CI](reviews-and-ci.md).

## Leave it in a script
`lol -p` waits the same way, without end once its provider has worked: wrap it in `timeout` when you need a bound. The waits are said on stderr, and as events with `--json` ([Scripts](scripts.md#json)). You can [look at it and add to its task](scripts.md#watch-and-steer-a-run) while it works, and [until-done.sh](recipes.md#until-it-is-done) starts it again after a crash or a reboot.

A 503 or a 529 to one certain request every time still looks like an outage, as the provider says itself that it has no room: the run waits, and the line that says so names the status.

Every change to lol is tested on a run of days squeezed into minutes: outages, cut replies, a usage limit, dozens of summaries and a `kill -9`.
