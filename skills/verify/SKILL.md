---
name: verify
description: Prove a change works end to end when one test is not proof. Use for "is it working", "prove it", and before calling done what crosses modules or a person runs.
---
1. Map each done-when item (no list: each thing the user asked for) to the command whose result proves it; an item with none is not proven yet.
2. The repo's gate (`bin/check`, `make check`, a `verify` script, what CI runs), output to `{{scratch_dir}}/gate.log`.
3. Exercise the real path: start the app or CLI in the background, send a real input to the changed path, read the response body or output. A 200 is not an answer; the body is.
4. Something a person sees: the `look` skill.
5. Report each command with its exit code, per done-when item.
