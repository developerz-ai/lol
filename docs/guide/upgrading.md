# Upgrading

```bash
lol update
```
The sections below say what changed; start at the version you have (`lol -v`) and read upwards.

`lol update` checks the release signature, replaces the binary in place and keeps your config, your repos and your sessions. lol also does it by itself when you open it, within the major version you have ([how, and how to turn it off](trouble.md#update)). `lol.db` only moves forward: once a newer lol has opened it, keep using that one or a newer one.

## What stays the same
These only break in a major version (2.0), never in a 1.x update ([decision 014](../decisions/014-v1-stability.md)):

- every flag and exit code of `lol` (`0` done and verified, `1` stopped with a reason, `2` config or provider error, `3` budget exhausted, `4` needs input);
- the `--json` events and their fields; new events and fields may appear, so a script should skip what it does not know;
- the keys of `~/.lol/config.toml`;
- `lol.db`: every 1.x opens what an earlier one wrote;
- the paths under `.claude/` that lol reads.

Free to change in any release: the prompts, the tools the model is given, the screen (status line, panel, messages), and which model a role picks by default. A script that wants a stable surface reads `--json` and the exit code, not the transcript.

## From 1.12 to 1.13
Your config, your sessions, your repos' `.claude/` and `lol.db` are kept, and lol 1.12 gets here by itself.

- **Typing is still.** In a prompt of several rows a key draws its own row; before, every row was written again from the first one down. On the web, a letter that shows before the server has answered no longer drops a little when the real one comes.
- **A rules file that lol does not read is named when it starts**, with the reason and what to do: a `CLAUDE.md`, a role or a skill that links out of the repo, or to a file that was moved. Before, only the model heard of it.
- **When a provider refuses the content, that step ends there.** lol does not hand it to a model of its own choice any more; the models you named yourself in a chain are still asked ([what to do](trouble.md)).
- **[lol on the web](web.md)** opens a file to be read, with line numbers and colours, and its tree has git's colours. The server's processor stands beside its cpu, and memory is red above 85 %.

## From 1.11 to 1.12
Your config, your sessions, your repos' `.claude/` and `lol.db` are kept, and 1.11 can still open that `lol.db`.

- **lol updates itself from here on.** Opened, it looks for a new version at most once a day, installs it and says so; the session you are in goes on with the old one. A new major version, a build of your own and a lol from a package manager stay with you. `LOL_NO_UPDATE_CHECK=1` turns it off ([how](trouble.md#update)). To 1.12 itself you still go by hand, with `lol update`.
- **A model that is out of quota is named, with its account**: `⏸ work.router/glm-5.4 is out of fuel until Dec 31 14:13 (4d20h): team plan`. A worker waits for it an hour at most, then the main agent gives its work to another model. The account's name needs a router that says it.
- **Behind a router an agent's row says who pays**: `work/sub/claude-opus-5-6[1m]` is a subscription, `work/openrouter/deepseek-v4.1-flash[1m]` is billed by the token.
- **A window whose size changes keeps its text**: narrower, wider, or the same terminal on a phone and at the desk again, the prompt and the agents' rows are there once and nothing above them is overwritten.
- **`/model ds` finds DeepSeek**, and a variant such as `:batch` is picked only when you say it.
- **[lol on the web](web.md)** tells you when a goal is done or needs you, also in a terminal where you started lol yourself. It keeps a line that stalls, brings your terminals back after a restart of the server, shows letters at once on a slow line, shows the server's cpu, memory and disk, and opens the files of a folder.

## From 1.10 to 1.11
Your config, your sessions and your repos' `.claude/` are kept.

- **1.10 cannot open `lol.db` any more** once 1.11 has: it stops with `… has schema v7, this lol knows up to v6`. Update every copy of lol that shares your `~/.lol`. A 1.10 that is open at that moment can go on.
- **`↑` has what you typed in earlier sessions**, not only in this one ([Sessions](sessions.md#go-on)). It begins with the lines you type from 1.11 on: an older lol did not keep them apart.
- **The last line of a run says whether you can close lol**: `safe to close`, or a row `running` with the commands in the background that would end with it. The report also names pages that no agent opened in a browser after it changed them, and what is new in lol's scratch directory since the run began, from 100 MB on; lol deletes files there after a week.
- **The screen is calmer.** A reply looks from its first word as it will stand, one blank row parts what lol does from what it says, and in a narrow window every agent's row still says what it does.
- **A terminal that nobody reads does not stop a run**, such as one behind an SSH connection that hangs: what was written meanwhile comes when it is read again.
- **A check that the run broke keeps the run open.** Named by the judge a second time it was let go, and the run ended as done; now it is mended, or the run ends as not proven. One that was red before the run touched anything still holds nobody up.
- **A provider that refuses the content** of a request, not your key, is told as that. lol asks the models you named to stand in, then tries once without the text that was refused ([what to do](trouble.md#during-a-run)).
- **A model that costs more than ten times yours** gets a job only when you name it, a plan marks the job as hard, or a slice failed its check twice; one line says so ([who runs on what](models-and-cost.md#who-runs-on-what)).
- **`lol` without a provider asks for one, then starts.** It used to end with `no provider configured`, as `lol -p` still does. `lol init` says where each provider's key is made, and asks for a name only for a URL of your own or a second account at the same provider.
- **The GitHub action holds lol back on a labelled issue**: the `gh` it runs with refuses to merge, and to read the issue again ([who can start it](ci.md#who-can-start-it)).

## From 1.9 to 1.10
Your config, your sessions and your repos' `.claude/` are kept.

- **OpenRouter answers from its cheapest host.** Until 1.9 it was OpenRouter's own mix of price and speed. To have that back, or the fastest, add `sort = "balanced"` or `"throughput"` to the provider's table in `~/.lol/config.toml`, or [say it for one model](providers.md#openrouter): `/model glm, fastest`.
- **Model names that end in `:floor` or `:nitro`** have their price, context and fallbacks.
- **`LOL_LINK=<dir>`** lets another program follow and steer a lol that runs in a terminal ([Scripts](scripts.md#beside-a-terminal)).
- **[lol on the web](web.md)**: all your servers on one page, from the phone too. New beside the CLI, which does not need it.

## From 1.8 to 1.9
Your config, your sessions and your repos' `.claude/` are kept.

- **`lol connect <url> [profile]`** signs in to a router with one approval in the browser and no other question: `lol connect router.example.com work`. lol opens the browser when there is one, and says until when the key works. `lol init <url>` works as before.
- **Two routers, or a router and any other provider, mix in one task**: "workers gpt from work". Without such words lol stays [in the profile you are on](providers.md#two-orgs-two-routers).
- **`/model` is in groups**: subscriptions, API, free, over all profiles. A router that lol cannot use, for one because its key is missing in this terminal, is in the list with the fix, where it used to be left out.
- **"My claude" is the one you picked** when you name a model in a task, not a newer one of the family; a name that is not quite right ("hy4 flash or something like that") gets the nearest model of the account you named.
- **`/reset` and `/new`** do what `/clear` does.
- **`/effort` has `xhigh` and `max`** for the models that know them. lol never picks those by itself.
- **On a subscription, lol by itself picks only models that are paid for or free**, never one that is billed by the token.
- **A line that starts with `lol connect <address>`** was a prompt before; `lol -- connect …` still is.

## From 1.7 to 1.8
Your config, your sessions and your repos' `.claude/` are kept.

- **A plain line is a message now**, as in Claude Code or Codex: lol answers it or does it, and stops. No judge reads it, nothing is committed or opened as a pull request unless you say so, and it may ask you something at any time.
- **`/goal <what>` is what a plain line was**: it works until a judge finds it done, through to the merge, and goes on by itself after a crash. `/feature` is as before. If you relied on plain words for that, put `/goal` before them, also in `lol "/goal …"`.
- **`lol -p`, `--json` and the GitHub action are unchanged**: exit 0 still means done and verified.
- **`/` shows the commands** as you type, with what each one does.

## From 1.6 to 1.7
Your config, your sessions and your repos' `.claude/` are kept.

- **`lol init <url>` signs you in to a router**: it prints a link and a code, you open the link in any browser, log in to the router and pick what lol may use, and lol fetches its own key. It works over ssh. Any other provider, or a [multi-ai-router](https://github.com/developerz-ai/multi-ai-router) before 2.100, is asked for its key as before. A router that is already configured gets the new key in place of the old one, which is also the cure for a key that is missing or refused ([Providers](providers.md)).
- **`/model` starts with whose accounts there are**, over all your profiles: each subscription with how full it is, each API key with what is left of its budget. Enter opens the models of one, Esc goes back, and typing searches every model at once.
- **`/usage` and `/model` call the vendors by name**: `ChatGPT` where it said `openai-oauth`. Both words find it.
- **A profile you have not used yet shows how its accounts stand** the first time `/model` opens; it used to show nothing until the second.

## From 1.5 to 1.6
Your config, your sessions and your repos' `.claude/` are kept.

- **`/effort`** sets how much the model thinks: a slider from `off` to `high`, or `auto` for lol's own pick. It works in the middle of a run and holds until you leave lol.
- **`/help`** says what every command does, your project's own and the skills too; `/` and Enter does the same.
- **`/model` is a list you can read**: subscriptions, API and free models apart, by source and family, each with its context, price and capability score, and what is left of every account behind a router. Type any words of the name in any order.
- **`/autocompact`** is a slider too. Its default is now 70 % of a window over 500k tokens (it was 60 %).
- **Your line is read at once.** Typed while a test suite runs, it used to wait for the end of it; now the command goes on in the background and the agent reads your line.
- **The main agent has a row**, and every row says what the agent does now and for how long.
- **Your `.claude/agents/` are used without being asked for**, and show under their own names.
- **Copy with the mouse gives back the text**: no line break where the window ended, no blanks before code. A paste of more than three lines is a mark on the prompt, and the agent is told what was pasted and what you wrote.
- **Helpers whose files partly meet both start**: the first keeps the file, the second gets the rest. Before, the second was refused.

## From 1.4 to 1.5
Your config, your sessions and your repos' `.claude/` are kept.

- **`lol use work`** switches to that profile, in every repo, until the next `lol use` or `/model`; `lol use` alone lists the profiles. For whoever works for two orgs with a router each ([an example](providers.md#two-orgs-two-routers)).
- **The main agent picks a model per job.** It knows your profile's models with their capability and price, and gives each subagent the one its job needs, the cheapest that will do first. A model you name in words ("use subagents with glm") is the newest of that name, not an old version the model remembers.
- **`↑` and `↓` walk through what you typed before** in this lol; inside a text of several rows they move the cursor first. `Ctrl-R` searches.
- **install.sh** no longer refuses a `~/.local` that only your own group can write, as Ubuntu makes it.

## From 1.3 to 1.4
Your config, your sessions and your repos' `.claude/` are kept.

- **lol is a GitHub Action**: with `uses: developerz-ai/lol@v1`, an issue that gets the label `lol` becomes a pull request, and so does any task you give it. It replaces the 40-line job that [lol in CI](ci.md) had, which still works.
- **A mistyped command is not a task any more.** `lol` with the one word `modles` or `help` started a run on it; now it exits 2 and names the command. After `-p` or `--`, or with a second word, it is a prompt as before.
- **Errors at the start name the cause**: the variable of a refused key, the proxy, a URL that is no API, the model you likely meant.
- **The closing report says what it does not know.** A check whose line threw its result away (`make test || true`), a merge by a number only the shell knew, a pull request in another repo: they were missing, now they are named, or stand under `unknown`. A red check has a line of its own, `failed`; `verified` holds only what is green on the files as they are. `lol -p` prints these lines on stderr when it is done, and `--json` has them in `done.measured`. It also names a database file that changed during the run, and which of your two caps stopped it.
- **`lol init`** takes a provider's name as well as its number, and asks for the URL again when that is what is wrong.
- **Worktrees of squashed and rebased pull requests are cleaned up, too.** Until now lol took only a branch whose own commits are on the default branch for merged, so one stayed behind for every pull request that was squashed, which is how lol merges. On the first day after the update many can move to `.claude/worktrees/.trash/` at once. The rules are the same: one with work or a file that is found nowhere else stays, and no branch is deleted ([Several lols at once](sessions.md#several-lols-at-once)).
- **A checkout that was cut short** (Ctrl-C during `lol -w` in a big repository) is made anew the next time. Before, the next run worked in it with half of the files missing.

## From 1.2 to 1.3
Your config, your sessions and your repos' `.claude/` are kept.

- **`--json`: the `usage` events add up to the cost of the run.** The judge, summaries, progress notes and replies that were cut off have one now, under `agent` `judge`, `pulse` or `lol`. A script that counted these events to count replies should skip those three. New fields: `cache_write`, and `cost_estimated` where the number is lol's own count.
- **The report covers the whole run**, also when it was stopped and taken up again with `lol -c`: files, tokens, cost, checks and time at work. A run that 1.2 began says that its first part is unknown.
- **`lol -p` says what the run took** when it is over, on stderr: `lol: done · 26s · 104k tok · $0.12`.
- **In a GitHub Actions job** a run that needs a person puts its questions on the job's page, as an error annotation ([lol in CI](ci.md#exit-3-and-4)).
- **`verified` names what changed since**: a check is held against what the files hold now, so a file written by `cat >`, `mv`, a script or a formatter counts, and a commit of the same files does not.
- **A silent command is stopped only when it is idle too**: after 2 minutes without output or work. One that works without printing gets 30 minutes.
- **[Ready-made scripts](recipes.md)**: a run every night, a pull request per issue, a cost report.

## From 1.1 to 1.2
Your config, your sessions and your repos' `.claude/` are kept. Three things can touch what you have set up:

- **1.1 cannot open `lol.db` any more** once 1.2 has: it stops with `… has schema v6, this lol knows up to v5`. Update every copy of lol that shares your `~/.lol`. A 1.1 that is open at that moment can go on.
- **Your project's commands no longer see your provider keys.** That is new for the `!` lines of your command files and for the setup command that `lol -w` runs; the commands of the agent never saw them. If one of them calls a provider itself, give it the key under another name, or in a file it reads.
- **A second lol in the same checkout** is told to make a worktree of its own before its first change, so its work is on a branch under `.claude/worktrees/`, not in your checkout. Both runs say that the other is there. `lol -w <name>` lets you name the worktree yourself.

What is new:

- **The report is the last word.** On the screen, in `lol -p` and in the `done` event stands the same report, whole. What the agent says after it goes below, under `Since then:`. Line breaks stay line breaks, code and diffs have colours.
- **A run that stops tells you how to go on**: `next: lol -p --resume=id:83 …` on stderr, `continue` in the `done` event. One that was cut short reports what lol measured until then ([Scripts](scripts.md#when-it-needs-you)).
- **`verified` says when it is old**: a check that ran before the last edit is marked `before the last change`. A check behind a pipe (`make test | tail`) counts now, with its own exit code. A changed or removed assertion in a test stands under `Gate loosened by this run`.
- **What is not committed is said**: the files a run changed and left uncommitted stand under its report, and so does every server your code talks to now and did not before.
- **Pull requests carry their proof**: a folded table of the checks lol ran, their results and times, as lol recorded them ([Reviews and CI](reviews-and-ci.md)). Comments outside review threads are answered too.
- **The cost is never blank because of one reply**: what no provider counted is estimated, and shown as `~$1.23`.
- **The MCP servers of your other agents** work here too: Codex, opencode, Cursor, Gemini CLI and VS Code, beside Claude Code's ([Project setup](project-setup.md#mcp-servers)).
- **Web search goes on** when DuckDuckGo refuses: other services stand in, those whose key you have first ([Project setup](project-setup.md#web-search)).
- **`lol init`** takes a key that is already in your shell and asks only for the model. Without a choice, lol starts on the newest strong model, never on a mini one.
- **`lol -w <name>`** refuses a name that holds a key, since the branch is named after it. Merged worktrees are moved to `.claude/worktrees/.trash/`; since 1.3 the trash empties itself a day later, and keeps any file that is found nowhere else.
- **An answer to a question** goes back to the model once at most, so a plain question is not judged round after round.

## From 1.0 to 1.1
Your config, your repos' `.claude/` and your sessions are kept. `lol.db` gains columns the first time 1.1 opens it; a 1.0 still running in another window keeps working beside it.

### What you will notice
- **Helpers by default.** For bigger work the main agent hands out up to 4 workers at a time in the background, each on its own files, and stays free to read your lines; small work gets none. Each report comes in as its worker finishes. `--width` caps them, and "with 2 agents" in the task sets the number.
- **Each role on a model fit for it** (auto staff), now on by default: the plan on the strongest model of your profile, workers on a cheaper one, the judge on another family. Your `/model` still runs the main agent. To keep every role on it: "from now on just glm 5.4" ([Models and cost](models-and-cost.md#who-runs-on-what)).
- **Plain words pick the workflow.** "use planx", "like /feature", "plan it first" load that workflow; "with 4 agents" sets how many helpers; "workers on deepseek and gpt" names their models.
- **What you type while it works is part of the goal**: kept through every summary, shown to the judge, and where it differs from the task it wins. Each line gets a one-line answer.
- **Sessions are kept a week**, then the latest 4 per project ([Sessions](sessions.md)). `lol -r 7` opens the 7th; a number after `-r` is never a task.
- **`lol init`**: Enter keeps the key a provider has; `-` means no key; the old file stays as `config.toml.bak` ([all of `lol init`](start.md#all-of-lol-init)).
- **Routers**: every model call carries a session key, so a router keeps each agent on one account and its cache; lol shows the router's pool and ends at once on a refusal the router marks as final ([Providers](providers.md)).
- **Current Claude models on an Anthropic key**: reasoning is asked for in the form each model takes.
- **`lol -p`**: a closed stdout ends the run with exit 141; SIGTERM, SIGINT or SIGHUP stops it like Esc (exit 1, the report still written); provider errors go to stderr; text that is not UTF-8 is made so ([Scripts](scripts.md#exit-codes)).
- **`/feature`, `/planx` and `/goal` are always lol's own.** A repo's `.claude/commands/feature.md` or `planx.md` no longer replaces them: run it as `/lfeature` or `/lplanx` (`l` for local). `/init` no longer writes these files; if 1.0's `/init` wrote them and you never changed them, delete them.
- **Screen**: each agent's name keeps one colour, and Ctrl-L redraws lol's screen.

### What the model can do now
New parameters on the tools it had, no new tools ([decision 009](../decisions/009-few-parameterized-tools.md)):

| Tool | New in 1.1 | Use |
|---|---|---|
| `web` | `look` (`desktop`, `phone`) | open a page in the machine's headless Chrome or Chromium: its outline, console errors, failed requests, then a screenshot ([decision 018](../decisions/018-look-on-web.md)). A page that blocks plain fetches, or builds itself with JavaScript, is read through the same browser. Without Chrome or Chromium it says how to get one: `npx playwright install --with-deps chromium`, as root. A run that has neither root nor a `sudo` without a password goes on without, and its report says nobody has seen the pages |
| `bash` | `until` | start a server or watcher and go on once it prints the line that says it is ready; it keeps running ([decision 019](../decisions/019-until-on-bash.md)) |
| `task` | role `advisor` | rarely: a hard question or a second opinion, to a strong model with no tools; text in, advice out |
| `skill` | `planx`, `feature`, `init` | load lol's own workflow by name, as "use planx" does |

## From 0.1 to 1.0
You do not need to change your config, your repos or your sessions:

- `~/.lol/config.toml` is read as before. A provider named `fallback` still works, but rename it to use [fallbacks](models-and-cost.md#a-model-that-stands-in-when-one-goes-down): 1.0 uses that name for their table (`search` was already taken the same way).
- `~/.lol/lol.db` is upgraded the first time 1.0 opens it. Sessions, usage and the cached model lists stay, and `lol -c` goes on with a 0.1 session.
- Your repos' `.claude/` is read as before.

### A model that stands in when one goes down
In 0.1 a provider that went down stopped the run until it came back. From 1.0 a model can have fallbacks, tried in order when it fails: [Models and cost](models-and-cost.md#a-model-that-stands-in-when-one-goes-down).

### What else is new
- **More pull requests at once**: a big goal can keep several in flight, one per worktree, each with its own worker ([decision 015](../decisions/015-worktree-workers.md)). How many agents run at once is set by the machine (6 to 32) instead of a fixed 6.
- **The model's tools**, without new ones ([decision 009](../decisions/009-few-parameterized-tools.md)): `grep` finds where a symbol is defined and used, `edit` changes every file a glob matches in one call, all or nothing ([decision 013](../decisions/013-multi-file-edit.md)), `read` takes a range of commits.
- Models that can reason are asked to, a cheap one a level more than a strong one: expect somewhat more output tokens per step.
- `ANTHROPIC_AUTH_TOKEN` is sent as `Authorization: Bearer`, as the gateways that hand out such tokens expect.
- Each subcommand has its own help: `lol update -h`, likewise for `init`, `models` and `bug`.

## Something wrong after the update
[When something goes wrong](trouble.md) covers errors and logs. A problem the update caused is a bug: `/bug` writes the report.
