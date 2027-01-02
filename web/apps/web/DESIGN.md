---
# The theme is `colours` in apps/web/shared/theme.ts, stated once, there; measured in theme.test.ts.
tokens: {}
---

# lol on the web: design

Read before drawing anything under `apps/web`. There is one look, and it is dark: no switch, no second palette, no second set of pictures. The CLI's site (`site/style.css` at the repository root) is where it comes from.

## Direction

**An instrument panel, read in two seconds, by somebody who sits in front of it all day or looks at it from the bus.** Off-white ink on near-black, grey rules, system fonts, figures that do not wobble. One colour with a meaning.

- **Yellow is the highlighter, and it means "this needs you"**: a question, a finished run nobody looked at, one that only a person can move. It marks the words themselves, as a pen does, with ink on it, but only once: in the list on top of the servers, on the question of a task, in the count. Everywhere else, in the rows below and in the sidebar, the same thing has a dab, a square of 10 px. On a working screen nothing else is yellow: not a hover, not a selection, not a warning, not the logo while nothing waits. If you want to use it for something else, the answer is no.
- **After yellow, work is what is alive**: a task at work has a bar in ink, its percent in bold and the time that is left; without a guess, how long it has been at it. Never a number nobody measured.
- **What is fine is quiet.** No green dots, no "healthy". A meter is grey; from 80 % its number is bold ink; above 85 % it is red. Red is something broken or lost, and the button that repairs it stands beside it.
- **What can be pressed is ink**: filled for the one main action of a screen, a hairline edge for the rest, plain grey words inside lists.
- **Rules, not cards.** A group is made by space and one hairline. No card in a card, no shadow under something that does not lie on top, no gradient, no icon as decoration, no illustration.
- **The logo is l☺l**, drawn once in `shared/mark.ts` on a grid of 14 by 11; `bun apps/web/dev/pictures.ts` writes every file of it. It is sharp at heights that are multiples of 11: 22 in the sidebar, 44 on the front page. It is black and yellow and nothing else: bars and face `#ffcc00`, mouth and tile `#0e0f12`, which is the ground of the app, so that the icon has no edge on the screen it opens with. On a light page the bars are black. That is not the highlighter (`#ffe14a`): the highlighter lies under words, the mark stands alone and must hold its edge also on white, in the README on GitHub. In the browser's tab its tile turns yellow when there is work for you.
- **One place for each thing.** Lists keep their order while the numbers in them move. What needs a person is repeated on top, in words, and stays where it was below.

Voice: **plain, exact, brief**. Never: cute, alarmed, salesy. A fact, then what to do. Sentence case, no exclamation marks, no "please", "oops", "successfully". A button is a verb and its object. The same thing has the same word everywhere:

| Word | Is |
|---|---|
| server | what the protocol calls a box |
| relay | the container that reaches the servers |
| task | what is asked of lol; `session` is not a word for the user |
| asks you · stuck · done | the three that need somebody: a question, only a person can go on, over |
| in line · waits · paused | no place on the server yet · goes on by itself later · somebody stopped it |
| terminal | a shell |
| folder | where a task works, `org/repo` when it is one |

## Colour

Roles of `@ultimat3/ui`, through `t.role('…')`. All greys lean a little to blue, none is neutral or warm: a grey of another temperature beside them looks dirty.

| Role | Value | For |
|---|---|---|
| `bg` | 14 15 18 | the page, code, a terminal, a field one types in |
| `surface` | 21 22 27 | what stands beside the page: both sidebars, the tree of the files, the title of a window |
| `bg-soft` | 27 29 35 | code between words |
| `surface-raised` | 31 33 40 | what lies on top: sheet, menu, toast; it has a hairline and a shadow, and nothing else has a shadow |
| `line` | 56 59 70 | edges of controls; at 65 % (`t.rule`) between things |
| `fg-strong` / `fg` / `fg-muted` | 241 243 247 / 220 223 230 / 153 158 171 | names and figures / text / labels, times, what is fine |
| `accent` | as `fg` | ink again: the main action, focus, a switch that is on |
| `success` | 120 204 126 | only what a machine says itself: a merged pull request, a check that passed |
| `danger`, `danger-soft` | 240 128 144 | broken, lost, over 85 %; the button that deletes; a line that went, a conflict |
| `t.mark()`, `t.marked` | 255 225 74 | the highlighter, see above |

What is under the mouse, pressed or picked is its ground with 7 to 14 % of `fg` over it, never a grey of its own: so it is lighter than where it stands, on all four grounds. `warning` and `info` are a terminal's yellow and blue and nothing else.

**Files and git are the one place with hues**, because every developer reads them there:

| Is | Colour | On `bg`, `surface`, `surface-raised` |
|---|---|---|
| changed; a function, a key | `chart-1` blue, 108 182 246 | 8.8, 8.3, 7.4 : 1 |
| new, a line that came; a string | `chart-3` green, 120 204 126 | 9.8, 9.2, 8.2 |
| a word of the language | `chart-5` purple, 212 150 216 | 8.4, 7.9, 7.0 |
| a number; the sign of some files | orange, half `chart-2`, half `chart-4` | 8.5, 8.0, 7.1 |
| a type | teal, half blue, half green | 9.2, 8.6, 7.7 |
| a line that went, a conflict | `danger` red, 240 128 144 | 7.5, 7.0, 6.3 |
| gone | `fg-muted`, struck through | 7.1, 6.7, 6.0 |

- **None is louder than the others**: they are within ten steps of lightness. No yellow among them.
- **Lines that came and went** lie on 10 % of green or red over `bg`, 20 at the most: every hue, text and quiet text stay above 4.5 : 1 on that, and with more they do not. The word that changed in such a line lies on 32 % of green or 36 of red over it, and is `fg-strong` whatever it is: no hue is read there.
- **Blue, green and red are three colours for everybody**, also for who sees red or green badly: the red leans to pink for that. A sign beside the colour, `+`, `−` or a letter, says the same.
- **What is selected** is blue at 25 % and keeps the colours of its text; in a terminal it is the same blue.

A pair that is not in `shared/theme.test.ts` is measured there before it is used.

## Type

The reader's system font, by name first (`-apple-system`, Segoe UI, Roboto …) and `system-ui` last: on a bare Linux that is a font nobody chose. Figures always `tabular-nums` where they change. Mono (`t.machine`) for what a machine says or takes: a path, a host, a branch, a command, never for looks. Weights: 400 text, 500 names in lists and buttons, 600 titles and figures that matter.

| `t.type(…)` | Size / line | For |
|---|---|---|
| `micro` | 12 / 16 | labels of meters, keys, column heads |
| `small` | 13 / 20 | second lines, notes, the command in a row of the sidebar; its folder is `micro` in ink, not grey: it is read; a server's address is `micro` and grey, beside its name, whole or not at all |
| `body` | 14 / 22 | everything else |
| `read` | 16 / 24 | page titles, what is read: the agent's words, the report; every input on a phone |
| `title` | 18 / 24 | the head of the first steps |
| `figure` | 24 / 28 | a number that is the point of its place; a code to type |

Before the sign-in the headline is 36 to 64 px (`site/_type.scss`), above these steps. The mouth opens once on the front page, and is shut where a page is missing or a sign-in failed.

Fixed, in `rem`: an instrument keeps its proportions, and a reader's larger text enlarges all of it. Lines of prose at most 68 characters.

## Space and shape

Steps of 4 px (`t.space(1…16)`). Inside a group 4 to 8, between groups 16 to 24. Page gutter 24 on a desktop, 16 on a phone. Corners: 3 small marks, 6 controls, 8 menus, 12 sheets; a rule has none. Borders 1 px, focus ring 2 px of ink, 2 px off, on a field on its edge. Scrollbars are thin, a grey thumb and no track, and quieter still until the mouse is in what scrolls. Rows of a tree or a list of files 24 to 26 px under a mouse.

## Layout and breakpoints

| From | Shape |
|---|---|
| 0 | one column, header with the way back, bar with Servers, Switch, Terminal, New task at the bottom; a task's page has its composer there instead, and its head opens the list. The sidebar is a sheet from the bottom, opened by Switch or a head. A server folds here as in the sidebar; every terminal is a tab |
| `md` 768 | sidebar with every server, its tasks and terminals, or folded to a rail of icons; terminals side by side; dialogs instead of sheets |
| `lg` 1024 | the second sidebar, on the right; a server's block has two columns: its meters, its tasks |
| `xl` 1280 | a server's page gets two columns |

By its own room and not by the window: a task's row, one line instead of two from a list of 736 px on.

**Two sidebars, and no third.** The left one is where one goes: every server with what runs on it. The right one is about where one is, much slimmer, and begins with what changed there: the branch, how far it is ahead or behind, its pull request with its checks, and each file that is new, changed or gone. Below that, for a task, its list of things to do, its pull requests, its agents, its server. On a terminal's page only what changed. The left one is 16.5 rem wide, 18.5 from `xl` on, and 12.5 to 30 by hand; the right one 15, and 11 to 30. Each is put away with one press, and both stay as they were left. Narrower than `lg` the right one is a sheet. In the left one servers are apart by room alone, without a rule, and the row in view has a bar of ink, 2 px, inside its edge.

**The files are a window over the page**, with a rim of 12 px that says what lies below and a title no higher than its button; on a phone it is the page. At its left the tree, what changed, or what was looked for; beside it the file. A file that changed can be seen as it is, with a mark in its margin at each place, or beside what it was: lines that came on green, lines that went on red, long stretches that are the same folded away. What is typed looks as what is read: the same letters, margin and colours.

**Keys** stand where they help and weigh nothing: `micro`, `fg-muted`, no edge and no ground, at the right of what they do. Never a second line for one, and none under a finger (`hover: none`). Where no file is open five of them stand in the middle of the empty pane, and that is all that is there. A menu has one only where the key does the same on the row itself.

**A low window**, under 30 rem: a phone on its side, a page enlarged to 400 %. Head, tabs and plan would leave a task a line or none. They stand still no longer but scroll away with what lol wrote, in one page with one scrollbar; the line to write in stays at the bottom from 22 rem on and below that is the end of the page. A terminal keeps 12 rem under its tabs; over a phone's keyboard it has all that can be seen, and its head and tabs are away until that is gone. In a sheet the head goes by with the form, and the button at its foot stays.

The same places at every width. Heights by `t.seen()`: the window's, less what a phone's keyboard covers, so that a sheet, a list over the line to lol and the line itself end at the keyboard. Everything at an edge adds `t.safe-area-inset`. What stands at the lower edge has `data-edge-bar`, and notices rest above it. A page scrolls in `main`, never sideways; a new one begins at its top, and Back leads to where one was; a long name is cut with its whole text in `title`.

**Under a finger** (`pointer: coarse`): 44 px for what is pressed, 36 for small ones with space around them, inputs in 16 px (iOS zooms below). Nothing needs a hover, a swipe or a right click. Under a mouse what is pressed is at least 24 px in both directions, whatever its picture measures.

## States

Everything has them: hover (`t.hover`, as a finger would leave it behind), pressed (1 px down), focus-visible, disabled (55 %), busy (a ring over the faded words, keeps place and focus), empty (which nothing it is, and the next step), refused (`<Trouble>`: the relay's words and its fix).

- **Old data is shown, not hidden**: after a reload or offline the last known state is on screen at once, its age in words, its figures grey. No spinner over a page that knows something, no skeleton. A page that wakes with its laptop connects at once and says nothing of it unless that fails.
- **A problem stands where the thing is**: an offline server in its block, a lost relay as one line on top. A toast only for what has no place, three at a time, the rest in line.
- **What cannot be taken back is asked once more**, in a dialog (`Confirm`) that names the thing, says what is lost and has the focus on the way out: ending a task, or a terminal in which something runs, taking off a server, a relay or a provider, a new key, the account, a server or a relay that shows another identity than before. It closes when it is done; when it is refused it stays, with the reason.

**For who does not see it, or not in these colours:**

- What lol writes is a log and is not read out as it comes. A state that needs somebody is: one line for the task in view, `role="status"`, when it asks, is stuck or is done.
- The name of a control holds the words that stand on it, first: who says "click Switch" means that one.
- A list of tabs holds tabs and a tree holds rows. The cross of a tab stands beside the list for a screen reader, though the eye has it in the tab.
- Under forced colours there are no grounds and no shadows: `global.scss` puts a line of the system's own around what is picked or in view, once for all of it, and `t.marked` keeps its yellow.
- What goes away hands its focus to its neighbour: a closed tab to the one that comes to the front, the last one to the tree.

## Motion

Nothing moves to be seen. 120 ms for colour, 220 ms for something that arrives (a sheet from its edge, a toast). A bar does not grow, it is there: its width is layout. Only `transform` and `opacity`; none with reduced motion. No entrance of a page, no blinking, no pulsing dot. The one thing that is alive is a figure that changes.

## As an app

Installed, it is one window: a tapped message and a second press on its icon go on in it, and it stays where it is unless they lead somewhere. The icon offers a new task and a new terminal, and carries the number of what needs somebody; a dot while no page is there to count. On an iPhone the page goes up under the clock. The frame of the window is the system's own: our heads have buttons where its own would lie. The offer to install stands in the settings, under "This device", and nowhere else.

## Parts

In `app/deck/parts/`; take them before you make one. `Button`, `LinkButton`, `IconButton` · `TextField`, `SelectField`, `Choice`, `Switch` · `Sheet`, `Confirm` · `PageHeader`, `Tabs`, `Menu`, `Keys` (by what it does, never spelled out: `keys-of.ts`) · `Splitter` (the edge of a sidebar), `Part` (`app/deck/aside/`: a part of the right one, which folds) · `Meter`, `Bar`, `SessionStateView` · `Count` (how many wait), `Flag` (a server's country, before its name wherever the server itself is listed), `SessionWords` (a task or terminal on two lines), `PathText` (a folder, cut in its middle) · `Empty`, `Trouble`, `useToast` · `CopyCode`, `Keys` · `format.ts` for every number a user reads.

They stand on the kit, `@ultimat3/ui`, wherever it can carry this look and does at least as much for a keyboard and a screen reader. A class of ours on a part of the kit goes through `t.on-kit`: the kit's sheets come after ours and weigh the same.

| Part | From | Why |
|---|---|---|
| `Button`, `LinkButton`, `IconButton`, `Bar`, `Keys` | kit | in our sizes; on the first picture. An icon is grey and has no ground until one comes near it |
| `Menu`, `Sheet` (`Dialog`, on a phone at the bottom, by its stylesheet alone), `Confirm` (a `Sheet` with two buttons), `useToast` (`Toaster`) | kit | one chunk, `parts/over.tsx`, fetched when the page stands idle or at the first press |
| `SelectField`, `Choice` (`Radio`, segmented), `Switch` | kit | the chosen part is shaded, not filled: it is not the button |
| `TextField` | ours | the kit's `Field` makes the input anew when an error appears: focus and typed text are gone |
| `Tabs` | ours | the kit's makes every panel anew when a tab is added: a second terminal would end the first |
| the panes (`term/panes.tsx`) | ours | placed by four shares each, in one flat list: a split, a close or a drag moves boxes and makes no terminal anew. The one with the keys has a line of ink on top, the line between two is a hairline with room around it for a hand |
| `Empty` | ours | the kit's is a dashed card in the middle, with words as a string only |
| `CopyCode` | ours | marks the text when the clipboard refuses; the kit's says nothing |
| the switcher | ours | reads out the row that is picked, and shows the state of a task in it |
| the transcript | ours | draws whole blocks and guesses no height, so nothing jumps under the reader; the kit's `VirtualList` begins with an estimate for each row |

## Sources

| URL | Licence posture | Taken (numbers only) |
|---|---|---|
| `site/style.css` of this repository | ours | mark; radius 6; the font stacks |
