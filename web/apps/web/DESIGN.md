---
# The theme is the argument of defineTheme() in apps/web/shared/theme.ts, stated once, there.
tokens: {}
---

# lol on the web: design

Read before drawing anything under `apps/web`. The CLI's site (`site/style.css` at the repository root) has the same look; this carries it on.

## Direction

**An instrument panel, read in two seconds, by somebody who sits in front of it all day or looks at it from the bus.** Ink on paper, grey rules, system fonts, figures that do not wobble. One colour with a meaning.

- **Yellow is the highlighter, and it means "this needs you"**: a question, a finished run nobody looked at, one that only a person can move. It marks the words themselves, as a pen does, with ink on it in both themes, but only once: in the list on top of the servers, on the question of a task, in the count. Everywhere else, in the rows below and in the sidebar, the same thing has a dab, a square of 10 px. On a working screen nothing else is yellow: not a hover, not a selection, not a warning, not the logo while nothing waits. If you want to use it for something else, the answer is no.
- **After yellow, work is what is alive**: a task at work has a bar in ink, its percent in bold and the time that is left; without a guess, how long it has been at it. Never a number nobody measured.
- **What is fine is quiet.** No green dots, no "healthy". A meter is grey; from 80 % its number is bold ink; above 85 % it is red. Red is something broken or lost, and the button that repairs it stands beside it.
- **What can be pressed is ink**: filled for the one main action of a screen, a hairline edge for the rest, plain grey words inside lists.
- **Rules, not cards.** A group is made by space and one hairline. No card in a card, no shadow under something that does not lie on top, no gradient, no icon as decoration, no illustration.
- **The logo is l☺l**, drawn once in `shared/mark.ts` on a grid of 14 by 11; `bun apps/web/dev/pictures.ts` writes every file of it. It is sharp at heights that are multiples of 11: 22 in the sidebar, 44 on the front page. Its face is `#ffcc00` with a mouth of ink on both grounds and has no ring. That is not the highlighter (`#ffe14a`): the highlighter lies under words, the face stands alone and must hold its edge on white. In the deck the face is yellow only while something needs somebody; the tab has an ink tile with a white face, and a yellow tile when there is work for you.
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

Roles of `@ultimat3/ui`, through `t.role('…')`. Both themes are measured by `defineTheme` (WCAG AA) when the app starts.

| Role | For |
|---|---|
| `bg` | the page |
| `surface` | the sidebar |
| `bg-soft` | code, a pressed or hovered plain control |
| `surface-raised` | what lies on top: sheet, menu, toast |
| `fg-strong` / `fg` / `fg-muted` | names and figures / text / labels, times, what is fine |
| `line` | edges of controls; at 65 % (`t.rule`) between things |
| `accent` | ink again: the main action, focus, a switch that is on |
| `danger`, `danger-soft` | broken, lost, over 85 %; the button that deletes |
| `success` | only what a machine says itself: a merged pull request, a check that passed |
| `t.mark()`, `t.marked` | the highlighter, see above |

`warning` and `info` are not used. History lines are ink.

**Files are the one place with hues**, because every developer reads them there: `chart-1` blue is changed, `chart-3` green is new, and code and the signs of files have those two, `chart-5` purple, and an orange and a teal mixed from the chart's. All reach 4.5:1 on both grounds. No yellow, and no red.

## Type

The reader's system font, by name first (`-apple-system`, Segoe UI, Roboto …) and `system-ui` last: on a bare Linux that is a font nobody chose. Figures always `tabular-nums` where they change. Mono (`t.machine`) for what a machine says or takes: a path, a host, a branch, a command, never for looks. Weights: 400 text, 500 names in lists and buttons, 600 titles and figures that matter.

| `t.type(…)` | Size / line | For |
|---|---|---|
| `micro` | 12 / 16 | labels of meters, keys, column heads |
| `small` | 13 / 20 | second lines, notes, the command in a row of the sidebar; its folder is `micro` in ink, not grey: it is read; a server's address there is `micro` and grey |
| `body` | 14 / 22 | everything else |
| `read` | 16 / 24 | page titles, what is read: the agent's words, the report; every input on a phone |
| `title` | 18 / 24 | the head of the first steps |
| `figure` | 24 / 28 | a number that is the point of its place; a code to type |

Before the sign-in the headline is 36 to 64 px (`site/_type.scss`), above these steps. The mouth opens once on the front page, and is shut where a page is missing or a sign-in failed.

Fixed, in `rem`: an instrument keeps its proportions, and a reader's larger text enlarges all of it. Lines of prose at most 68 characters.

## Space and shape

Steps of 4 px (`t.space(1…16)`). Inside a group 4 to 8, between groups 16 to 24. Page gutter 24 on a desktop, 16 on a phone. Corners: 3 small marks, 6 controls, 8 menus, 12 sheets; a rule has none. Borders 1 px, focus ring 2 px of ink, 2 px off.

## Layout and breakpoints

| From | Shape |
|---|---|
| 0 | one column, header with the way back, bar with Servers, Switch, Terminal, New task at the bottom; a task's page has its composer there instead, and its head opens the list. The sidebar is a sheet from the bottom, opened by Switch or a head. A server folds here as in the sidebar; every terminal is a tab |
| `md` 768 | sidebar with every server, its tasks and terminals, or folded to a rail of icons; terminals side by side; dialogs instead of sheets |
| `lg` 1024 | a server's block has two columns: its meters, its tasks |
| `xl` 1280 | a server's page gets two columns |

By their own room and not by the window: a task's rail, from a pane of 976 px on, as a terminal may stand beside it, and a task's row, one line instead of two from a list of 736 px on.

The same places at every width. Heights in `dvh`; everything at an edge adds `t.safe-area-inset`. A page scrolls in `main`, never sideways; a long name is cut with its whole text in `title`.

**Under a finger** (`pointer: coarse`): 44 px for what is pressed, 36 for small ones with space around them, inputs in 16 px (iOS zooms below). Nothing needs a hover, a swipe or a right click.

## States

Everything has them: hover (only `hover: hover`), pressed (1 px down), focus-visible, disabled (55 %), busy (a ring over the faded words, keeps place and focus), empty (which nothing it is, and the next step), refused (`<Trouble>`: the relay's words and its fix).

- **Old data is shown, not hidden**: after a reload or offline the last known state is on screen at once, its age in words, its figures grey. No spinner over a page that knows something, no skeleton. A page that wakes with its laptop connects at once and says nothing of it unless that fails.
- **A problem stands where the thing is**: an offline server in its block, a lost relay as one line on top. A toast only for what has no place, three at a time, the rest in line.
- **What cannot be taken back is asked once more**, in a dialog (`Confirm`) that names the thing, says what is lost and has the focus on the way out: ending a task, or a terminal in which something runs, taking off a server, a relay or a provider, a new key, the account, a server or a relay that shows another identity than before. It closes when it is done; when it is refused it stays, with the reason.

## Motion

Nothing moves to be seen. 120 ms for colour, 220 ms for something that arrives (a sheet from its edge, a toast). A bar does not grow, it is there: its width is layout. Only `transform` and `opacity`; none with reduced motion. No entrance of a page, no blinking, no pulsing dot. The one thing that is alive is a figure that changes.

## Parts

In `app/deck/parts/`; take them before you make one. `Button`, `LinkButton`, `IconButton` · `TextField`, `SelectField`, `Choice`, `Switch` · `Sheet`, `Confirm` · `PageHeader`, `Tabs`, `Menu` · `Meter`, `Bar`, `SessionStateView` · `Count` (how many wait), `SessionWords` (a task or terminal on two lines), `PathText` (a folder, cut in its middle) · `Empty`, `Trouble`, `useToast` · `CopyCode`, `Keys` · `format.ts` for every number a user reads.

They stand on the kit, `@ultimat3/ui`, wherever it can carry this look and does at least as much for a keyboard and a screen reader. A class of ours on a part of the kit goes through `t.on-kit`: the kit's sheets come after ours and weigh the same.

| Part | From | Why |
|---|---|---|
| `Button`, `LinkButton`, `IconButton`, `Bar`, `Keys` | kit | in our sizes; on the first picture |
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
| `site/style.css` of this repository | ours | ink, paper, rule, dim, ok, bad and mark; radius 6; the font stacks |
