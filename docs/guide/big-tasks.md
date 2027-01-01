# Big tasks

## A line, or a goal
| You type | lol |
|---|---|
| `why is the checkout slow?`, `rename total to sum` | answers, or does it, and stops. It commits or opens a pull request only when you say so |
| `/goal make the checkout fast` | works until that is true: it plans, tests, ships, and a judge checks before it ends. You can leave |

A big thing can be a plain line too: you then say yourself when to go on. The rest of this page is about goals.

## How to ask
Say what you want to be true, in one line. lol reads the code, the docs, the tests and the open issues to work out the rest.
```
/goal add discount codes to the checkout
/goal make the test suite run in under a minute
/goal move the API from Express to Fastify
```
Write down only what it can't find out:

- **Limits:** "don't touch the database", "keep the public API".
- **How far to go:** "no commit", "no PR", "draft PR", "just the plan". Without such words it goes to a merged pull request if the repo is on GitHub and `gh` is logged in. With another remote it is pushed, without one committed.
- **How you'll know it's done**, if you care: "done when `make bench` is under 200 ms".

`@path/to/file` attaches a file. A picture or another binary file is named, and lol opens it when it needs it.

| Your goal is | lol |
|---|---|
| a question | answers it and changes nothing |
| one pull request | does it, tests it, ships it. More than about ten files: with workers side by side |
| more than that | writes a plan to `docs/plans/`, merges it as its own pull request, then builds it part by part |
| an idea | writes a short spec first, then goes on as for a big task |

To choose yourself: `/planx <goal>` stops after the plan, so you can read it. `/feature <goal>` builds without a separate plan, or builds a plan you give it: `/feature docs/plans/2026/12/17/101-discount-codes/`. After a `/planx`, `/feature` alone builds the plan it wrote. Plain words do the same: "use planx to …", "plan it first".

## The questions come first
What is left open, lol decides, and lists under `Assumed:` in the report. Only when something you alone can settle would change the result (money, an account, a matter of taste) does it ask, before its first change:
```
 ? Before I start: 2 picks (defaults in 60 s)
 ▸ Pay for a coding plan to run workers on GLM?   ▸ no, use the router   yes
   Pricing page style                             ▸ match the docs site   bold landing   plain
   why: workers cost a third
 ←/→ choose · ↑/↓ next pick · Enter accepts all · or type your own · Esc pauses
```
Arrows change a pick, a typed line is your own answer, Enter accepts. The first option is the one it recommends, and what it takes after 60 seconds if you are gone. An answer can raise another screen. Once lol has changed something it never asks again in that run. `lol -p` stops instead of asking ([Scripts](scripts.md#when-it-needs-you)).

## While it works
```
 build ━━━░░░░░░ ── ship ○   ETA 1m–4m · 56.4k tok · ~$0.06 → <$1
⠦ /goal add discount codes and tax pe… · claude-opus-5-5 + glm-5.4 · 1m · 1/3 done · subs 26.5k tok
 ◐ main                 work/claude-opus-5-5[1m]   waiting for 2 agents · 20s     1m  29.9k · 41 t/s
 ● worker:discount.py   work/glm-5.4[200k]         bash make test · 15s          20s  13.3k ·  6 t/s
 ● worker:tax.py        work/glm-5.4[200k]         write test_tax.py             20s  13.2k ·  5 t/s
```
From the top: the stage, with a rough guess of the time left (`?` until lol has seen its pace), what was spent and what it will cost; the task, its models, its clock and its checklist; one row per agent, the main one first, with its model, what it does now and for how long (`bash make test · 3m`), its time, its tokens and the speed of its last reply. Behind a [router](providers.md#pool-your-subscriptions-and-keys) the model's name says who pays, too: `work/sub/claude-opus-5-5` is a subscription, `work/openrouter/…` an account that is billed by the token. In a narrow window the speed goes first, then the provider's name; what each one does stays. An agent from your `.claude/agents/` shows under its own name. The window title shows the state too, and the terminal bell rings when the run is over.

The main agent is the boss: it talks to you, decides and hands out the work. Independent parts go to workers in the background, 4 at a time by default, each on its own files. Say "with 8 agents" for more. Your machine sets the most it can take, 6 to 32, and `lol --width 3` sets your own cap. The plan goes to the strongest model, the workers to a cheaper one ([who runs on what](models-and-cost.md#who-runs-on-what)).

It also uses what it builds: it runs the program, calls the API, and opens a page it made in your Chrome or Chromium, as a desktop and as a phone.

## Step in, or stop it
You can leave it alone. If you don't want to:

| Do this | To |
|---|---|
| type a line, Enter | add to the task: "no PR, just commit". The agent reads it after its current step; a command that takes longer goes on in the background, so it never has to wait for one. Your line is part of the goal, for the judge too, and wins where it differs |
| `↑` on an empty prompt | take that line back, if it has not been read yet |
| `↑` and `↓` | get back what you typed before, also in earlier sessions of this project, to edit and send again. In a text of several lines they move the cursor first; `↓` past the newest, or Esc, is your draft again |
| Ctrl-R | search what you typed before: type a part of it, Enter takes it |
| Esc | pause. Nothing goes to a model until your next line, which goes on with the same task: "return None instead of 0". After a plain line, Esc just stops it |
| Ctrl-C twice, or `/exit` | leave. `lol -c` goes on later, and so do the clock and the cost |
| `/goal <new task>` | drop a paused task and start another |
| `/effort high` | have it think more from here on, or less: [how much it thinks](models-and-cost.md#how-much-it-thinks) |
| `/status`, Ctrl-S | see how far it is. Every 10 minutes lol prints that by itself |
| `@worker:tax.py <text>` | tell one agent something. Tab completes the name |
| `!git log --oneline` | run a command yourself. The agent sees the output with your next line. One that asks for a password (`!sudo …`) fails at once: run that in another terminal |
| Ctrl-O, Ctrl-T | see the last tool calls, or all agents with their tokens and cost |
| the mouse | select and copy like any text: a sentence that took three rows is one line when you paste it, and code has no extra blanks |

A paused run says so, and waits as long as you like:
```
 ⏸ paused · average of an empty list crashes · your next line continues it, /clear drops it
```

## Read the report
Start with three lines:

1. **`Assumed:`** is where lol guessed. A wrong guess costs you one line: "percent is a fraction, not 0 to 100".
2. **`Deferred:`** is what it did not do, and why.
3. **`failed`, `verified` and `unknown`**, at the very end, are the tests and builds lol saw run. `verified` were green, on the files as they are now; `failed` were red. If neither is there, lol saw nothing of that kind end, whatever the text above says. `unknown` is what needs your second look: a test whose result its own command line hid (one in a loop), a check that is older than the last change, with the files that changed since, or a pull request that lol could not follow.

When you asked for speed, look for `measured`: `python3 report.py 34 s → 0.2 s` is a command that lol timed before its first edit and after its last. It is missing when the difference is one that a busy machine could make too.

The very last line of a finished run says `safe to close`; if a command still runs in the background, a row `running` names it instead, because it ends when you close lol. Your answers to its questions stand under `decided`. A run that ended early starts its last lines with `✗` and the reason; your next line continues it. If lol had to loosen a test or a lint rule, a section `Gate loosened by this run` names the file and line. `Deferred in an earlier report of this run` (or `Warned of …`) is what the last report no longer speaks of: it may well be done, lol cannot tell, so have a look. `Changed, not looked at in a browser` names the pages that no agent opened after it changed them: the tests may be green on a page nobody can read, so open those first. `Database files changed since this run began` names each SQLite file that is not as it was, also one git ignores. If your own data is in it, look at that before you go on: lol cannot tell you which rows changed. The path after `As it was before:` is a copy from before the run, kept for 7 days. To put it back, stop your app, then `rm -f app.sqlite-wal app.sqlite-shm` and `cp <copy> app.sqlite`.

The judge can be wrong, see [the limits](trouble.md#limits-you-will-notice). How a run decides that it is done: [the agent loop](../idea/03-agent-loop.md).
