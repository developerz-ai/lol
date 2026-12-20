# 09 — Hygiene: the only guards

No brake of lol's asks you anything. The few it has exist to keep **repos** clean, and each one **redirects** (tells the model the right move) instead of asking a human.

## Guards (enforced in the tool layer, not the prompt)
| Guard | Trigger | lol does |
|---|---|---|
| Worktree placement | `git worktree add <path>` outside `<repo>/.claude/worktrees/` | refuse, return the correct command ([06](06-worktrees-and-queues.md)) |
| No secrets in git | `git commit` whose staged diff matches a key shape from `config::kKeyShapes` (OpenAI/Anthropic/OpenRouter, GitHub, GitLab, npm, Stripe, Google, AWS, Slack), a configured key value, a PEM private key with its body, or a newly added `.env` (not `.example/.sample/.template/.dist/.test`); an `…EXAMPLE` key is none | refuse, name the file:line, suggest `.gitignore`. The staged diff (`git diff --cached -U0`; with `-a`, `--include`, `--only` or pathspecs also the working tree's `git diff -U0`, since those take it too) is read as it streams, whatever its size; nothing of it is kept but the hits |
| A commit runs alone | `git commit` in a bash call with any other command (only `cd <dir> &&` before it, or `git -C`), so what is scanned is exactly what is committed | refuse, listing the separate calls to run in order |
| GitHub text never goes through a shell | `gh pr create`; `gh pr edit\|comment\|review` and `gh issue create\|edit\|comment` with inline text, or a title the shell would expand; `gh api … -f body=`: double quotes expand `$(…)`, backticks and variables, pasting local output (home paths, env values) into a public page | refuse, naming the `pr_write` action (`create`, `reply`); text no action covers (a PR edit, a top-level comment, an issue) takes `--body-file` written with the write tool, or `-` with a quoted here-document (other standard input is text lol cannot see). `gh pr edit --add-label`, `gh pr review --approve` and the like run |
| Public text is scanned before it leaves | `pr_write` create (title + body) and reply bodies, and a commit message (`-m` texts, the `-F` file or here-document, never path arguments), checked for secret shapes, `/home/<user>/` or `/Users/<user>/`, and agent scratch paths; a commit command where the shell would expand `$(…)`, backticks, `${…}` or `$NAME` in the message (literal in single quotes: fine), or a `-F` file lol cannot read | refuse with the line number and what was found (never a secret's value) |
| No root clutter | `write` of a scratch-looking file at repo root (`*.log`, `notes*.md`, `test_*.py` one-offs, `out.*`) | write it to `tmp/lol/` instead, tell the model the real path |
| No `git stash` | any `git stash` that changes the stack (`list`, `show` run) | refuse: agents share the checkout; the stash is one global stack |
| The user's uncommitted work | `rm`, `unlink`, `shred`, `git restore`, `git checkout -- <path>` (also `.`, a directory, a glob), `git checkout -f`, `git switch -f`, `git reset --hard`, `git clean`, `git rm`, `git show …:x > x`, `find … -delete` or `-exec rm`, when they hit a file that was modified, staged or untracked before the run's record ([15](15-contracts.md) § 4); also `rm $f`, `rm $(…)` and a plain `xargs rm`, which hide what they hit, or when lol had to give up on the list. `git clean -x` over the checkout: it deletes an ignored `.env` too | refuse, naming the files, also when the judge asked for it. The run's own files go as ever. **The user's words win:** a request that asks for a deletion, a clean-up, a reset or a revert (by the start of such a word in English, German, Spanish or French, also in a line typed meanwhile, until it is taken back; not a name like `delete_user`, nor, in their common forms, a question what something does or a sentence that says not to) lets through what its words name, and all of the user's uncommitted work only when they name their changes or the tree as a whole (`discard my changes`, `reset everything`); a removal word in passing (`clean code`, `a DELETE endpoint`) waives nothing. A loss they asked for is copied to `<scratch>/kept/` first. In other words or languages the refusal names a way that loses nothing: move the file to `<scratch>/kept/`, which the weekly sweep leaves alone |
| No force-push to default branch | `git push -f` / `--force` to `main`/`master`, judged by the branch of the checkout it runs in; `git push --delete main` / `:main` | refuse |
| No gate loosening | diff disables a lint rule, adds `skip`/`only`/`xfail`, lowers a coverage floor | allowed, but the final report gets a **Gate loosened by this run** section with file:line, at most 40 lines, then `… and N more: git diff -U0 shows every one` (a hint: the scan's own diff is `git diff -U0 <record>`, staged and unstaged together, plus the untracked files below, which no plain `git diff` lists). The diff against the run's record is scanned file by file as `git diff -U0` streams it, with no size cap (10 min at most). What was already in the tree when lol read it beside the request (the same line in the same file) is not in it, and files git does not track yet are (up to 1 MiB each, not ignored ones). lol reads that tree again at the record when HEAD moved meanwhile, so what the user loosens while the model thinks can land on either side. When git does not answer before the run, there is no section |
| No poll loops | `bash` with `sleep N` in a loop / `watch`, in the foreground; a background command and a `for` over a written-out list run | advice names `until:"<regex>"`, `background: true` and `curl --retry 30 --retry-connrefused` ([03](03-agent-loop.md)) |

All guards are always on. There is no setting for them.

**What the guards are for.** They catch the mistakes an honest model makes on a normal run: a key file staged with `git add -A`, a `.env` under a directory with a space in its name, a scratch log at the root, a stash in a shared checkout. They are not a security boundary against a model or a user trying to get past them: lol is not a sandbox ([decision 002](../decisions/002-yolo-only.md)). A bypass that needs a deliberately crafted command (shell tricks around `git commit`, rewriting git's diff config, splitting a secret across lines on purpose) is out of scope; a mistake a careful model plausibly makes is a guard bug and gets fixed.

## Cleanup duties (the agent does these, unprompted)
- Scratch, logs, clones, downloads → `./tmp/lol/` (if the repo has `tmp/`), never the root, never `/tmp` of a shared box.
- Delete what the run created and no longer needs: debug prints, temp files, one-off scripts, merged worktrees, merged local branches it made.
- Keep the root lean: tool caches go under `tmp/` (`tmp/.bundle`, `tmp/.cache`), not dotdirs at root.
- Leave docs true: a doc the change falsified is fixed in the same PR.

## Invisible to git without touching your files
On first use in a repo, lol adds `tmp/lol/` and `.claude/worktrees/` to `.git/info/exclude` (repo-local, never committed), so `git status`, `add -A` and stash never see lol's state, with no `.gitignore` diff in your repo. `/init` additionally writes them into `.gitignore` for teammates.

## `/init` adds
`tmp/` and `.claude/worktrees/` to `.gitignore`; an `.editorconfig`; the `AGENTS.md -> CLAUDE.md` symlink.

## Limits
The guard on the user's uncommitted work keeps a model from wiping it by mistake, for anyone who works on beside a run. It reads the command, not what programs do, and only its common forms:
- Not seen: scripts, `make clean`, an overwrite with `>`, `cp`, `mv` or the edit tools; `git apply -R`; a command behind `if`, `timeout` or `sudo -n`, inside `"$(…)"`, or after an apostrophe in a `#` comment; a path relative to a `cd` lol cannot follow (`cd $dir`, `cd -`, `popd`); a glob or `find` into a directory recorded as one entry (past 2,000 files, or a repository inside this one).
- Only the checkout lol works in is covered: not the main one with `lol -w`, nor a worktree you made. Ignored files only from `git clean -x`.
- Refused though harmless: `git reset --hard` with just an untracked file of yours around, and, for a subagent that works on while you ask for something new, deleting what it had made before.

Pattern guards catch the common cases, not every case. Secret detection is a pre-commit backstop, not a scanner.
