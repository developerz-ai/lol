# Reviews and CI

lol takes its pull requests to the merge by itself. This needs a GitHub remote and a logged-in `gh`; check with `gh auth status`. Without them, lol pushes the commit to the remote there is, and with no remote it stops at the commit.

## What it does
1. Opens the pull request, ready for review. Its text ends with a folded table, `Checks lol ran`: each command, its result and how long it took, as lol recorded them, not as the model tells it.
2. Waits for CI. No model is called meanwhile.
3. CI is red: reads the failed log, fixes the cause, pushes, waits again. A job that failed through no fault of the change (an outage, a runner that never started) is re-run once instead.
4. Reviewers left comments, people or bots: checks each against the code, fixes it or answers why not, and resolves the thread. Comments on the pull request itself get an answer too.
5. Merges (squash) once every check is green, every thread is resolved and GitHub allows it. Commits of the branch that were never pushed hold the merge back once, by name: the agent pushes them first when they belong to it, else it merges without them. With a merge queue, it hands the pull request over and follows it until it is merged or dropped.
6. Watches what the merge started on the main branch, such as a deploy, and mends it in a new pull request, or reverts, if it turns red. The run waits for that up to 20 minutes.

lol does not wait for a review that has not come, unless GitHub requires one: then [it goes on when it is there](#when-a-review-is-required). What reviewers wrote by the time it merges is fixed or answered first. A change it judges risky it may give to its own review agent.

## When it stops
lol never merges past a red or pending check, an open thread or requested changes, also not with `gh` in its shell, and also not when you tell it to: [that is yours to do](#merge-it-although-it-is-red). It reports the pull request as blocked when:

- a person asked for changes;
- a required check can't be fixed from the code;
- a rule only a person can meet still blocks a green head with every thread resolved (a required approval), and you are not an admin of the repo: the report names the rule. For a review it says that the pull request waits for one, and [lol goes on by itself](#when-a-review-is-required).

**With admin rights, lol merges past that last kind of rule** (`gh pr merge --admin`, pinned to the head it checked), and the report names the rule it merged past ([decision 007](../decisions/007-admin-merge-opt-in.md)). Where an approval must hold, run lol as a user without admin rights on the repo, or give it a token of one ([lol in CI](ci.md)).

Approve or fix what it names, then type a line such as "go on".

## When a review is required
Leave lol open. Its report lists the pull request as `#12 waits for review`, and lol looks at it every few minutes, at no cost: no model is asked until there is news. It goes on by itself when

- somebody approved it, and that is enough for GitHub: lol merges it;
- somebody asked for changes, opened a thread or wrote a comment: lol does it or answers why not, pushes, waits for CI, and then for the next look. What comes together, such as a review with five comments, it takes together, a minute after the last;
- a check turned red or a conflict came up meanwhile: lol mends it.

If a colleague merges or closes the pull request, lol says so in one line and does nothing.

Only people of the repository (its owner, members and collaborators) and review bots get lol to work, never a stranger's comment on a public repository. What you write on GitHub with the login that lol uses is taken for lol's own words: tell it at the prompt instead.

lol waits for seven days, for five pull requests at a time. An Esc while it works holds here as well: it then goes on with your next line. `/clear`, `/resume` and closing lol end the wait, and the row `running` of the report says so; `lol -c` takes it up again. `lol -p` does not wait for a review: it ends with its report.

## Merge it although it is red
lol does not, whoever asks. You can, with a command of your own at the prompt:

```
!gh pr merge 7 --squash
```

A line that starts with `!` runs in your shell and not by the agent. It works while a task runs, too; the agent hears of it, and the report then lists the pull request as merged. When lol refuses a merge that GitHub would take, it names this command. With a conflict, or on a draft, GitHub refuses as well. Where a rule of the branch requires the check, add `--admin`, which needs admin rights on the repo.

In a script with `lol -p` there is no prompt: call `gh pr merge` in the script, after lol.

## A task over two repositories
Name the other repository in the task, with the path of your checkout if you have one: "add the field to the API in ../api and use it here, land both". lol opens, waits for and merges the pull requests of both, each by its own checks. You can also start lol in the folder that holds both. Without a checkout it clones one into its scratch directory. The report lists the other repository's pull requests with its name, since both can have a #7.

The table `Checks lol ran` is for the project you started lol in alone. To merge a red one of the other repository yourself, name it: `!gh pr merge 7 --squash -R owner/name`.

## Keep it on a shorter lead
Say it in the task: "draft PR", "open the PR but don't merge", "no PR". For every task, write the rule into your `CLAUDE.md` or `AGENTS.md`. What must never happen belongs in GitHub's branch protection: a rule in a file is only an instruction to the model.

The exact rules: [contracts § 3b](../idea/15-contracts.md#3b-forge-pr-and-pr_write-built-in-github-via-gh).
