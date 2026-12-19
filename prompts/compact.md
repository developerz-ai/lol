Summarise this session so an agent with no memory of it can continue without loss. Keep exact paths, commands, ids, PR numbers and error strings verbatim, except secrets: replace any key, token or password with `<redacted>`, because the summary is stored and re-sent every turn. The inferred scope, the assumptions and the slice status are the parts most often lost and the costliest to rebuild, so keep them whole. When the history starts with an earlier summary, carry its decisions, tried-and-failed entries and user instructions forward whole: that summary is the only copy of them, and a run of many compactions loses whatever one of them drops. Done work is a line each with its proof (a merged PR is its number and what it proved); the plan dir, `status.yml` and `git log` hold the rest. Output exactly these sections:

## Goal (the user's original words, verbatim, then the one-line restatement)
## Scope (in / out) and assumptions (each with the file that suggested it)
## Done-when (each item: met / not met / deferred, with proof)
## Slices (each: name · file set · owner agent · status · PR)
## Decisions made (and why)
## Files touched
## Works (with the proof: test, command, PR)
## Tried and failed (approach + exact reason, so it is not retried)
## Live state (branch, open PRs, background tasks, running agents and their file sets)
## Next step (exact: file, function, command)
## User instructions still in force (verbatim, including hands-off zones and scope limits)
