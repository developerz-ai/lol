# API

> established by the developerz.ai maintainer agent for the maintainers of this repository from what onboarding read and ran in this repo, then owned by
> its maintainers. Correct it in place; setup never overwrites a page that exists.

No HTTP API is served in M0. The CLI surface is specified in docs/idea/01-cli.md and parsed in src/lol/cli.cpp: `-v` version, `-h` help, `init`, `update`, `models <profile>`, `-m <model>`, `-p` headless, `-c` resume last, `-r [n]` resume picker, `-w <worktree>`, `--` end of flags, positional words joined into one prompt. Provider dialects (Anthropic, OpenAI chat/responses) are designed but unbuilt; see docs/idea/15-contracts.md and docs/idea/02-providers-and-profiles.md. Models come live from each provider; config holds only url + key.
