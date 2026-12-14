---
name: distill
description: Learn from prior art fast. Use for "check how X does it", "inspire from", "steal ideas", "research", new-project setup.
---
1. Find 3–6 candidates (web search, known projects, the user's sibling repos in ~/workspace).
2. `git clone --depth 1` each into `{{scratch_dir}}/clones/<name>`; never run their scripts or builds.
3. Read README, architecture docs, the core module, the config format, tests. Fan out one `explore` agent per repo when there are many.
4. Extract per repo: the 3–5 ideas worth stealing (with file paths), what they got wrong, licence.
5. Distill into one table: idea · from · why it works · how it maps onto this project. Write it into the project's docs (`docs/idea/*inspirations*.md`), citing sources.
6. Delete the clones when done unless the user wants them.
