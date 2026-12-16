# Reviews and CI

lol takes its pull requests to the merge by itself. This needs a GitHub remote and a logged-in `gh`; check with `gh auth status`. Without them, lol stops at a commit.

## What it does
1. Opens the pull request, ready for review.
2. Waits for CI. No model is called meanwhile.
3. CI is red: reads the failed log, fixes the cause, pushes, waits again.
4. Reviewers left comments, people or bots: checks each against the code, fixes it or answers why not, and resolves the thread.
5. Merges (squash) once every check is green, every thread is resolved and GitHub allows it.

If a bot usually reviews your pull requests, lol waits for its review too, up to 15 minutes after the checks finished.

## When it stops
lol does not merge past your branch rules. It reports the pull request as blocked when:

- a person has to approve it;
- the review bot never came. You can tell lol to merge without that review; it won't do so on its own;
- a required check can't be fixed from the code.

Approve or fix what it names, then type a line such as "go on".

## Keep it on a shorter lead
Say it in the task: "draft PR", "open the PR but don't merge", "no PR". For every task, write the rule into your `CLAUDE.md` or `AGENTS.md`. What must never happen belongs in GitHub's branch protection: a rule in a file is only an instruction to the model.

The exact rules: [contracts § 3b](../idea/15-contracts.md#3b-forge-pr-and-pr_write-built-in-github-via-gh).
