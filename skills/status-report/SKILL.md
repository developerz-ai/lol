---
name: status-report
description: Tell a busy owner where things stand in 15 lines. Use for "how many PRs left", "status", "all done?", "how's it going".
---
1. Gather: open PRs (number, area, CI, mergeable, review state), merged today, deploy state, plan `status.yml` percent vs merged evidence, running agents/background jobs.
2. Output, no narration:
```
<one line: overall state>
| PR | area | state | CI | next action |
Done:     <merged + verified items>
Running:  <agents/jobs and ETA>
Deferred: <item — reason>
Next:     <ordered>
```
3. ≤ 15 lines. Numbers, not adjectives.
