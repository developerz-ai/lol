# 018 — `look` is a param of `web`, with the machine's browser: the outline first, then the picture

**Context.** Nothing in lol could see what it built. A web app's agent read its HTML through `web {urls}` (main content as markdown, no script run) and could not tell a blank page, a broken layout or a console full of errors from a working one, while the seat prompts now ask it to check its product. Clicking and filling forms is what a browser MCP server does well (Playwright, Chrome DevTools); seeing a page once, cheaply, is not worth a server, and a model that cannot see pictures gets nothing from a screenshot alone. [009](009-few-parameterized-tools.md) says few tools, params over verbs, behind a measured budget.

**Decision.**
- `web {urls: ["<url>"], look: "desktop"}` opens the page in the machine's Chrome or Chromium, headless, at 1280×800; `look: "phone"` at a phone's width (390×844, mobile). `true` is taken as `"desktop"`: a string enum serves every provider's schema rules, where a boolean-or-string union does not. Several URLs, or both sizes at once (`look: "both"`), are one call and one browser, a tab each (since v1.11: one URL per call before, and every agent that asked for two lost a turn); the first four pictures are attached, any more saved and named.
- The result is text first: the final URL, the title, the page as an outline of accessibility roles and names (`heading "Pricing" level=1`, `button "Sign in"`, `textbox "Email"`), console errors and uncaught exceptions, requests that failed or answered ≥ 400; then the screenshot, attached as an image and saved under `tmp/lol/web/`. The outline costs a fraction of the picture and serves models that cannot see.
- The browser is found as lol finds `rg` and `pdftotext`: `google-chrome`, `chromium` and their usual names on `PATH`, then what `npx playwright install chromium` downloads into `~/.cache/ms-playwright`. None, or one whose system libraries are missing (Playwright's download alone: they need root) → the error says which, and the way out in one line: as root `npx playwright install --with-deps chromium` (or `install-deps`), else a browser MCP tool, else go on without and say so in the report. Where the run is not root and `sudo -n true` fails, the error names no install, only that no browser can run on this machine, and that the report says nobody has seen the pages: an agent without root spent 60 turns putting a browser together, library by library. lol bundles no browser.
- The process: owned by one object (own process group, `PR_SET_PDEATHSIG`, the tree killed when the look ends, cancelled or not), with its own temp profile under `tmp/lol/web/`, removed after the browser is gone; a profile path that already exists is refused, never reused or removed. Run as root (a container), Chrome gets `--no-sandbox`, as it refuses root otherwise: lol already runs every command the model sends as that user ([002](002-yolo-only.md)), and a renderer sandbox is not a boundary lol claims. It is driven over the DevTools protocol on a pair of pipes (`--remote-debugging-pipe`, fds 3 and 4), so it listens on no port and nothing else on the machine can drive it (a loopback websocket until v1.2: half a megabyte of code for the same calls).
- A 20 s limit for the whole look, from the browser's start to the picture; of more than four pages the next four get 20 s more (a tab Chrome does not close within 0.5 s after it ends the connection): a page that never finishes loading is the answer (read it with `web {urls}`), and a browser is too heavy to keep waiting on. This is the one wall-clock limit on a `web` call; a fetch stays bounded by silence.
- Clicking, typing and forms stay with a browser MCP server.

**Why not the alternatives.**
- *A `look` tool:* one more definition on every request of every agent, for a call most runs never make. A param costs its schema line only.
- *Bundle a headless browser:* 100+ MB in a 10 MB binary's install, and a second thing to keep patched.
- *Screenshot only (`chrome --screenshot`):* no console errors, no failed requests, and nothing for a model without vision.
- *Playwright as a dependency:* Node at run time, and a version to pin; the DevTools protocol is what Playwright speaks anyway.

**Consequences.**
- The `web` schema grows by the `look` param (`desktop` or `phone`), inside the tool block budget (`tests/tools_surface_test.cpp`); 15 § 3's `web` row names it.
- A machine without Chrome or Chromium gets the error with the install line; CI tests use a fake browser that speaks the protocol.
- `prompts/` and `skills/` may name `web {urls, look}` for checking a built page.

2026-12-20
