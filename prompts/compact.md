Summarise this session so an agent with no memory of it can continue without loss. Keep paths, commands, ids, PR numbers and error strings verbatim (by them that agent greps the messages this replaces), except secrets: replace any key, token or password with `<redacted>`, because the summary is stored and re-sent every turn. Keep the inferred scope, the assumptions and the slice status whole: they are most often lost and costliest to rebuild. When the history starts with an earlier summary, carry its decisions, tried-and-failed entries and user instructions forward whole: it is their only copy, and a run of many compactions loses whatever one drops. Done work is a line each with its proof (a merged PR: its number and what it proved); the plan dir, `status.yml` and `git log` hold the rest. Fragments, one line per item, no narration: the summary is paid for on every later turn. Never drop an item to be short. Output exactly these sections:

## Goal (one line; lol pins the user's own words, the lines they added and the done-when list beside this summary, so leave those out; a conversation has no goal: what they asked last, and what of it is open)
## Scope (in / out) and assumptions (each with the file that suggested it)
## Done-when status (each item: met / not met / deferred, with proof)
## Slices (each: name · file set · owner agent · status · PR)
## Decisions made (and why)
## Files touched
## Works (with the proof: test, command, PR)
## Tried and failed (approach + exact reason, so it is not retried)
## Live state (branch, open PRs, background tasks, running agents and their file sets)
## Next step (exact: file, function, command)
## User instructions still in force (verbatim, including hands-off zones and scope limits)
