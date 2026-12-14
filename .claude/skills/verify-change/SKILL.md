---
name: verify-change
description: "Use before every commit or PR in lol: prove the change with the repo's own gate, inner loop first, bin/check last."
---

# Verify a change in lol

| Step | Command | Notes |
|---|---|---|
| setup | `bin/setup` | toolchain check; bootstraps vcpkg into `${VCPKG_ROOT:-~/.cache/lol-vcpkg}`. Re-run after a `vcpkg.json` change |
| inner loop | `heavy cmake --build --preset debug && ctest --preset debug -R <name> -LE "slow\|e2e"` | seconds; ccache + mold |
| run | `bin/dev <args>` | debug build + run: `bin/dev -v`, `bin/dev -p "…"` |
| gate | `heavy bin/check` | format, clang-tidy, ASan+UBSan+LSan `-Werror` build, all tests, TSan concurrency tests. CI runs exactly this |

## Exit codes of `bin/check`
| Exit | Means |
|---|---|
| 0 | the change passes |
| 75 | a tool or precondition is missing: the gate refused to grade. Blame the environment, not the change |
| 79 | a scoped run (`bin/check <paths>`) passed everything it ran; CI grades the rest. A pass, not a red |
| other | red: fix the cause |

## Several agents in one checkout or box
Each agent runs the inner loop on its own paths. `bin/check` is the whole-repo gate: run it once at the end, under `heavy`, by whoever owns the branch. Never use a check that diffs the working tree to decide what to run: it would grade the other agents' half-written files.

## Rules
1. Write the failing test first; a green that never went red proves nothing.
2. Run the gate once, with its output saved to `tmp/lol/gate.log`. Grep the log rather than re-running to filter.
3. Red → fix the root cause. Never loosen a warning, a tidy check or a test.
4. Exercise the real path too: `bin/dev` with a real input and the recorded-provider fixtures. Report what you saw.
5. Stop everything you started. `git status` is clean apart from your change.
