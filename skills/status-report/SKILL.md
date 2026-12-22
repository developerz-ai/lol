---
name: status-report
description: Say where things stand, in 15 lines. Use for "status", "how many PRs left", "all done?", "how's it going".
---
1. Look, don't recall: each open PR (`pr`), what merged, the deploy, the plan's `status.yml` against what really merged, agents and commands still running. Why: the user acts on this as fact.
2. Answer in 15 lines at most. The first line is the whole answer for someone who reads no further:
```
<done, or how far and how long: "3 of 5 PRs merged; the last two wait for CI, about 20 min">
| PR | what it does | where it stands | what it needs |
Needs you: <what only the user can settle>
Stuck:     <what · why · what you are doing about it>
Not done:  <item · why>
Next:      <in order>
```
3. Leave out a line with nothing to say. Numbers, not adjectives; plain words, no names you made up on the way; nothing about what goes as planned.
