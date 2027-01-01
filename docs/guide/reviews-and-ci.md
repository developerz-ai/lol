# Reviews and CI

lol takes its pull requests to the merge by itself. This needs a GitHub remote and a logged-in `gh`; check with `gh auth status`. Without them, lol pushes the commit to the remote there is, and with no remote it stops at the commit.

## What it does
1. Opens the pull request, ready for review. Its text ends with a folded table, `Checks lol ran`: each command, its result and how long it took, as lol recorded them, not as the model tells it.
2. Waits for CI. No model is called meanwhile.
3. CI is red: reads the failed log, fixes the cause, pushes, waits again. A job that failed through no fault of the change (an outage, a runner that never started) is re-run once instead.
4. Reviewers left comments, people or bots: checks each against the code, fixes it or answers why not, and resolves the thread. Comments on the pull request itself get an answer too.
5. Merges (squash) once every check is green, every thread is resolved and GitHub allows it. Commits of the branch that were never pushed hold the merge back once, by name: the agent pushes them first when they belong to it, else it merges without them. With a merge queue, it hands the pull request over and follows it until it is merged or dropped.
6. Watches what the merge started on the main branch, such as a deploy, and mends it in a new pull request, or reverts, if it turns red. The run waits for that up to 20 minutes.

lol does not wait for a review that has not come. What reviewers wrote by the time it merges is fixed or answered first. A change it judges risky it may give to its own review agent.

## When it stops
lol never merges past a red or pending check, an open thread or requested changes, also not with `gh` in its shell, unless [you say so](#merge-it-although-it-is-red). It reports the pull request as blocked when:

- a person asked for changes;
- a required check can't be fixed from the code;
- a rule only a person can meet still blocks a green head with every thread resolved (a required approval), and you are not an admin of the repo: the report says `blocked: needs admin` and names the rule.

**With admin rights, lol merges past that last kind of rule** (`gh pr merge --admin`, pinned to the head it checked), and the report names the rule it merged past ([decision 007](../decisions/007-admin-merge-opt-in.md)). Where an approval must hold, run lol as a user without admin rights on the repo, or give it a token of one ([lol in CI](ci.md)).

Approve or fix what it names, then type a line such as "go on".

## Merge it although it is red
Type one of these lines, with the number of the pull request and nothing else:

```
merge #7 although it is red
merge #7 although its review is open
merge #7 although it is red and its review is open
```

lol then merges #7 past that and past nothing else, and the report names all it went past. No other words do it, and neither does such a line inside a longer message, a paste or piped text: lol does not guess about this. When a merge is refused, the refusal spells out the line that fits.

It works at the prompt, while a task runs and as `lol -p "…"`, and holds until you type anything else or press Esc. After `lol -c` you type it again. While nothing is red, checks that still run are waited for. lol cannot type the line itself, nor can a second lol that it starts. A conflict or a draft stays in the way, and where a rule of the branch requires the check, you need admin rights on the repo.

## Keep it on a shorter lead
Say it in the task: "draft PR", "open the PR but don't merge", "no PR". For every task, write the rule into your `CLAUDE.md` or `AGENTS.md`. What must never happen belongs in GitHub's branch protection: a rule in a file is only an instruction to the model.

The exact rules: [contracts § 3b](../idea/15-contracts.md#3b-forge-pr-and-pr_write-built-in-github-via-gh).
