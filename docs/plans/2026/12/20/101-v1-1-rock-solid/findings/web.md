# Findings: `web`: read it, and look at it

| ID | Where | Problem → hint | Test |
|---|---|---|---|
| FT12 P1 (= TS5) | `fetch.hpp:35` | Localhost is cached for 15 min, with `raw: true` too, so a fix looks like it failed → never cache loopback and private hosts; elsewhere say `cached N min ago`. 15 § 3a | two fetches, two requests |
| FT7 P1 | `html.cpp:87,98,530,578` | Whole pages vanish (`has-sidebar`, a page in a `<form>`, rows in divs) → whole class names; never drop an ancestor of `main`/`article`; under 30 % of the visible text → the body | the three pages |
| FT13 P1 | `html.cpp:578`, `fetch.cpp:233` | 2.6 MB of HTML holds the agent for 25 s → one bottom-up pass, off the agent's strand, cancellable | time ratio on 4× the size |
| TS12 P2 | `fetch.cpp` | A JavaScript page reads as empty; a picture URL is saved as `.bin` → say why and name the next call; show the picture | both |
| FT22-24 P2 | `html.cpp:1192`, `fetch.cpp:482` | A 30 min meta refresh is followed; `Zürich` in a URL is refused; the charset is ignored → follow ≤ 5 s; percent-encode; Latin-1 and Windows-1252 | each |
| FT34 P3 | `fetch.cpp` `Settle` | Cancelling the first caller cancels the others on that URL → the next waiter takes over | two callers |

## `look`: see the product
`web {urls, look: true}` opens the page in the machine's Chrome or Chromium, as lol uses `rg` and `pdftotext` when they are there. Why: nothing in lol can see what it built, and the prompts (seat prompts) now ask it to.
- Result, text first: title, the page as an outline of roles and names, console errors, failed requests, then the screenshot (1280×800; phone width with `"look": "phone"`).
- The outline costs a fraction of a picture and serves models that cannot see.
- No browser on PATH: `no Chrome or Chromium: npx playwright install chromium, or a browser MCP`.
- Clicking and forms stay with MCP. It is a param, not a tool: decision 018 amends [009](../../../../../../decisions/009-few-parameterized-tools.md). +138 B of schema.
- Process: own temp profile, killed and removed by its owner, 20 s limit.
