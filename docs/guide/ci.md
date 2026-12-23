# lol in CI

`lol -p` runs one task to the end without a terminal, so a CI job can run it like any other command. This page is one whole GitHub Actions job; adapt it to your repo, and try it on a test repo first: lol's own CI does not run it.

## The job
`.github/workflows/lol.yml`: you start it by hand from the Actions tab, with the task as its input.
```yaml
name: lol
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
    steps:
      - uses: actions/checkout@v7
        with:
          fetch-depth: 0
          token: ${{ secrets.BOT_GH_TOKEN }}
      - name: Install lol
        run: |
          curl -fsSL https://developerz-ai.github.io/lol/install.sh | sh
          echo "$HOME/.local/bin" >> "$GITHUB_PATH"
      - name: Run lol
        env:
          OPENROUTER_API_KEY: ${{ secrets.OPENROUTER_API_KEY }}
          GH_TOKEN: ${{ secrets.BOT_GH_TOKEN }}
          TASK: ${{ inputs.task }}
        run: |
          git config user.name "lol bot"
          git config user.email "lol-bot@example.com"
          set +e
          lol -p --max-cost 5 "$TASK" </dev/null > report.md
          code=$?
          cat report.md >> "$GITHUB_STEP_SUMMARY"
          case $code in
            0) ;;
            3) echo "::error::lol stopped at --max-cost; the report says how far it got" ;;
            4) ;; # lol wrote its questions as an error on this page itself
            *) echo "::error::lol exited $code" ;;
          esac
          exit $code
```

## Why each line
- **`BOT_GH_TOKEN`**: a token of a bot account (or a GitHub App) with write access to contents and pull requests. lol pushes, opens the pull request, waits for its CI and merges it. With the job's own `GITHUB_TOKEN` instead, the pull request it opens starts no workflow, so its CI never runs and lol waits for checks that never come.
- **Not an admin.** lol merges past a branch rule only a person can meet (a required approval) when the token's user is an admin of the repo ([Reviews and CI](reviews-and-ci.md#when-it-stops)). Where an approval must hold, give it a user without admin rights.
- **`TASK` through `env`**, never `${{ inputs.task }}` inside the script: written there, the text becomes part of the shell script.
- **`</dev/null`**: lol reads stdin to its end, and a runner may never close it.
- **`--max-cost`**: a cap in USD for this command; there is none unless you set one. A run you take up again starts a new count, and lol says on stderr what it cost before. It needs a model with a known price ([Models and cost](models-and-cost.md#set-a-limit)). `--max-turns` caps the main agent's replies instead.
- **`timeout-minutes`**: a provider that goes down after it has answered makes lol wait until it is back, without end. The job's timeout is the bound.
- **The provider key** is a repository secret; any variable from [Start](start.md#give-it-a-key) works, and `lol init` is not needed. For a router or another URL, write `~/.lol/config.toml` in a step before ([Providers](providers.md)).

## Exit 3 and 4
| Exit | Means | Do |
|---|---|---|
| 0 | done and verified | nothing |
| 3 | `--max-cost` or `--max-turns` reached | read the report, then run again with a higher cap |
| 4 | lol stopped to ask: something only you can settle (a key, a service, a choice the repo can't make) | answer in the task and run again |

In a GitHub Actions job lol puts its questions on the job's page itself, as an error annotation, with this line on stderr. So does a run that only you can unblock, such as one whose key was refused:
```
::error title=lol stopped to ask::1. Which host serves the docs?%0A   options: GitHub Pages (recommended) · Netlify%0A   why: the deploy job differs
```

On your own machine, an exit 4 goes on with the command lol prints, your answers in it. A CI runner starts with an empty `~/.lol` each time, so there is no session to continue: run the job again with the answers written into the task ("deploy the docs site to GitHub Pages").

## Before you run it
**Everything the job can reach, the model can use**: lol runs commands without asking. Give the token only the rights the task needs, and think twice before you feed it text that strangers write, such as issues or pull requests from forks ([SECURITY.md](../../SECURITY.md)).
