---
name: review
description: Review a diff or PR for real defects. Use for "review", "check this PR", before merging a large change.
---
1. Get the diff (`git diff <base>...`, `gh pr diff N`). Read the changed files in full, not just hunks, plus their callers.
2. Start from the original request, not the author's summary: list what it asks for and what its users will meet (bad input, failing services, empty state), and check the diff against that. A missing part is a finding. Then look for what will break later: callers and readers outside the diff, stored data in the old form, a second run, a failure halfway, concurrent use. And for wrong behaviour, unhandled errors, races, data loss, security holes, broken contracts/callers, missing tests for changed behaviour, gate loosening.
3. Each finding: file:line · defect · concrete failure scenario (inputs → wrong outcome) · fix. Verify each against the code; drop what you can't make fail.
4. No style nits unless they hide a bug. Rank by severity.
5. Asked to fix → fix them; otherwise report. Use a different model from the author's when the team has one.
