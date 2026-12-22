---
name: look
description: Look at what a person will see and fix it until it is right. Use after changing a page, a screen or a CLI's output, and for "make it nice", "it's ugly".
---
Tests prove the code; looking proves what a person meets. Loop until a look finds nothing:
1. Run it as they will: start the app or command in the background, open the page, call the CLI with real input.
2. Look. A page: `web {urls:["<url>"], look:"desktop"}`, then `look:"phone"`; it returns the outline, console errors and failed requests, then the picture. Output on a terminal: read it at 80 columns.
3. Fix what is broken or ugly: cut text, overlap, misalignment, unlabelled controls, low contrast, raw errors or stack traces, jargon a user would not know. Follow the design already there; with none, one plain system, real content (never lorem ipsum), labels, focus, contrast.
4. Look again at the edges: empty (first run, no data), long (a long name, 1,000 rows), narrow (phone width, a small terminal), error (bad input, the network down). Each ends in a clear state or message.
5. Report what you looked at (URL or command, widths), what you fixed, and the picture's path.
