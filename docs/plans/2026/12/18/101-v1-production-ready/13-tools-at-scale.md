# 13 — tools at scale (wave C)

Depends on: wave B merged (06's mmap read and parallel walk). Owns:
- `src/lol/tools/{grep,glob,walk,read,edit,write,bash,executor,output,state,builtin}.*`
- `src/lol/tools/forge/**`
- `src/lol/tools/index*` (new)
- `src/lol/store/heavy.*`
- `tests/tools_*`
- `docs/decisions/013-*.md`

## Steps
1. **Caps scale with the window.**
   - Step output (60 KB) and the read page (48 KB) scale with the model window (`executor.hpp:21-22`, `read.cpp:29`).
   - A read pages up to the remaining step budget instead of spilling.
   - A read that spilled is not recorded as "read".
2. **Prune only what git ignores.**
   - `build`, `target`, `dist` and `coverage` are pruned only when git ignores them or they are untracked, with a note `[N dirs pruned: …]` (`walk.cpp:641-657`, `grep.cpp:354-370`).
   - `vendor/`, `third_party/` and `*.min.js` are pruned when untracked or generated.
3. **Faster grep.**
   - The glob is pushed into rg (root prefix plus `--glob`).
   - Stream rg's output and kill it after max plus context, reporting `200+` (`grep.cpp:341-413`).
   - The fallback grep stops at its budget (`:139-146`).
4. **One glob walk.** One walk matches every brace alternative (`glob.cpp:66-91`). Precompiled gitignore rules give a fast path (`walk.cpp:328-336`).
5. **Large files.**
   - Edit and write handle files over 5 MiB through span rewrite: pread, write, atomic rename (`fs.hpp:47`).
   - A cached line-offset index per inode, size and mtime makes paging O(page).
   - xxh3 replaces the byte-wise FNV (`state.cpp:95-104`). If that needs a new vcpkg dependency, use the simd kernels instead.
6. **Multi-file edit.**
   - `edit` gains a `paths` glob mode: a literal or regex replace, a dry-run count, all-or-nothing, and `FileState` updated.
   - Params over verbs (decision 009). Write decision record 013 first.
7. **`read {diff: "base..head"}`.**
   - It lists files by churn, then pages one file's hunks. No `gh pr diff` size limit applies.
   - This is one param, not a new tool.
8. **Secret scan is streamed** through `walk_diff` with `-U0`. No 8 MiB refusal, and no 30 s cap on huge repos (`bash.cpp:38-39,106-110`).
9. **Heavy classifier.**
   - Classify on the command word after read-only prefixes, so `grep -r test` is light (`bash.cpp:25-33`).
   - A single-file test gets a light class with a larger slot pool (`store/heavy.cpp:15-22`).
10. **Forge at scale.**
    - `pr threads` takes `offset/limit/path` and gives a per-file summary first (`forge/threads.cpp`).
    - The changed-file list is paged above 100 files (`forge/status.cpp:69`).
11. **`FileState`** keeps an LRU instead of a hard cap of 4,096 paths (`state.hpp:59`).
12. **Symbol index.**
    - A lazy definitions and references index, keyed by blob oid, cached under `tmp/lol/index/`, so no `lol.db` migration is needed.
    - It is a per-language regex table first (no new dependency), rebuilt incrementally from `git ls-files -s`.
    - Files that `git status --porcelain` reports dirty or untracked are keyed by their working-tree content hash, so an unstaged rename is found at once.
    - Test: `grep {def}` finds the new name and not the old right after an unstaged edit.
    - Exposed as `grep {def: "Name"}` and `grep {refs: "Name"}` (params over verbs).
    - Keep it only if the eval tasks show fewer steps and lower cost. tree-sitter through vcpkg is a later option.

## Tests
- `ctest -R tools`. Fixtures:
  - a 100k-file tree
  - a 200 MB file
  - a tracked `build/` dir
  - a codemod across 2k files
  - a 10 MB staged commit
  - `grep -r test` that does not queue
  - `def`/`refs` lookups on this repo
- `tests/tools_surface_test.cpp` keeps the schema budget.

## Done when
- The tests above pass. A bench added in `bench/kernels.cpp` shows grep and glob over 100k files at least 3× faster than before.
