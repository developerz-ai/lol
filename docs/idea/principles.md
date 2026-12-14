# Principles

> established by the developerz.ai maintainer agent for the maintainers of this repository from what onboarding read and ran in this repo, then owned by
> its maintainers. Correct it in place; setup never overwrites a page that exists.

From AGENTS.md and docs/decisions/: docs/idea/ is the spec, change it first in the same PR; simple but powerful (new flag or command needs a decision record); yolo only, never ask (docs/decisions/002-yolo-only.md); RAII everything, std::expected for failure, arena per turn, budgets are tests; tests next to behaviour with failure case first (tests/<module>_test.cpp); prompts and skills are product; no private names in a public repo; one checkout with disjoint file sets, worktrees only under .claude/worktrees/; done means merged and re-verified, never describe unbuilt behaviour as existing.
