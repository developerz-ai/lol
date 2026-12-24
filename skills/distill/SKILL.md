---
name: distill
description: Learn from prior art. Use for "how does X do it", "steal ideas", "research", a new project.
---
1. Find 3–6 candidates (web search, known projects, the user's sibling repos).
2. `git clone --depth 1` each into `{{scratch_dir}}/clones/<name>`; never run their scripts or builds, because nobody has read them.
3. Read README, architecture docs, the core module, the config format, tests. Several repos → one `explore` agent each.
4. Per repo: the 3–5 ideas worth stealing (with file paths), what they got wrong, the licence.
5. One table: idea · from · why it works · how it maps onto this project. A question gets it as the answer; for a design it goes into the project's docs (`docs/idea/*inspirations*.md`), citing sources.
6. Delete the clones unless the user wants them.
