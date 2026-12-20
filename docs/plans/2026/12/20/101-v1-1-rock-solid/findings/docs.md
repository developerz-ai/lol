# Findings: docs true, v1.1.0 out

| ID | Where | Fix |
|---|---|---|
| QA4 P1 | `docs/guide/reviews-and-ci.md:12,15-20` | Says lol never merges past branch rules; an admin's lol does ([decision 007](../../../../../../decisions/007-admin-merge-opt-in.md)) → say so, and: use a login without admin rights where an approval must hold |
| QA11 | `README.md` numbers, `guide/{upgrading,trouble,long-runs,scripts}.md`, `16-systems-tricks.md` data structures, `12-architecture.md`, the two indexes | Match the code; a test compares the README table with `bench/baseline.json` |
| QA12 | `docs/guide/` | New: lol in CI (a whole GitHub Actions job, exits 3 and 4) · provider recipes (multi-ai-router first: URL, key, pools, what is cached; OpenRouter, z.ai, DeepSeek, Ollama, vLLM) · fallbacks move to `models-and-cost.md` |
| — | `00-thesis.md` § Limits | Remove what this plan closes; add what it leaves |
