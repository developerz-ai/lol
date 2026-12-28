# Ready-made scripts

Four scripts to copy: a run every night, one that goes on until it is done, a pull request per issue, and what it all cost. They need `jq`; the third one also needs `gh`, logged in. What `lol -p` reads, prints and returns is on [Scripts](scripts.md); on GitHub Actions one line does it: [lol in CI](ci.md).

## What every script does
- **`</dev/null`**: lol reads stdin to its end as part of the task. In a `while read` loop, the first lol would take the rest of the list.
- **`--max-cost`**: there is no limit unless you set one.
- **`-w <name>`**: a worktree of its own, so two runs, or a run and you, do not get in each other's way.
- **`--json` into a file**: the last line is `done`, with the report and the exit code. The file is also what the cost is read from.
- **Exit 4 needs a person.** lol cannot call you: each script below brings the questions to where you look.

## Every night
```bash
#!/usr/bin/env bash
# nightly.sh <project> <task>: one run, in a worktree of its own. Silent when it is done.
cd "$1" || exit
mkdir -p ~/lol-runs
run=~/lol-runs/nightly-$(date +%F)
timeout 4h lol -w "nightly-$(date +%F)" -p --json --max-cost 5 "$2" \
  </dev/null >"$run.jsonl" 2>"$run.err"
code=$?
if [ $code -ne 0 ]; then
  jq -r 'select(.t == "done") | .report' "$run.jsonl"
  tail -n 1 "$run.err" # next: or fix:, the command to run now
fi
exit $code
```
In `crontab -e`:
```
MAILTO=you@example.com
0 2 * * * PATH=$HOME/bin:$HOME/.local/bin:/usr/bin:/bin nightly.sh $HOME/shop "find a flaky test and fix it"
```
cron mails what a job prints, so you hear of a night only when you have something to do. This is the mail of one whose task was "deploy the docs site":
```
Needs input: lol stopped to ask.
1. Which host serves the docs?
   options: GitHub Pages (recommended) · Netlify
   why: the deploy job differs
Answer and go on: lol -p --resume=id:19 --json -w nightly-2026-12-23 --max-cost 5 -- '<answers>'
next: lol -p --resume=id:19 --json -w nightly-2026-12-23 --max-cost 5 -- '<answers>'
```
Answer from the project's directory, with the command it printed; it goes on where it stopped.

- cron does not read your shell's startup file: it needs the `PATH` above, and a key that `lol init` saved instead of one you `export`.
- With `timeout`, a run that hits the bound exits 124. Its report is still written.
- systemd, or a chat instead of mail: replace what stands between `then` and `fi`.

## Until it is done
lol waits out an outage or a limit [by itself](long-runs.md). This script is for what ends lol: after a `kill -9`, a crash or a reboot it goes on with the same run.
```bash
#!/usr/bin/env bash
# until-done.sh <project> <name> <goal>: one run until it ends, through kills, crashes and reboots
cd "$1" || exit
mkdir -p ~/lol-runs
run=~/lol-runs/$2
[ -e "$run.over" ] && exit # it ended before this boot
touch "$run.jsonl" "$run.starts"
while :; do
  if [ "$(wc -l <"$run.starts")" -ge 10 ]; then
    echo "$2: started 10 times and not done. For 10 more: rm $run.starts"
    exit 1
  fi
  date >>"$run.starts"
  id=$(grep -m 1 '"t":"session"' "$run.jsonl" | jq -r .id)
  if [ -n "$id" ]; then what=(--resume="id:$id"); else what=(-- "$3"); fi
  lol -w "$2" -p --json --max-cost 20 "${what[@]}" </dev/null >>"$run.jsonl" 2>>"$run.err"
  code=$?
  [ "$code" -gt 128 ] || break # above 128 a signal killed it; else lol ended by itself
  sleep 60
done
case $code in 0 | 1 | 3 | 4) touch "$run.over" ;; esac # not 2: a key or a model to put right
tail -n 1 "$run.jsonl" | jq -r '.report // empty'
[ "$code" -eq 0 ] || tail -n 1 "$run.err" # next: or fix:, the command to run now
exit "$code"
```
Start it in a terminal that stays open, such as tmux, and add the same line to `crontab -e` for the next boot:
```
MAILTO=you@example.com
@reboot PATH=$HOME/bin:$HOME/.local/bin:/usr/bin:/bin until-done.sh $HOME/shop discounts "add discount codes"
```
It prints nothing until the run is over, then the report, or lol's questions and the command that answers them. After that the line in the crontab does nothing. The next job gets another name.

- **What it can spend**: `--max-cost` counts from zero at each start, so this one can spend ten times $20. Set both numbers.
- **To stop it**, press Ctrl-C, or `kill` lol without the `-9`. To go on after that, or when it has spent its $20: `rm ~/lol-runs/discounts.over` and start it again.
- **After a `fix:` line** (a refused key, a wrong model), do what it says and start it again.
- **To see how far it is**, or to add to its task, put `LOL_LINK=$HOME/.lol/link/discounts` before `until-done.sh` ([Scripts](scripts.md#watch-and-steer-a-run)).

## A pull request per issue
For a server of your own. On GitHub Actions, [the label alone starts lol](ci.md#a-label-becomes-a-pull-request).
```bash
#!/usr/bin/env bash
# issues.sh: a pull request for each open issue with the label "lol"
mkdir -p ~/lol-runs
gh issue list --label lol --json number --jq '.[].number' | while read -r n; do
  run=~/lol-runs/issue-$n.jsonl
  lol -w "issue-$n" -p --json --max-cost 5 "fix issue #$n, in a pull request that closes it" \
    </dev/null >"$run" 2>"$run.err"
  code=$?
  echo "#$n: exit $code"
  if [ $code -eq 4 ]; then # ask on the issue; it is skipped until someone labels it again
    jq -r 'select(.t == "done") | .report' "$run" | gh issue comment "$n" --body-file -
    gh issue edit "$n" --remove-label lol
  fi
done
```
```
$ issues.sh
#7: exit 0
#9: exit 4
https://github.com/me/shop/issues/9#issuecomment-1
https://github.com/me/shop/issues/9
```
Issue 9 now has the question as a comment. Write the answer below it and put the label back: the next run reads both.

Whoever can write in an issue writes a part of the task, and lol runs commands without asking. Label only what you have read ([SECURITY.md](../../SECURITY.md)).

## What it cost
Each `usage` event is one model call: an agent's, the judge's (`judge`), the progress notes' (`pulse`), or lol's own (`lol`: summaries, replies that were cut off). They add up to the cost of the run.
```python
#!/usr/bin/env python3
"""cost.py run.jsonl...: what the runs cost, by who spent it and on which model."""
import json
import sys
from collections import Counter

cost, unpriced = Counter(), Counter()
for path in sys.argv[1:]:
    with open(path, encoding="utf-8") as run:
        for event in map(json.loads, run):
            if event["t"] == "usage":
                who = event["agent"].split(":")[0], event["model"]
                cost[who] += event["cost_usd"] or 0
                unpriced[who] += event["cost_usd"] is None
for (agent, model), usd in cost.most_common():
    print(f"${usd:.4f}  {agent:8} {model}")
print(f"${sum(cost.values()):.4f}  total")
if calls := sum(unpriced.values()):
    print(f"and {calls} calls whose price is unknown")
```
```
$ cost.py ~/lol-runs/*.jsonl
$0.0725  main     work/claude-opus-5-5
$0.0083  judge    work/claude-opus-5-5
$0.0808  total
```

## Go on with a run
A run that is not done has the command that goes on in `done`, as `continue`. In a script, take the session's number instead, and say the limits again:
```bash
id=$(jq -r 'select(.t == "session") | .id' run.jsonl | tail -n 1)
lol -p --json --resume=id:"$id" --max-cost 5 -- "$answers" </dev/null >>run.jsonl
```
After exit 3 leave `-- "$answers"` out. Each process counts its cost from zero, so with `>>` the file still adds up to the whole.
