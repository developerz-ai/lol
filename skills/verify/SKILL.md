---
name: verify
description: Prove a change works before claiming done. Use before any "done", or for "verify", "is it working", "check it".
---
1. Narrowest check first: the tests for the files you changed.
2. Full gate once (the repo's `bin/check`/`make check`/`verify` script/CI command), output to `{{scratch_dir}}/gate.log`; grep the file, don't re-run to filter.
3. Exercise the real path: start the app/CLI in the background, send a real input to the changed path, read the response body / output. A 200 is not an answer; the body is.
4. UI change: drive it in a real browser (Playwright MCP if present) and look at it.
5. Stop everything you started.
6. Report each command with its exit code. Never "should work".
