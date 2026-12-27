# Drawing in a terminal: what makes it fast and still

`As of 2026-12-27`. How other programs keep a terminal still and cheap, what lol does, what is open. Read from the sources named, not from posts about them. What lol does is specified in [10 § Implementation](../idea/10-ui.md#implementation).

## What there is to win
A terminal shows whatever has arrived when it next paints. Something flickers when a picture is taken apart and put together again and a paint falls in between; it feels slow when the bytes of a key take longer than the key. So there are two rules, in this order: **write less**, then **have it shown at once**.

| Way | Who | What it gives, and costs |
|---|---|---|
| Write only the cells that changed | most TUI libraries keep the last frame and compare | the least bytes, over SSH too, and it helps in every terminal |
| Synchronized output, `ESC[?2026h … ESC[?2026l` ([spec](https://github.com/contour-terminal/vt-extensions/blob/master/synchronized-output.md)) | the program marks a frame, the terminal shows it whole | nothing where it is not known. xterm.js knows it since [6.0](https://github.com/xtermjs/xterm.js/releases/tag/6.0.0). [Ghostty](https://ghostty.org/docs/help/synchronized-output) asks programs to use it: a fast terminal shows more half-drawn frames, not fewer |
| **tmux**: 3.2 tells the terminal around it, but takes the marks from a program inside it only since **3.7** ([CHANGES](https://github.com/tmux/tmux/blob/master/CHANGES)) | | Ubuntu 24.04 has 3.4: there, only writing less helps |
| The alternate screen, all of it one's own | [Claude Code's fullscreen mode](https://code.claude.com/docs/en/fullscreen), vim | only what is in view is drawn, memory stays flat. The terminal's own scrollback, search and copy are gone |
| One region at the bottom, text scrolls above it | lol, Claude Code's classic mode | scrollback stays native. The region has to be right after every resize |

## Letters before their echo
| | When | How it is drawn |
|---|---|---|
| [mosh](https://github.com/mobile-shell/mosh/blob/master/src/frontend/terminaloverlay.h) | a round trip over 30 ms, until it is under 20 | in its own copy of the screen; underlined from 80 ms on, or when unanswered for 5 s |
| [VS Code](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/contrib/terminalContrib/typeAhead/browser/terminalTypeAheadAddon.ts) | over a latency the user sets | written into the terminal and rolled back when wrong |
| lol on the web | the last echo took 80 ms or more | laid over the terminal and never written into it, so there is nothing to roll back |

Laid over, it has to have the pixels of the real letter. It had not: CSS centres a line in its own way, xterm's renderer on the graphics card rounds in another, and each letter dropped by one or two pixels when its echo came (42 of 54 cases, over six pixel ratios, three sizes, three rows). `web/apps/web/dev/letters-in-place.ts` measures it; run it after each new xterm.

## What lol does with it
- Of a live row only the columns that changed are written, at most ten times a second, each update as one write in synchronized output.
- The prompt was the exception: for each key the line editor wrote all rows of the input again, from the first one down. Now a letter draws its own row (`vcpkg-ports/isocline/typing.patch`), and several rows are shown at once.

## Open
- A letter still writes the whole row it is in. Writing the letter alone would need the editor to know that nothing else in the row changed (a wide character, a wrap).
