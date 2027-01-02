# Sessions

Everything is saved while lol works. You can close the window and go on later.

## Go on
```bash
lol -c        # the last session in this project
lol -r        # choose one
lol -r 2      # the second in that list
lol --resume=id:83   # exactly session 83, as a stopped run prints it
```
```
 /resume  ❯
 ▸ 1  just now      /goal average of an empty lis…  done · 58.3k tok
   2  2 min ago     /goal add discount codes and…   paused · 7/12 · 1.2M tok · PRs 2/3 · 101-discount-codes
   3  5 min ago     deploy the docs site            stopped: needs input · 7.1k tok
```
Behind the state: how far its todo list got, its tokens and, for an unfinished run, its pull requests (merged / all) and its plan.

Type to search the list: in the whole titles, also where the list shows only their start, and in all you typed in each session. `/resume` does the same inside lol, without the session you are in. A number after `-r` is always a session from that list, never the start of a task.

- A goal that was cut off goes on by itself, from the last finished step. It first checks what has changed in the project since. After a plain line, lol waits for your next one.
- A run that you paused with Esc, that reached a limit you set or that stopped to ask you something waits for your next line.
- A finished one is a conversation you can go on with. lol shows its last report again, so you see where you left off.
- The report at the end covers the whole run, however often it stopped: files, tokens, cost, checks and the time lol worked, without the hours in between. What nobody could keep stands under `unknown`, such as the last moments before a power cut.

**lol keeps every session of the last 7 days, then the latest 4 per project.** A task that was cut off before it was done stays 14 days; a run of `/planx`, `/init` or a command file of your own counts like any other session. Opening lol and leaving without typing keeps nothing. Your code and commits are not touched by any of that.

**Rename or move the project, and its sessions come along.** The next `lol` in the new place says `… was …: its sessions are here now`. When lol is not sure of a session, it leaves it where it is: after a copy, a move to another disk, another name for a directory above the project, or when the session is from before v1.21 and you have not gone on with it since. Where it finds none to go on with, `lol -c` lists the last sessions of directories that are gone, each with the line that goes on with it here:
```
$ lol -c
lol: no session to resume here. Was this directory renamed? These ran in one that is gone:
  lol --resume=id:4  /home/me/shop  /goal add discount codes to the checkout
```
Sessions of a directory that is gone stay for 30 days.

`lol -c` goes on in the directory the session ran in, when it still exists in the same project; else the agent is told where it was and where it is now.

**What you typed is there in the next session.** At the prompt `↑` goes back through your lines in this project, newest first, also those of earlier sessions and of `lol -w`: commands as you typed them, and a long paste as its mark, sent whole again. `Ctrl-R` searches them. Change an old line and send it, or go back with `↓` or Esc: what you had begun to type is still there. A line is kept as long as its session, and a key in it is stored as `«redacted»`.

`/clear` (or `/reset`, or `/new`) starts a new session without leaving lol. Use it for a new topic: the old conversation would cost tokens and distract the model. `/clear` and `/resume` also stop commands and agents that the session you leave still has in the background.

## Several lols at once
Different projects: open as many windows as you like. The window titles show which one is working, done or stuck. Heavy commands such as full test runs and builds wait for each other, also between projects, so they don't slow each other into timeouts.

Same project: give each its own branch and directory.
```bash
lol -w discounts "/goal add discount codes to the checkout"
```
This creates the worktree `.claude/worktrees/discounts` on the branch `lol/discounts` and works there:
```
$ git worktree list
/home/me/shop                                  77f806e [main]
/home/me/shop/.claude/worktrees/discounts      22e75c6 [lol/discounts]
```
It copies your ignored `.env` files there and runs your project's [setup command](#the-setup-command), if it finds one. Both can take minutes in a large project, so lol says what it is at. The report ends with where the work is. The same name later goes on in the same worktree, and `lol -w discounts -c` continues its session.

### The setup command
A new worktree has what git has, without your installed packages. lol runs one command there, the first that your `CLAUDE.md` names as the setup, or else your `AGENTS.md`. It has to be written in one of these ways:

- a list line that begins with "Setup:", "Setup command:", "Setup script:", "Bootstrap:" or "Install dependencies:", with one command in backticks: ``- Setup: `npm ci` ``;
- a line in a code block under a heading with "commands", "setup" or "install" in it: a program called `setup` or `bootstrap` (`bin/setup`, `make setup`, `npm run setup`), or any command whose comment begins with "setup", "install" or "bootstrap": `npm ci  # install`;
- the only line in the first code block under the heading "Setup".

A block is read when it has no language, or `sh`, `bash`, `shell` or `zsh`; not one of `json` or `console`. The line runs in the shell the block names, and with a `[[` in `bash`; in `sh` when that is not installed. A line that is no plain command is not run: one with a prompt before it (`$ npm ci`), with a `<name>` or `[--option]` to fill in, or that only names a file. In the first and the last way one with a `$` is not run either. When lol finds none, it says so as it makes the worktree, and the agent has to find out by itself.

### Cleaning up
**You need not do it.** Once its pull request is merged (or after two weeks, if nobody ever committed anything in it) and nothing in it could be lost, lol moves the worktree to `.claude/worktrees/.trash/`, and empties that a day later:
- What git has, and what the build makes again, goes. A file that is found nowhere else stays in the trash, and the [log](trouble.md#the-log) names it. The branch is never deleted.
- What your tools make again goes with it: builds of CMake and Cargo, the `node_modules/` of npm, pnpm 10, yarn from 3 on and Bun, a Python virtual environment, caches. Bun needs its `bun.lock` in the commit, its global cache still there and the hoisted layout (workspaces get another one, unless `linker = "hoisted"` is under `[install]` in `bunfig.toml`). A virtual environment needs the exact version of each package in the commit, in `uv.lock` or `requirements.txt` beside it, and one at the same path in your main checkout.
- A worktree with an ignored file that lol cannot tell from one of yours (a note, a patched package, an `export` in `bin/activate`, `dist/`) stays where it is, and the log says which file keeps it. When you want the disk back, look at what is in it (`git -C <worktree> status --ignored`), then `git worktree remove <worktree>`.
- `git worktree lock <worktree>` keeps one whole.

One session can be open only once. A second lol on it stops with `lol: session 1 is live in pid 768`.

## Back up and restore
Everything is in `~/.lol/lol.db`: sessions, what you typed, usage. Close every lol first, as a copy made while one writes can be half old, half new. Then copy all the files that begin with `lol.db`:
```bash
mkdir ~/lol-backup && cp ~/.lol/lol.db* ~/lol-backup/
```
After a lol was killed or the power went, a `lol.db-wal` lies beside it, with the last things saved. **Delete it before you put a backup back**, or its newer pages are written into the older file, which damages it:
```bash
rm -f ~/.lol/lol.db-wal ~/.lol/lol.db-shm && cp ~/lol-backup/lol.db* ~/.lol/
```
With `sqlite3` installed you can copy while lol works: `sqlite3 ~/.lol/lol.db ".backup '$HOME/lol.db.copy'"`. That one is a single file, whole, and newer lols read it too.
