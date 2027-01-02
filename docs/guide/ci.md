# lol in CI

`developerz-ai/lol@v1` is lol as a GitHub Action: one step installs it, gives it a task, and puts its report on the job's page. Put a label on an issue, and a pull request that closes it appears.

## A label becomes a pull request
Save this as `.github/workflows/lol.yml` on your default branch:
```yaml
name: lol
on:
  issues:
    types: [labeled]
jobs:
  lol:
    if: github.event.label.name == 'lol'
    runs-on: ubuntu-latest
    timeout-minutes: 120
    concurrency: lol-${{ github.event.issue.number }}
    permissions:
      contents: write
      issues: write
      pull-requests: write
      actions: read
      checks: read
      statuses: read
    steps:
      - uses: developerz-ai/lol@v1
        env:
          OPENROUTER_API_KEY: ${{ secrets.OPENROUTER_API_KEY }}
```
Then, once per repository:
```bash
gh secret set OPENROUTER_API_KEY       # or another provider's key, named in env: above
gh label create lol --description "lol opens a pull request for it"
```
and in Settings → Actions → General, tick **Allow GitHub Actions to create and approve pull requests**.

Now read an issue and give it the label `lol`. You get one of these:
- **A pull request that closes it.** lol leaves it open: you review it, start its checks with **Approve workflows to run**, and merge.
- **A comment that says what lol needs**, and the label is gone. Answer in a comment and put the label back: lol starts again, with your answer. The same happens when it stops for another reason, such as the cost limit.
- **A comment that says it is done**, when nothing had to change.

What lol gets is the issue as it was at the moment you labelled it, and the comments of people with write access. What anybody else wrote under it is left out ([Who can start it](#who-can-start-it)).

`concurrency` keeps it to one run per issue. `timeout-minutes` is the bound on its time: a provider that goes down makes lol wait until it is back.

## A task of your own
Any workflow can give lol a task. This one has a text field in the Actions tab:
```yaml
name: lol task
on:
  workflow_dispatch:
    inputs:
      task:
        description: What lol should do
        required: true
jobs:
  lol:
    runs-on: ubuntu-latest
    timeout-minutes: 120
    permissions:
      contents: write
      pull-requests: write
      actions: read
      checks: read
      statuses: read
    steps:
      - uses: developerz-ai/lol@v1
        with:
          task: ${{ inputs.task }}
        env:
          OPENROUTER_API_KEY: ${{ secrets.OPENROUTER_API_KEY }}
```
The text reaches lol as it is. Quotes, backticks and `$(…)` in it are never run by a shell.

The action checks your repository out by itself. When your project needs more than the runner has (dependencies, a database), do both in steps before it, and it works in your checkout:
```yaml
    steps:
      - uses: actions/checkout@v7
        with:
          fetch-depth: 0
      - run: npm ci
      - uses: developerz-ai/lol@v1
```

## Inputs and outputs
| Input | Default | Is |
|---|---|---|
| `task` | the labelled issue | what lol should do |
| `max-cost` | `5` | the limit in USD, `--max-cost`. It needs a model with a known price ([Models and cost](models-and-cost.md#set-a-limit)); `""` is no limit |
| `model` | lol's pick | the model, `-m`, by any name lol takes |

| Output | Is |
|---|---|
| `exit-code` | how it ended, as below; empty when it was cancelled |
| `pr-url` | the pull request it opened, the last one if several |
| `cost` | what the run cost in USD; empty when the price is unknown |
| `log` | a file with [every event of the run](scripts.md#json), there until the job ends |

What lol reads from the environment on your machine, it reads from `env:` here: the provider's key ([any of the four variables](start.md#give-it-a-key)) and `GH_TOKEN`. A gateway that speaks Anthropic's or OpenAI's API needs its address as well: `ANTHROPIC_BASE_URL` beside `ANTHROPIC_API_KEY` or `ANTHROPIC_AUTH_TOKEN`, `OPENAI_BASE_URL` beside `OPENAI_API_KEY`. For more than that, write `~/.lol/config.toml` in a step before ([Providers](providers.md)).

## Which token
Without `GH_TOKEN`, lol works with the job's own token and the `permissions` you gave it. GitHub then holds back the checks of the pull requests it opens until a person approves them, so lol cannot see them pass and merges nothing.

To let lol fix what its checks find, and merge, give it the token of a bot account or a GitHub App:
```yaml
      - uses: developerz-ai/lol@v1
        env:
          GH_TOKEN: ${{ secrets.BOT_GH_TOKEN }}
```
It needs write access to contents, issues and pull requests, and read access to actions, checks and commit statuses; workflow files need the `workflows` permission too. The job itself then needs `permissions: {}` and nothing more. Commits are in that account's name.

**Not an admin.** lol merges past a branch rule only a person can meet (a required approval) when the token's user is an admin of the repository ([Reviews and CI](reviews-and-ci.md#when-it-stops)). Where an approval must hold, take a user without admin rights.

## Exit 3 and 4
The step ends with lol's own exit code, so the job is red unless lol is done:

| Exit | Means | Do |
|---|---|---|
| 0 | done and verified | review the pull request |
| 1 | stopped, the report says why | read it, run again |
| 2 | no key, a refused key, a wrong model | fix it, run again |
| 3 | `max-cost` reached | the report says how far it got; raise it and run again |
| 4 | lol has a question only you can answer (a key, a service, a choice the repo can't make) | on an issue: answer there and put the label back. Else: write the answer into the task |

Each of them but 0 is an error annotation on the job's page. A runner starts empty each time, so there is no session to continue: the next run starts over, and goes on with a branch or a pull request that the last one left in your repository.

## Who can start it
**lol has no sandbox and no permission prompts.** Whoever writes its task has the token and the key of the job in their hands, and an issue is written by strangers. So:
- **Only someone with write access starts it.** The action asks GitHub about the person behind the event and starts nothing for anybody else. It does not ask where the event itself takes write access (a push, a schedule, `workflow_dispatch`), nor about an app you installed that opens a pull request from a branch of your repository, like Dependabot. A label alone would not do: the triage role can set one, and an issue form can put it on a stranger's own issue.
- **The label approves a text.** lol gets the title and the body out of the event itself, so an edit after the label changes nothing. Each new label approves the text of that moment: look for "edited" before you put it back. This holds as long as you leave `task` out; `${{ github.event.issue.body }}` in the task of a comment's workflow is what the issue says by then.
- **Read what you label**, links and hidden HTML comments (`<!-- -->`, in the issue's source) too. lol is told to work from that text, not to read the issue again, and to leave alone a fork's pull request that says it closes the issue. The `gh` it runs with refuses to read that issue or to merge; that stops a slip, not a model that is set on another way.
- **Give the token only what the task needs**, and the job no other secrets.
- **In a public repository everybody reads along**: the job's log, its page with the report, and lol's comments.

**Never on `pull_request_target`, nor for a pull request from a fork.** The first runs with your secrets on what a stranger wrote; that is how such workflows leak keys. The action refuses both, and a comment on a fork's pull request too, also yours: its author can push other code right after it. For your own branches use `pull_request`.

`@v1` follows lol's releases, and each run checks the signature of the binary it installs. To decide yourself when it changes, name a release's commit instead; that pins the binary too:
```bash
git ls-remote https://github.com/developerz-ai/lol 'v1.13.0^{}'   # uses: developerz-ai/lol@<that commit> # v1.13.0
```

## Elsewhere
GitLab, Jenkins, a cron job: lol is one binary and one command.
```bash
curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
timeout 2h ~/.local/bin/lol -p --max-cost 5 "$TASK" </dev/null >report.md
```
- **`</dev/null`**: lol reads stdin to its end, and some runners never close it.
- **`"$TASK"`** comes from the environment. Never let your CI system paste the text into the script: there it is a part of the script.
- **Git** needs a `user.name`, a `user.email` and the right to push. Pull requests need GitHub and a logged-in `gh`; without them lol pushes its branch.
- Exit codes, `--json` and the command that goes on with a run: [Scripts](scripts.md). Whole scripts, one for a server that watches a label: [Ready-made scripts](recipes.md).
