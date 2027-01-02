# All your servers, one page

`lol.developerz.ai` shows every server you work on and what lol does on each: how far it is, how long it still takes, and whether it waits for you. You start work there, answer lol's questions and open a terminal, from a browser or a phone. lol itself needs none of it: `ssh` and `lol` work as before.

There are three parts:

| Part | Is | Knows |
|---|---|---|
| the page | `lol.developerz.ai`, the same for everybody | your GitHub id, name and picture, the addresses of your relays, and where to send your messages |
| your relay | one container that you or your team runs | your SSH key, your provider keys, your list of servers |
| your servers | any Linux machine with SSH | the code, the sessions, `~/.lol/` |

Your browser talks to your relay directly. Keys, terminals and what lol writes never pass the page's server.

## Set it up
**1. Start a relay**, on any Linux server with a public address and the ports 80 and 443 free. It can be one of the servers you work on.
```bash
curl -fsSL https://lol.developerz.ai/relay.sh | sh
```
It installs Docker if there is none, starts the relay, gets a certificate, and prints a link. Without a name of your own the relay goes by the server's address, such as `203-0-113-7.sslip.io`. With one, point it at the server first:
```bash
curl -fsSL https://lol.developerz.ai/relay.sh | RELAY_HOST=relay.example.com sh
```

**2. Open the link, sign in with GitHub, and press Join.** GitHub passes on your id, login, name and picture, no mail address and no repository. You stay signed in for 90 days after your last visit. A short hCaptcha check may come first. If it does not work, allow hcaptcha.com and press again.

The link holds the relay's password. Who has the link can join, so give it to your team and to nobody else. You need it once; from then on your sign-in is enough. Each member sees only the servers they added themselves, and not the others' keys. **Whoever runs the relay could read them**, encrypted or not: join only one whose owner you trust. The page and the sign-in come from lol.developerz.ai, so you trust that too; [what it has and could do](../../SECURITY.md#on-the-web).

**3. Add your servers**, by address, several lines at once:
```
root@203.0.113.7
dev@box-1.example.com
```
A piece of your ssh config works too. The relay signs in with an SSH key it made for you, or one of your own. To let it in, give the server's password once (it puts the key there and forgets the password), or run the command the page shows on the server yourself.

The first time, the relay stops before it sends anything and shows the server's key, as `ssh` does:
```
Is this your server? The relay has not been there before.
ED25519 key fingerprint is SHA256:nmNSh3jQxRpDNS+aC0qkK7HF5QT1XZ6oe+TIhbgBaqY
```
The command under it prints the server's own key: run it on the server, from your provider's console or a terminal you already have there. If the two are the same, press **Yes, connect**. If not, the address is wrong or somebody stands in between: press **No**. You are asked once per server, and again only if its key changes, as after a new install. A password you gave waits ten minutes for your answer.

Then the relay sets the server up, and the page shows each step:

| Step | Does |
|---|---|
| Tools | installs what is missing of tmux, git, curl, ripgrep, gh and what they need |
| Memory | a swap file of 1 to 8 GB where there is no swap, and earlyoom, which ends the program that eats the memory before the server hangs |
| lol | installs it, and keeps it up to date: it looks once a day |
| Providers | writes your providers into `~/.lol/config.toml`, between two marks. What you wrote there yourself stays, and wins over an entry of the same name from here |
| GitHub | signs `gh` in: as on another server of yours, or with a code you type at GitHub |
| Folder for work | `~/workspace` |

Tools and Memory need root, or `sudo` without a password. Without it, the page says what is missing and the command for it, and the rest goes on. Every step can run again.

A lol older than v1.20.0 takes the two marks out of `config.toml` when `lol connect` or `lol init` saves it, and a provider from here then counts as your own and no longer changes with the page: delete it in the file, and it is written between the marks again.

Before its name stands the flag of its country. For that the server asks Cloudflare once where it is (`https://www.cloudflare.com/cdn-cgi/trace`), and again after a week at the earliest. Without an answer there is no flag, and nothing else changes.

**4. Add a provider**: a key, a router you sign in to, or any address that speaks one of the APIs lol knows, one on the server itself too. The relay checks it at once and gives it to all your servers. From then on the page shows only the end of a key.

## Give it work
**New task**: pick a server and a folder, or write `org/repo` to clone one, and say what to do. It is a `/goal`: lol works until it is done and checked. As a **Message** it answers and stops. Type into the server or the model to find one. You can close the page: it goes on. If you close the dialog or go elsewhere before it has started, you stay where you are and a notice has a button that opens it. What you typed is kept until it has started, with Goal or Message.

A server works on two tasks at a time. The next one waits in line and starts by itself. The limit is a setting of each server, but memory runs out long before your models do.

A task's page shows what lol says and does, its questions as buttons, and at the end the report and the pull requests. **Terminal** shows the same lol as it looks in a terminal. Afterwards: **New task here** in the same folder, which keeps what you have typed, or **Close**. A file you attach goes on uploading when you look at another task, and is in the field when you come back. If the server is away, the page says why. If you load the page anew while a message still says "on its way to lol", the message is back in the field. Look above it first: it may have arrived. A command such as `/effort high` is not mixed with what you have typed since: it stands over the field, with **Send again**.

**Yellow means it needs you**: a question, a finished task you have not looked at, or something only you can fix. Nothing else is yellow.

**The sidebar** has what waits for you on top, then every server by name, with its address beside it and what is on it. Each row has two lines: what the task was asked to do or the program that runs in the terminal, and under it the folder. What is bold is at work or waits for you; grey is a terminal at its prompt. Point at an online server for its two buttons: the terminal opens a shell there, and **+** opens the new lol task dialog. Terminals that stand side by side are held together by a line. The cross on a terminal's row closes it, also from another page. Home and End jump to the ends of the list. The arrow folds a server, and the button beside **Switch** folds the sidebar. The numbered links take you to the servers in the same order; hover for their names.

## Terminals, side by side
**Terminal** at the top of the sidebar opens a shell on the server you are looking at, in the same folder. Use the arrow beside **Terminal** to pick another server without leaving your work. Split a terminal to the right or down, drag the line between the two, and give each its own work: `htop` in one, the logs in the other.

On top stands how the server does: cpu, with the processor it has, memory and disk, in percent and in GB. Memory or a disk over 85 % is red. Press the red disk to have lol clean up: it opens a new task with the request written, and lol asks before it deletes anything.

`?`, or the keyboard button beside **Settings**, shows all shortcuts; in a menu and in the tooltip of a button you see the key for it. Every terminal has a cross, on its tab and on its row in the sidebar; the middle mouse button on a tab does the same. The one in the task header closes the whole task. A tmux session that was not started from here, by VS Code for one, can be closed too: that always asks, as somebody may still use it.

On a slow line, a plane for one, the letters you type show at once and the server catches up. What a program asks for without showing it, a password for one, is not drawn.

Going to a terminal on another server and back is at once: the last six you left stay open for a quarter of an hour.

**A link** in a terminal or in what lol wrote shows its whole address first: open it in a new tab, or copy it. With Ctrl or Cmd held, a link in lol's text opens at once.

**A path** a program prints is a link when the file is there: click or tap it to open it at its line. In a program that uses the mouse, hold Shift.

`exit` or Ctrl-D closes a terminal at once, and the one beside it gets the room. One that ended with an error stays, says why, and Enter starts a new one in the same folder. Closing one by hand asks while a program runs in it, or may have just started.

| Alt+Shift+ | Does |
|---|---|
| T, N | new terminal, new task |
| R, D | split to the right, split down |
| an arrow | go to the terminal on that side; from the top one up to the tabs, from the left one to the sidebar, and back |
| +, - | larger, smaller |
| X | close |
| B | fold the left sidebar |
| G | hide or show the right one |
| F | the files of this folder |
| O | go to a file by its name |

On the tabs an arrow alone goes to the next one; Enter or Down goes into its terminal.

These work inside a terminal too, as do `Ctrl+K` (`Cmd+K` on a Mac) to find a task or a server and `Alt+1` to `Alt+9` for the first nine; nearly every other key is the shell's. Outside of one, `?` shows all keys. The layout is there again after a reload, in the same browser only.

## See what changed
**On the right** stands the repository you are in, beside every task and terminal: its branch, how many commits it is ahead of or behind the one it follows (`↑2 ↓1`), the branch's pull request with its checks, and every file that differs from the last commit. The list ends at 1,000 files, and says when there are more. Blue is changed, green is new, struck through is gone; `+12 −3` counts the lines. It is up to date within seconds, so you see an agent's edits as they come. For a task its to-do list, agents, server and cost are below.

Press a file to see its changes. The button at the right end of the page's head, or `Alt+Shift+G`, hides the sidebar and brings it back. Drag the edge of either sidebar to make it as wide as you like; press the edge twice to put it back. On a small window the same button opens it over the page.

**Files**, or `Alt+Shift+F`, opens the folder you are in over the page. On the left are three lists: the files, the changes, and a search. Files you open are tabs; one you only look at gives its tab to the next, and pressing it twice keeps it.

| To | Do |
|---|---|
| read a file | press it. It is read again when an agent writes it |
| see what changed in it | **Changes** over the text, or a bar beside the line numbers: green is added, blue is changed, a wedge is where lines were removed. Press a blue bar or a wedge for the old lines. To have them back, tell lol |
| go through all changes | `F7`, and `Shift+F7` to go back, also from the list of changes; after the last one in a file comes the next file of the list. A file without lines to compare, a picture for example, is one stop on the way |
| change a file | **Edit**, or `E`, then `Ctrl+S`, wherever in the window you are. If an agent has written the file meanwhile, nothing is overwritten and you are told. If it was deleted or renamed, **Save as a new file** puts your text back in its place. What you typed and did not save is still there when you open the file again. **Discard** throws away what you did not save; `Ctrl+Z` brings it back. |
| read a large file, a log | a text over 256 KB, up to 4 GB, shows its first part and says so. **Go to the end**, or `Ctrl+End`, shows the last lines, and the newest ones when you press it again. `server.log:42` and a line from the search open the part around that line. Such a file can be read and downloaded, not changed |
| find a file | `Ctrl+P`, or `Alt+Shift+O` from a terminal, and a part of its name; `name:42` goes to the line, `:42` to that line of the open file |
| find a word | `Ctrl+F` in this file (of a large one, in the part you see), `Ctrl+Shift+F` in all of them |
| make a file or folder | the menu of the folder it belongs in (right mouse button, or the three dots), or `Alt+N`; for the top folder the buttons over the tree. The field says where it will be, and `docs/notes/today.md` makes the folders too. Type on right after Enter: it goes into the new file |
| bring a file from your computer | drop it on a folder, up to 25 MB. If a file of that name is there, you are asked first, and again if it has changed since |
| go from files to changes to search | `Ctrl+Shift+E`, `Ctrl+Shift+G`, `Ctrl+Shift+F` |
| rename or move | `F2`, or drag it onto a folder |
| delete | `Delete`. It asks, as it is for good: only what the last commit has can be brought back |

The menu of a row (right mouse button, or the three dots) also copies its path, opens a terminal there, and starts a task about it.

Pictures, PDFs, Word files, 3D models, video and sound open in the window, and so do:

| A file | shows |
|---|---|
| `.csv` `.tsv` `.xlsx` `.ods` | rows and columns; sheets are tabs. Press a cell to read and copy all of it |
| `.parquet` | the first rows, and under **Columns** each column with its type, how it is packed and how many rows the file has. A column of lists or maps, or one packed in a way the browser does not know, zstd for example, is named instead of shown |
| `.db` `.sqlite` | the tables of a SQLite database, also the rows that stand only in its `-wal` file. When more than 16 MB were written there since SQLite last emptied it, be it one row again and again, none of it is read: the page then shows the older rows, and says so. Nothing is written |
| `.zip` `.jar` `.whl` `.tar` `.tgz` `.gz` | the files in it; press one to look inside |
| `.ipynb` | the notebook with its outputs. Nothing in it is run |
| `.ttf` `.otf` `.woff` `.woff2` | the font, with a field for your own words |

A very large file shows its first part and says so. **Rendered | Source** switches a file that is text as well: Markdown, SVG, CSV, a notebook. Rendered shows what you typed, also before you save. A file that is not shown as plain text, or not all of it, can be downloaded, up to 512 MB.

## On the phone
**Switch** at the bottom opens the same list as the sidebar, with the one you are looking at marked: tap a row to go there. On the page of a task or a terminal, tap its name at the top. A yellow number beside the name says how many others wait for you. The field on top of the list searches tasks, servers and folders. Terminals that stand side by side are tabs. With the phone on its side, the name and the tabs are away while you type in a terminal, and come back with the keyboard gone. Back takes you to where you were in the list.

Open the page and add it to the home screen. Is the bar with Android's own buttons white? The app was added before lol was dark, and Android keeps its colours: it renews them about once a day when you open the app, or at once when you remove the app and add it again.

Where you start a task, or in Settings under **This device**, switch on **Tell this device when a task needs you**: a question, a finished run or one that is stuck, and nothing else, also when the page is closed. A tap opens the task. A `lol` you started yourself in a terminal is told the same way, half a minute later at most, as `lol: done` with the name of the server. Two things are not told: a run that ends together with its lol, as `lol -p` does, and one that was over before your relay saw that terminal for the first time. On an iPhone or iPad this works only from the home screen.

## What it does for your servers
| When | It |
|---|---|
| a disk is over 80 % full | tells you, and shows what can go and how much that is |
| a disk is over 90 % full | says so on top. The button frees the caches of apt, npm, Yarn, Bun, pnpm, pip, uv, cargo, Go and ccache, Docker's build cache unused for a week and images without a name, older test browsers, old system logs and crash dumps. Nothing goes before you press it, and never a file of a repository, a volume or an image with a name |
| memory or load stays high | tells you |
| memory runs out | ends the task that took it, not the server, and says which program that was and when. One that reached a limit of its own is told as that: the server is not full then |
| the server restarts | starts unfinished tasks again, at most three times a day each, and opens your terminals again in the folders they were in. The programs that ran in them are not started again |

## Behind an ingress
If something else already answers on 443, let it do the TLS:
```bash
docker run -d --name lol-relay --restart unless-stopped \
  -p 127.0.0.1:8080:8080 -v lol-relay:/data \
  -e RELAY_TLS=off -e RELAY_HOST=relay.example.com \
  ghcr.io/developerz-ai/lol-relay:latest
docker exec lol-relay relay join   # the link
```
Your ingress must pass WebSockets on. Every setting, and what a Kubernetes deployment needs, is in [the relay's README](../../web/packages/relay/README.md).

## Update and remove
- **Update the relay**: run the same `curl` line again. Your data and the password stay. If the new one does not work here, the one from before comes back by itself and the script says why.
- **See the link again**: `docker exec lol-relay relay join`. Who is in: `docker exec lol-relay relay members`.
- **A connection is bad**: `docker logs lol-relay` has a line each time a server is lost, with the reason and how long it had been there, when it is back, and when a page lost its connection.
- **Back the relay up**, and put a copy back: two lines in [its README](../../web/packages/relay/README.md#install). Keep `/data/secret` with the copy.
- **Take somebody out**: `docker exec lol-relay relay remove <github login>`, or the `gh:…` that `relay members` shows when two have the same login. Their keys and servers go from the relay at once. Change the password too, or the old link lets them back in: `curl -fsSL https://lol.developerz.ai/relay.sh | RELAY_PASSWORD=<new> sh`.
- **Replace your SSH key**: Settings, **SSH key**, then **Make a new key** or one of your own. A connected server takes it at once and loses the old one. Where that fails (a full disk, an sshd that reads another file) the old key goes on working and the relay tries again every hour. A server that is switched off gets the new key when it is back: the relay keeps the old one for that, for 30 days at most. The page names the servers that still wait. After those days, or once you press **Delete the old key now**, such a server wants its password once, or the new key by hand. Both delete the old key on the relay, not on a server that is away: if somebody else may have it, take it out of `~/.ssh/authorized_keys` there. A key you brought yourself is taken off no server.
- **Remove a server**: its menu, **Remove server**. The relay forgets it. Nothing is stopped or deleted there: tasks go on, and `tmux -L lol ls` shows them. The relay's key stays in `~/.ssh/authorized_keys`, in the line that ends in ` lol`, or in ` lol-relay` if you added it by hand; or it is your own key, if you brought one. Take it out there if nothing else needs it.
- **Leave a relay**: Settings, **Leave relay**. It deletes your servers, providers and key there, and takes the key off your servers. One that is away or does not answer may keep it: the page names it with its address, and shows the key whose line to take out of `~/.ssh/authorized_keys` there. It also names one the relay never got into, as you may have put the key there yourself. If the connection is lost while you leave, the relay may show as *refused* afterwards: then all of yours is deleted there. **Leave relay** once more takes it off the list, and you look on your servers yourself for a line that ends in ` lol-relay` or ` lol`.
- **You lost a phone or a laptop**: on any other device Settings, **Account**, **Sign out other devices**. It ends every sign-in but the one you press it in, and the messages to those devices. A page that is still open on the lost one keeps your servers for about an hour.
- **Delete your account**: Settings, **Delete account**. The site forgets you. Your relay and your servers stay as they are.
- **Remove the relay**: `curl -fsSL https://lol.developerz.ai/relay.sh | sh -s -- --uninstall`, and `docker volume rm lol-relay` for its data, your keys with it. What runs on your servers goes on.

## What is left on a server
The relay leaves no program of its own running there. To take everything away, close the tasks first, then:

| Delete | It is |
|---|---|
| `~/.lol/web` | a folder for each task. Those closed for a week go when you close the next one |
| the lines between `# >>> lol on the web >>>` and `# <<< lol on the web <<<` in `~/.lol/config.toml` | your providers. The file as it was before is `~/.lol/config.toml.before-web` |
| the line that ends in ` lol` in `~/.ssh/authorized_keys`, or in ` lol-relay` | the relay's key: added with the server's password, or by you with the page's command |
| the swap file, `sudo swapoff -a` first, with its line in `/etc/fstab` that names it, and `/etc/default/earlyoom` | from the Memory step |

The tools, `gh`'s sign-in, `~/workspace` and lol itself stay. [Remove lol](trouble.md#remove).
