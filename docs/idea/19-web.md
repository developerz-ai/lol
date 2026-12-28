# 19 — lol on the web: every server, one page

`lol.developerz.ai` shows every server you work on, what lol does on each, and lets you start, steer and close work from a browser or a phone. It replaces a window per server: one terminal for the agent, one for `htop`, one for `df -h`. [Decision 029](../decisions/029-web-and-relay.md) says why this exists beside "the window is the dashboard" ([18](18-fleet.md)).

## Three parts
| Part | Is | Holds |
|---|---|---|
| **Hub** (`web/apps/web`, `lol.developerz.ai`) | sign-in with GitHub, the pages, the list of a user's relays, push messages | GitHub id, login, name, avatar; relay addresses; push subscriptions. **No key, no server address, no code** |
| **Relay** (`web/packages/relay`, image `ghcr.io/developerz-ai/lol-relay`) | one container a person or a team runs; keeps an SSH connection to each server and speaks one WebSocket to the browser | per member: SSH key, provider keys (both encrypted at rest), the list of servers |
| **Box** (any Linux server with SSH) | where lol works, in tmux, under `~/workspace/<org>/<repo>` | the code, the sessions, `~/.lol/` |

The browser talks to the relay directly, so terminals and agent text never pass the hub. Nothing but lol and tmux is installed on a box: the relay runs its scripts over SSH and leaves no daemon.

## Signing in and trust
- GitHub, no organisations, no roles. A session lasts 90 days from its last use. The numeric GitHub id is the only identity: no mail address is asked for or stored, and the GitHub App has no permission.
- With hCaptcha's keys, a sign-in starts with a check that somebody is a person. Its script runs in a frame without an origin, only after the press, and its hosts stand in the policy of the sign-in page alone. When hCaptcha is away or refuses our keys, sign-in goes on and the log says so: GitHub is what lets a person in. Without the keys nobody is asked.
- The hub signs a short token (Ed25519, 1 hour) naming the GitHub user and **one** relay as audience. A relay checks it against the hub's public key (`/.well-known/jwks.json`) and its own address, so a token given to one relay is refused by every other.
- The hub signs a second kind, the notify token: 90 days, for one user and one relay. It opens nothing on a relay. The relay sends it back with `POST /api/notify` to reach that user's devices, and it is dead as soon as the user takes the relay off their list. A signing key that is replaced therefore stays published for 90 days.
- A relay has a password. Who knows it can join, once; after that the sign-in is enough. The join link, `/deck#/join/<address>~<password>`, carries it in the URL fragment, which no server sees.
- Every place of the page is in the fragment (`/deck#/session/<relay>/<session>`): one static page, kept on the device, and the hub never learns which server or session somebody looks at. The page takes a new release by itself, where it is, once nobody has looked at it for 45 s and no sheet is open; whoever opens it before that has the one from before, once.
- A member sees and reaches **only their own** boxes, sessions, keys and providers. Every request is answered from the member's own rows.

## A relay in one line
```
curl -fsSL https://lol.developerz.ai/relay.sh | sh
```
installs Docker where there is none, starts the container with `--restart unless-stopped` and a volume, and prints the join link. TLS is the container's own, from Let's Encrypt: for `RELAY_HOST`, or without one for the public address under `sslip.io`, else under `nip.io`, else for the bare address (a certificate of six days, renewed by itself); the first that works is kept. Behind an ingress `RELAY_TLS=off` serves plain HTTP.

## A box
Added with an address (`root@203.0.113.7`, several lines at once). The relay signs in with the member's key, or once with a password, which puts the key there and is then forgotten. Then, each step shown and each safe to run again:

| Step | Does |
|---|---|
| system | tmux, git, curl, ripgrep, gh where missing (needs sudo; without it, says so and goes on) |
| memory | swap where there is none, earlyoom, sshd and tmux kept out of the OOM killer's reach |
| lol | installs or updates lol; after that it looks for a new release once a day, by itself. A lol built by hand (`-dev`) stays as it is |
| providers | writes the member's providers into `~/.lol/config.toml`, between two marks, everything else left alone |
| github | `gh` signed in: from another box of the same member, or by a code the page shows |
| workspace | `~/workspace` |

A lost connection comes back by itself, after longer and longer pauses. A server that is away is asked at once when somebody opens the page, and every 20 s while they look; one that cuts the sign-in may be starting up and is asked at most that often, as three failures would lock the relay out. A box counts as online once all its sessions are read, so a page knows when its list is whole; until then the page keeps the sessions it knew, and a relay that starts again throws nobody out of a terminal. A box that is there and says nothing for 90 seconds (out of memory, a disk that hangs) counts as offline too, with that as the reason. What the relay itself runs there (the look at the box, the events of an open session) is begun again each time the server kills it, for as long as the connection is up. While a page is open, one shell waits on each box for the next request, so that this has one way to go and not three, also on a box that was not in view; it goes with the last page. A terminal asks for its screen without waiting for tmux's word that it has attached. The relay's log has a line for each box that is lost or back, with why and how long, and for each page whose connection broke.

## Work
A **session** is a lol or a plain shell in its own tmux window on a socket of its own (`tmux -L lol`), so it outlives the browser, the relay and the network. Two tasks run on a box at a time by default (`limit`): a server is out of CPU and memory long before a model is out of tokens. The next one waits in the box's queue and starts by itself.

- **New task**: box, folder (the ones used here last at once, all of `~/workspace/*/*` latest first, or `org/repo` to clone), what to do. It is a `/goal` unless you say "just a message".
- **Session page**: the agent (its words, its tool calls folded, the questions it asks as buttons, the report at the end) and the terminal are two views of the same lol, both live ([15 § 14](15-contracts.md)). More shells open beside it (§ Terminals).
- **Terminals**: as many as you open, each in a tmux of its own, listed with the box. One is named by the folder it is in now and by the program in front. A split starts in the folder of the one beside it, and no terminal ends with another. `exit` ends it here and there at once, with its exit code; when only the connection is lost it goes on there and comes back. A tmux session of the user's own is shown, typed into, split beside and closed like any other, and closing it always asks: an editor may hang on it. The answer names the one that was there at the question, by when it began: another one that has its name since is left alone, and to leave one with tmux's own key closes nothing. All of a box share its SSH connection; where the server takes no more on one (sshd's `MaxSessions`, ten), the relay opens another, six at most, and then says that the server is full. A member has 32 open at a time.
- **Done**: the report, the pull requests, and two buttons: **New task here** (`/clear`, same folder) and **Close**.
- lol that died with its server (a reboot, the OOM killer) with work left goes on by itself, `lol --resume=id:<n>`, at most three times a day.
- **A terminal is there again after a restart of the server**: the same one in the list, its tab and its split, as a new shell in the folder it was in. Its first line says so, and which program ran in the last: that is not started again, as nobody can know whether it should be. One that was closed or killed before stays gone. A tmux session of the user's own is not begun again; it leaves the list.

## Bird's-eye view
One row per box: CPU, memory, disk, and under it each session with its repo, its goal in a line, how far it is and how long it still takes. Percent is time done of time expected, `elapsed ÷ (elapsed + ETA)`; without an ETA it is the todo list's. **Yellow means it needs you**: a question, a finished run you have not looked at, a blocked one. Nothing else is yellow.

**A push message says the same** when what it is about is in front of nobody: the page is closed, hidden, behind another window, or at another task. The page tells the relay what it shows, as a terminal that was left stays open for a while. The message goes through the hub, so one about a lol in somebody's own terminal says `lol` and the server's name, never the folder: the path of one may name another server. The switch for it is in the sheet a task is started from, for as long as it is off, and in Settings.

**A lol that somebody runs by hand in a terminal counts as well**, `/goal` or not, in one of ours or in a tmux of the user's own. It has no link to the relay; the relay reads the title that lol gives its terminal ([`src/lol/app/title.cpp`](../../src/lol/app/title.cpp)), at every tenth second while the box is in view and every thirtieth else, and shows its state as a task's. How it stood when it was first looked at is news to nobody. Other programs are not told apart from any other: only lol's titles are known.

## The sidebar
On every page from 768 px on, the same at each. It answers "what runs where, and who waits for me" without a click, and starts work in one.

- **Two buttons on top**: new task, new terminal, on the server in view. With no server in view, Terminal uses the only online server or, if there is no single choice, shows a list with what is on each. With a server in view the arrow beside Terminal opens that same picker.
- **Then what waits for a person**, by name. Not on the page of all servers, whose first lines are the same.
- **Then each server**, by name and as a person counts (`box-2` before `box-10`), over all relays: its tasks with the percent or a word, under a task the terminals opened beside it, then its other terminals. There is no order to set by hand: a list one looks something up in has one place for each name. Terminals of one tab stand together, held by a line, in the order of their panes; those that share a tab with their task stand right under it. Each terminal has a cross that closes it from wherever one is. CPU, memory and disk are not there; a server that is away, without access, or whose disk or memory is full **now** says so in two words. A program that was killed an hour ago is no full memory: the server's page tells that, with its time.
- **A row is two lines**: the command, which is what a task was asked to do or the program that runs in a terminal, and under it the folder, `org/repo`. With ten terminals that all run the same agent the folder is what tells them apart, so nothing stands beside it, and one that is too long is cut in its middle: its end says which of several it is. The command is bold where something goes on or waits for a person, and grey at a prompt.
- A server's row has its address small under its name, the same two buttons (always visible when online) and an arrow that folds it. Folded it says in how many something goes on, a task's work or a program in a terminal, and whether one waits, and still shows the one in view: that one is never hidden, and a long list scrolls to it. The sidebar as a whole folds to a rail of icons, which leaves the width to terminals. Both are kept in the browser. The rail keeps a shortcut to each server in the same order, marks the server in view and shows its full name on hover.
- **Keyboard**: up and down walk it, Home and End reach the first and last rows, left and right fold and unfold.
- **On a phone it lies over the page**, as a sheet from the bottom: **Switch** in the bar opens it, and on a task's or terminal's page, which has no bar, the head does, both lines of it, with the count of what waits elsewhere beside the name. It is the same list with the row in view marked and in sight, so any task or terminal is two presses from any other, and three on a server that is folded. No field has the focus, or the keyboard would come up over the list; the search is one press further. Back goes to where one was and never to the sheet. The page of all servers has the same buttons and is folded the same way.

A new terminal opens in the folder of what is in view on that server (where a shell is by now, not where it began), beside the task when that is a task; else at home, also when that folder is gone. A new task has the folder filled in that was used last on that server, before the server has answered.

## Terminals
Each terminal is a tmux session of its own. Which stand side by side is the page's business, kept in the browser: a relay or a server knows nothing of it, and closing one never ends another.

- **Its size is known before it opens.** What draws it makes a letter whole pixels wide, so another number of them fits than was measured without it: that comes first, or every terminal is opened in one size and drawn again in another.
- **Tabs and panes.** A page has tabs, a tab has one pane or several: the agent, lol's own terminal, shells. Splitting puts a new shell to the right of the pane in use, or below it, in the folder that one is in now. A tab is a tree with two halves at each fork: a pane that goes leaves its room to the other half, one line is dragged at a time, and no terminal is drawn anew when its neighbours change. Below 768 px every pane is a tab.
- **A server's own shells** share one page, so going from one to the next costs nothing. Nor does going to another server and back: a shell whose page is left stays attached with its screen, six of them for a quarter of an hour, and they are the first to go when the member has no more to open. lol's own terminal goes with its page: an open one counts as somebody who looks, and no message would say that lol has a question.
- **The head of a server's terminals says how the server does**: cpu with the processor's name, cores, threads and frequency, and memory and disk in percent and in bytes, as one asks "does this build still fit" in bytes. A window under 1280 px has the processor in the tooltip, and the server's own page has it always. They are the machine's, also where the user may use only a part of it. The frequency is the most it runs at; a virtual machine tells only what it runs at now. Above 85 % memory and disk are red, there and on every meter. The red disk says in its tooltip that lol can clean it, and pressed it opens a new task there with that request written: lol lists what can go, and asks before it deletes. Builds of large projects and old worktrees fill a disk long before anybody looks. On a phone only the red disk is there. A server that is away has no numbers. From 1536 px on the server's address stands there too, beside its name.
- **One of many is found by typing**: server, model and relay are the same field, with what tells two alike apart in a second line. A few that fit side by side stay in sight as buttons.
- **A sheet to work in is 640 px wide**, one that only asks is 440 px.
- **A link asks first.** Out of a terminal, or out of what an agent wrote, it shows its whole address in a sheet, to open in a new tab or to copy: its text can say something else, and a click may have been meant for the terminal. Held with Ctrl or Cmd a link in a text is the browser's.
- **Visible controls**: the task header offers close without opening a menu. The terminal strip keeps split right and down and close for the active shell on roomy screens, and opens the shortcut sheet directly. Every tab of a shell has a cross of its own, and the middle button or Delete on it does the same; of a tab with several panes it closes the one used last. Closing running work still asks first.
- **A path is a link** once the server says it is there; it is asked when somebody points or presses, one question at a time. A program that uses the mouse keeps the click; with Shift it opens the path.
- **Keys**, the same everywhere, also inside a terminal, where every other key is the shell's: `Alt+Shift+` with `T` new terminal, `N` new task, `R` split to the right, `D` split down, an arrow to the pane on that side, `+` and `-` for a larger or smaller pane, `X` close, `B` the sidebar, `F` the files, `O` a file by its name. A line between panes takes the focus and the arrow keys as well. Over a sheet that somebody writes in they wait: nothing takes its place.
- **`exit` closes the pane at once**, as Ctrl-D does. The neighbour gets its room and the focus; after the last pane one is where one came from. The code a shell ends with is that of its last command, so after `exit` it is nobody's failure. A shell that was killed right after a command, on a server out of memory for one, was not left: it stays and says so.
- **A shell that ended by itself with an error stays**, with its last screen and the reason, and Enter starts a new one in the same folder. One whose connection was lost says so and comes back by itself; Enter tries now.
- **What is typed before a new terminal is there arrives in it**, and never in the one that had the keys before. Who went on meanwhile, to another place or into a sheet, stays there: the terminal waits in the sidebar, and what was typed for it is let go. Into a connection that was lost nothing is typed: another screen may be there when it is back.
- **On a slow line a letter shows at once**, before the server has echoed it. It is drawn over the terminal, with the pixels the real one will have, and never written into it, and only while four things are so: the last echo took 80 ms or longer, the line began with a prompt, the program has echoed two letters of it where they were expected, and nothing else was written since. So what a program does not echo, a password for one, is not drawn, also when it is typed ahead. The exception is a program that stops its echo in the middle of a line and writes nothing about it: the letters of one trip are drawn then, as no sign of it can be here sooner. vim, less and a tmux of one's own are left alone. An arrow, Tab or a paste ends it until letters come back again. It is what mosh does for this, over the connection there is: a protocol of its own would need a port and a program that no browser has.
- **A letter always has an owner.** An open sheet keeps the keys and its text, whatever ends or arrives behind it. With nothing over the page, a letter goes to the terminal in front, also when nothing has the focus. The page's shortcuts of one letter count only where no terminal is in front, and not within a second of typing.
- Closing one by hand asks while a program runs in it, and after a line went to it until the server was looked at twice: one may run by now.

## Care of the box
Whoever brings a server mostly does not watch it. The relay does:

| Sees | Does |
|---|---|
| disk over 80 % | warns, with what can be freed and how much |
| disk over 90 % | offers to free package caches, dangling images, build cache unused for a week, old browsers, journals and crash dumps; nothing goes by itself yet (`AUTO_CLEAN`). Never a file of a repo, a volume, a tagged image |
| memory | each session runs in a cgroup of its own with a ceiling below the machine's, so a runaway test dies and not the server. A kill by the kernel is told with its time: for six hours when the server was full, for half an hour when a program was at a ceiling of its own or nobody can read why, and never past a restart of the server |
| load | tells it; the queue already keeps a third task away |

## Files, git, code
The page shows results: pull requests, todo list, report. Files are for a look and a small change while an agent works, not for a day's work in an editor.

- **A folder button beside the split buttons**, and `Alt+Shift+F`, on a terminal's page and a task's: a window over the page with the folder the terminal in front is in. Nothing of it is in the sidebar or on a first screen, and its script is loaded when it is opened.
- **The folder is a tree in git's colours**, each folder read when it is opened: a changed file is blue, a new one green, and a folder has the colour of what is somewhere in it, so one sees from above where the work is. There is no list of changed files beside it; the word is in the tooltip. What is gone stands struck through where it was, and a changed file that a long folder leaves out has its row all the same. Each repository in the tree is asked for its own changes, up to 1000, and it says when there are more. An icon or two letters say what kind each file is. `.git` is not shown. git is asked without taking its lock, so an agent's own git is not disturbed.
- **One file of text at a time**, up to 256 KB, to be read: with line numbers and in the colours of some 40 languages, made on the page by patterns, not by a parser. So a colour can be wrong; the text cannot. A line over 2000 characters has none. The whole text is on the page at once, to be searched and copied; its colours come as it is scrolled to. "Edit" puts a plain field with a Save in its place, at the same line: almost always a file is only looked at. No completion: whoever wants that has an editor.
- **Pictures, PDF, Word, 3D, video and sound are drawn**, Markdown and SVG rendered with their source one press away. A viewer is loaded with the first such file and is no part of the page's first load; nothing in a file runs or loads from the net. What it cannot draw is named, with its size, and can be downloaded.
- **Tables, notebooks, databases, archives and fonts open too**, each by a small reader of lol's own, against the format's description: the libraries for them are up to a megabyte, want the whole file, and run code of others over whatever is in it. A reader asks for the parts it needs, stops at stated limits, and says on the page what it left out: rows that are missing without a word would be worse than no viewer.
  - **CSV and Excel** as rows and columns, sheets as tabs, dates and money as Excel shows them. Only the rows in sight are on the page. A press on a cell shows and copies all of it.
  - **A SQLite file** by its tables, read page by page, together with what stands only in its `-wal`. A change that was begun and not finished (`-journal`) is said. Read only; the relay runs no SQL.
  - **zip, tar, `.tar.gz` and `.gz`** as a tree of files; text and pictures in them open in place.
  - **A notebook** as a document with its outputs. HTML and JavaScript in it are never run: a plain table in it is read as one, for anything else its text form stands there, or a line that says what it was.
  - **A font** in several sizes, with what it covers, its axes and a field for one's own words. A letter it lacks is an empty box, never another font's.
  - HTML files stay text: to draw one is to run a stranger's page beside the terminals.
- **Go to file** matches parts of names, up to 50,000, read when the field is used. **The window comes back as it was left**, per terminal and folder, in this tab; only names and positions are kept.
- **A save is refused when somebody else wrote the file meanwhile.** Its SHA-256 is compared with that of what was read, right before the new text takes its place, and two saves from here wait for each other; a program that writes in the few milliseconds between is the one that can still lose. It keeps rights, owner, link and the ends of lines: where the new file cannot be all of that, for a file of another user, the text goes into the old one. A file whose lines end in both ways can only be read here.
- **What was typed and not saved stays** when the window is closed, also when the file is gone or cannot be read by then, in this tab alone, and the tab does not load itself anew as long as there is some. It goes when it is saved, thrown away, or the server's text has taken its place.
- **It goes the way of the terminals**: from the browser to the member's own relay, over SSH, as the user they sign in as. The hub sees none of it, and the relay keeps none of it.

## Limits
What is not built or not met stands in [00 § Limits](00-thesis.md#limits).
