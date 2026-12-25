# Using lol

Talk to lol as to any coding agent, or give it a goal, big or small, and walk away. These pages say how, and what you find when you come back. New here? [Start](start.md): four steps to a first merged pull request.

## Short answers
| You ask | Answer |
|---|---|
| Which provider and model? | Any provider you have a key for. lol starts on a strong coding model of it; `/model` changes that. [More](models-and-cost.md#which-model) |
| I pay for several plans. Can it use them all? | Yes, behind one address: a router you host moves to the next plan when one hits its limit. [More](providers.md#pool-your-subscriptions-and-keys) |
| What does it cost? | What your provider charges, and no limit unless you set one: `lol --max-cost 5`. Small fixes in one real test cost $0.08 to $0.73. [More](models-and-cost.md#what-a-task-costs) |
| When does it stop? | After a plain line: when it has answered or done it. After `/goal <what>`: when that is done and checked. [More](big-tasks.md#a-line-or-a-goal) |
| What happens when I walk away? | A goal works until a judge finds the task done, through outages and limits. It never asks once it has changed something. [More](long-runs.md) |
| How do I steer it? | Type a line. While it works, it counts as part of the task. [More](big-tasks.md#step-in-or-stop-it) |
| How do I stop it? | Esc. A goal is paused then, and your next line goes on with it. Ctrl-C twice leaves. [More](big-tasks.md#step-in-or-stop-it) |
| How do I go on later? | `lol -c` in the same project, also after a crash or a reboot. [More](sessions.md) |
| I work on several servers. Can I see them all? | Yes, on one page, from the phone too, with a relay you run. [More](web.md) |
| Can it break something? | It has your rights and never asks for permission, and there is [no undo](trouble.md#there-is-no-undo). Commit first. |

## Pages
| Page | Read it to |
|---|---|
| [Start](start.md) | go from the install to a first merged pull request |
| [Big tasks](big-tasks.md) | set a goal, follow it, read the report |
| [When you walk away](long-runs.md) | know what a run does about outages, limits, sleep and restarts |
| [Models and cost](models-and-cost.md) | pick models, see what was spent, set a limit |
| [Providers](providers.md) | connect a router, OpenRouter, z.ai, DeepSeek, Ollama or vLLM |
| [Reviews and CI](reviews-and-ci.md) | know how a pull request gets merged, and when lol stops |
| [Sessions](sessions.md) | go on later, or run several lols at once |
| [All your servers, one page](web.md) | see and steer lol on every server from a browser or a phone |
| [Scripts](scripts.md) | run lol without a terminal |
| [Ready-made scripts](recipes.md) | copy a nightly run, a pull request per issue, a cost report |
| [lol in CI](ci.md) | label an issue and get a pull request, or run any task on GitHub Actions |
| [Project setup](project-setup.md) | give lol your rules, commands, skills and MCP servers |
| [When something goes wrong](trouble.md) | fix an error, find the log, report a bug, update, remove |
| [Upgrading](upgrading.md) | see what a new version changes |

The output on these pages was copied from runs on a small demo project, with a script standing in for the model and for GitHub: your numbers and wording will differ. Why lol works the way it does is in the [design docs](../idea/README.md).
