# Big tasks

## How to ask
Say what you want to be true, in one line. lol reads the code, the docs, the tests and the open issues to work out the rest.
```
add discount codes to the checkout
make the test suite run in under a minute
move the API from Express to Fastify
```
Where your line leaves something open, it picks a sensible default and lists it in the report under `Assumed:`. For a bigger goal, if something only you can settle would change the result (money, an account, a matter of taste), it asks before its first change:
```
 ? Before I start: 2 picks (defaults in 60 s)
 ▸ Pay for a coding plan to run workers on GLM?   ▸ no, use the router   yes
   Pricing page style                             ▸ match the docs site   bold landing   plain
   why: workers cost a third
 ←/→ choose · ↑/↓ next pick · Enter accepts all · or type your own · Esc pauses
```
The first option is the one it recommends. Arrows change a pick, a typed line is your own answer, Enter accepts. If you are gone, it takes what is shown after 60 seconds. If an answer raises a new question, another screen follows, still before anything changes. The answers stand under `decided` in the report; once it has changed something it never asks again in that run, and decides instead. Its helpers never ask you: they tell lol, and lol asks. `lol -p` stops instead of asking ([Scripts](scripts.md#when-it-needs-you)). So write down only what it can't find out or guess:

- **Limits:** "don't touch the database", "keep the public API".
- **How far to go:** "no commit", "no PR", "draft PR", "just the plan". Without such words, lol normally takes the work to a merged pull request if the repo has a GitHub remote, else to a commit.
- **How you'll know it's done**, if you care: "done when `make bench` is under 200 ms".

To attach a file, write `@path/to/file`. A long text, such as an error log or a spec, you can paste: it arrives whole, line breaks and all.

## What happens then

| Your line is | lol |
|---|---|
| a question | answers it and changes nothing |
| small | does it, tests it, ships it |
| big | writes a plan to `docs/plans/`, merges it as its own pull request, then builds it part by part |
| an idea | writes a short spec first, then goes on as for a big task |

To choose yourself:

- `/planx <goal>` stops after the plan, so you can read it.
- `/feature <goal>` builds without a separate plan. Give it a plan's directory to build that plan: `/feature docs/plans/2026/12/17/101-discount-codes/`.
- Or say it anywhere in your line: "use planx to …", "like /feature", "plan it first".

The main agent is the boss: it talks to you, decides and hands out the work. Independent parts go to workers in the background, 4 at a time by default, each on its own files; work that fits one agent gets none. A plan goes to the strongest model of your profile, the workers to a cheaper one ([who runs on what](models-and-cost.md#who-runs-on-what)). Say "with 8 agents" for more; the machine sets the most it can take, from 6 to 32, and `lol --width 3` sets your own cap.

What it builds, its prompt tells it to use: run the program, call the API, and open a page it made in your Chrome or Chromium, headless, as a desktop and as a phone, to read its outline and console errors and see a screenshot. Without such a browser it says so, with the line that installs one.

## While it works
```
 build ━━━━━━░░░ ── ship ○   ETA ~1m · 77.3k tok · ~$0.21 → ~<$1
 add discount and ta… · claude-opus-5-5 · 9s · ETA ~1m · 2/3 done · 77.3k tok (subs 19k) · $0.21
 ● worker:discou…   router/gpt-6.2-sol[400k]   write test_discount.py            7s   9.5k · 84 t/s
 ● worker:tax.py    router/gpt-6.2-sol[400k]   write test_tax.py                 7s   9.5k · 79 t/s
```
From the top: the stage with the time left and the cost so far, the task with its checklist, and one row per agent: its name, its model as `provider/model[context window]`, what it does, its time, its tokens and how fast its last reply streamed (yellow under 20 t/s). A narrow terminal drops the action first, then the speed, then time and tokens, then the model. The time left is a rough estimate. Every 10 minutes lol also prints what is done, what it is doing and what comes next; `/status` prints that now. The window title shows the state too, and the terminal bell rings when the run is over.

You can leave it alone. If you want to step in:

| Do this | To |
|---|---|
| type a line, Enter | add to the task. The agent reads it after its current step and answers in a line; your line counts as part of the goal, also for the judge, and wins where it differs: "no PR, just commit" |
| `↑` on an empty prompt | take that line back, if it has not been read yet |
| Esc | pause. Your next line goes on with the same task: "return None instead of 0" |
| `@worker:tax.py <text>` | tell one agent something. Tab completes the name |
| `!git log --oneline` | run a command yourself. The agent sees the output with your next line |
| Ctrl-O, Ctrl-T | see the last tool calls, or all agents with their tokens and cost |

A paused run says so, and waits as long as you like. To start something else instead, type `/goal <new task>`.
```
 ⏸ paused · average of an empty list crashes · your next line continues it, /clear drops it
```

## Read the report
Start with three lines:

1. **`Assumed:`** is where lol guessed. A wrong guess costs you one line: "percent is a fraction, not 0 to 100".
2. **`Deferred:`** is what it did not do, and why.
3. **`verified`**, at the very end, lists the tests and builds that really ran after the last edit, with their exit codes. If it is missing, nothing of that kind ran, whatever the text above says.

A run that ended early starts its last lines with `✗` and the reason, and `your next line continues it`. If lol had to loosen a test or a lint rule, the report has a section `Gate loosened by this run` with the file and line.

The judge can be wrong, see [the limits](trouble.md#limits-you-will-notice). How a run decides that it is done: [the agent loop](../idea/03-agent-loop.md).
