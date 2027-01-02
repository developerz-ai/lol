# Scripts

`lol -p` runs a task without a terminal: the report on stdout, everything else on stderr, a provider's error too. It never waits for an answer: when it needs one, it stops (exit 4).
```
$ lol -p "average of an empty list crashes" </dev/null
The average of no prices is 0.
…
$ echo $?
0
```

## Input
What you pipe in becomes part of the task:
```bash
git diff | lol -p "review this, change nothing"
```
Text that is not UTF-8 (a Latin-1 file, an old terminal) is made so, each bad byte replaced by `�`, and stderr says so. More than 8 MB is refused: save it to a file and name that in the task. If nothing is piped in, add `</dev/null`. lol reads stdin to its end: in a `while read` loop it would take the rest of the list into its task, and some CI systems never close it. After 3 seconds it tells you what it is waiting for:
```
lol: waiting for stdin to close (its text is part of the prompt); if nothing is piped in, start lol with </dev/null
```

## Progress
On a terminal, `lol -p` prints the status line on stderr every 30 seconds, and a progress pulse every 10 minutes:
```
 average of an empty list crashes · claude-opus-5-5 · 30s · ETA ? · 42.1k tok · $0.07
```
When stderr goes to a pipe or a file, periodic status lines stop, but pulses and diagnostics still go there. `--json` sends progress as `status` and `pulse` events on stdout, with a final `status` even for a short run.

When the run is over, stderr says what lol itself saw of it. The report on stdout is the agent's own word:
```
verified  make test
changed   test_calc.py, calc.py (+7 −2, 2 files)
lol: done · 26s · $0.12 · 104k tok
```
`failed` names a check that is red, `unknown` what lol could not follow ([Read the report](big-tasks.md#read-the-report)).

## Exit codes
| Code | Means |
|---|---|
| 0 | done: the judge accepted the report. The task is finished or the question answered, or the report says why nothing had to change |
| 1 | stopped, the report says why |
| 2 | setup or provider problem: no key, a refused key, wrong model name, a provider that never answered; or a wrong argument. When it is only the judge's key, credit or certificate, the report of the work is on stdout all the same; put it right, and the command under `next:` goes on. A judge with a wrong model name, or one that never answers, ends the run with 1 |
| 3 | `--max-cost` or `--max-turns` reached |
| 4 | needs input: it stopped to ask, the questions are on stdout |
| 141 | whoever read stdout went away (`lol -p … \| head -1`): the run ends quietly |

An empty task without `-c` or `-r` is exit 2. SIGTERM, SIGINT or SIGHUP stops a run like Esc: the report (or the `done` event) is still written, the exit is 1, and `lol -c` goes on with it; a second signal ends lol at once. If nobody reads what lol prints, it gives up on that two seconds after the signal.

A provider that goes down after it has answered makes `lol -p` wait until it is back ([why](long-runs.md#the-provider-is-down)). It says so on stderr, and with `--json` in `wait`, `wait_over` and `restart` events. Wrap lol in `timeout` when a script needs a bound: the exit code is then `timeout`'s 124, and the report is still written.

If a run fails with work left and can continue, lol resumes it up to three times before giving up. Each attempt prints a `resuming it` notice on stderr, also with `--json`. Pauses, caps, questions and provider refusals that need your help are not retried this way.

A script that runs unattended should also set a limit on what it spends:
```
$ lol -p --max-turns 2 "average of an empty list crashes" </dev/null
stopped: --max-turns 2 reached

changed   test_calc.py (+4 −1, 1 file)
so far · 1s · $0.04 · 14.5k tok

Changed, not committed: test_calc.py.
lol: stopped at a budget cap (--max-turns)
next: lol -p --resume=id:12 --max-turns 2
$ echo $?
3
```
The `next:` line, on stderr, is the command that goes on with this run, with the same caps, also when other runs have finished in the project since. With `--json` it is `continue` in the `done` event, too. After exit 2 the lines before it say what is wrong (`lol: …`) and what to do (`fix: …`), with `--json` as without.

## When it needs you
When the task needs something only you have (a key, a service, a decision the repo cannot settle), `lol -p` does not guess. It does and commits what needs no answer, then stops with exit 4 and prints what it needs (a key by its name; lol never asks for its value):
```
$ lol -p "deploy the docs site" </dev/null
Needs input: lol stopped to ask.
1. Which host serves the docs?
   options: GitHub Pages (recommended) · Netlify
   why: the deploy job differs
Answer and go on: lol -p --resume=id:13 -- '<answers>'
lol: stopped · 4s · $0.04 · 8.3k tok
$ echo $?
4
$ lol -p --resume=id:13 -- 'GitHub Pages' </dev/null
```
The last command goes on with the same run, your answers in its context. When stdout is a file or a pipe, stderr ends with that command too, as `next:`. Take the one lol printed: `lol -c` goes on with the newest session, which can be another one by then. Keep the answers in single quotes: inside double quotes your shell would run a `$(…)` or a backtick in them. With `--json` the questions come as an `ask` event before `done`.

What the run had already done stands under the questions, in the report of the `done` event too: its commits, and the files it changed without committing them. Files that only you changed are not named.
```
Committed before the question, not accepted by anyone yet: 308d3a9.
Look at it before you merge.
Changed, not committed: rates.py, tests/fee_test.py.
```
The last line stands under every report, also when the run is done.

## JSON
`lol -p --json` prints one JSON object per line while it works, and ends with `done`:
```
$ lol -p --json "average of an empty list crashes" </dev/null | jq -c 'select(.t=="status" or .t=="judge")'
{"t":"judge","verdict":"met","gaps":[]}
{"t":"status","tokens":56575,"tokens_subs":0,"cost_usd":0.0877635,"eta_s":null,"eta_range_s":null,"prs":[0,0],"progress":[0,0]}
```
```bash
set -o pipefail   # else the exit code is jq's, not lol's
lol -p --json "…" </dev/null | jq -r 'select(.t=="done") | .report'
```
The same event has what lol measured, as data: `measured.verified`, `.failed` and `.unknown` are lists of rows, `.prs` has each pull request with its number, state and URL. This one fails unless a check was green and none was red:
```bash
lol -p --json "…" </dev/null | jq -e 'select(.t=="done") | .measured | (.verified|length) > 0 and .failed == []'
```
For the total cost, take `measured.cost_usd` of `done`, which counts a run from before a resume too, or add up the `usage` lines: there is one per model call, with who it was for (an agent, `judge`, `pulse` for progress notes, `lol` for summaries and replies that were cut off). After a `restart`, drop the agent's text since its previous `usage`: that reply was cut off and is asked for again. All event types: [contracts § 6](../idea/15-contracts.md#6---json-events-one-json-object-per-line-stdout).

## Watch and steer a run
Start lol with `LOL_LINK` and a directory, and you, or a program, can see from anywhere on that machine where it is, and add to its task:
```bash
LOL_LINK=~/.lol/link/shop lol -p --max-cost 20 "add discount codes" </dev/null >report.md
```
In the directory are:

- `state.json`: where it is now, one small file: `jq -r '.state, .goal, .eta_s' ~/.lol/link/shop/state.json`
- `events.jsonl`: everything it does, one JSON object per line: `tail -f` it, over ssh too
- `in`: what you write there is entered, as if typed:
```bash
cd ~/.lol/link/shop
jq -nc --arg text 'no PR, just commit' '{t:"line",$text}' > in   # part of the task from its next step on
echo '{"t":"esc"}' > in                   # stops the run: lol -p ends with exit 1, and lol -c goes on
```
`lol -p` takes words and `@<agent> <words>`, no commands. When it has to ask, it still stops with [exit 4](#when-it-needs-you).

A lol in a terminal has the same link: `tmux new-session -d -s shop 'LOL_LINK=$HOME/.lol/link/shop lol'`. There any line works, also `/goal …`, `/clear`, `!git status` or `/exit`, and an answer to its questions:
```bash
echo '{"t":"answer","picks":[0]}' > in    # when state is "asking": the first option of the one question
```
What somebody has begun to type at the terminal stays there.

Once lol has left, nobody reads `in`, and a write to it waits: look at the last line of `events.jsonl` first, or use `timeout`. One lol per directory at a time. All fields: [contracts § 14](../idea/15-contracts.md#14-the-link-lol_linkdir).

## Whole scripts
[Ready-made scripts](recipes.md): a run every night, one that goes on until it is done, a pull request per issue, a cost report. On GitHub Actions, one step: [lol in CI](ci.md).
