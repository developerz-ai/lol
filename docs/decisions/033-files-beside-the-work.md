# 033 — Files beside the work: an IDE's looks without an IDE, in the dark

**Context.** [029](029-web-and-relay.md) said that files are what the user does not want to look at. That holds for reading code all day. It does not hold for the minute in which somebody asks "what is it doing to my repository": for that they opened JetBrains or VS Code over SSH, because the files window showed names in colours and no change, edited without colours, and could make no file. What they miss there is little and always the same: which files changed, what changed in them, is that line right, rename this, where is that word.

**Decision.**
- **Two sidebars.** Left, everything that runs, on every server. Right, slimmer, the repository of what is in front: branch, pull request, changed files; for a task its facts below. There from the start, both can be dragged and hidden. The third column a task had is gone.
- **The page compares, the server only tells.** The relay sends a file as the last commit has it, and the page makes the difference with what is there or was typed. One answer serves the marks beside the lines, the view of the changes and rolling one place back, and it is right while somebody types.
- **The editor stays a text field**, laid over the painted lines, so that editing has the colours, numbers and marks of reading.
- **Making, renaming, moving, deleting** files and folders is in the tree. Deleting asks and is final; the relay refuses what nobody means.
- **One theme, dark.** No switch, no second set of pictures, colours and contrasts to keep true.

**Why not the alternatives.**
- *CodeMirror or Monaco*: 150 kB to several MB for multiple cursors and completion, which nobody came for, with their own keys, styles and accessibility beside the page's. The field and the painter are there already.
- *`git diff` on the server*: it knows nothing of a draft, each view would be another form of its text to read, and rolling back a place would need `git apply` in a folder an agent works in.
- *Watching the folder* (inotify): a program or a channel kept on every server for each open page. A question every four seconds costs less, and stops when nobody looks.
- *A trash for deleted files*: a server's disk is full more often than a file is missed, and most of what is deleted is in git, as the question says.
- *A commit button, staging, branches to switch*: that is lol's work, or the terminal's, two keys away.

**Consequences.** 19 § Files, git, code is told anew. The protocol has seven more calls; an older relay does not know them, and the page then goes without what needs them and says so. The deck's script grows by the window, which is loaded when it is opened. A reader who needs a light page has the browser's own means.

2026-12-31
