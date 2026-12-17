# Decisions

One record per one-way door. Format: context · decision · consequences · date.

| # | Decision |
|---|---|
| [001](001-cpp23-single-binary.md) | C++23, one static binary |
| [002](002-yolo-only.md) | Yolo is the only mode: no permission system |
| [003](003-five-commands.md) | Five commands (`/planx`, `/feature`, `/init`, `/resume`, `/model`); /goal folded into /feature |
| [004](004-claude-dir-is-home.md) | `.claude/` is the project dir; `~/.lol/lol.db` is the user state |
| [005](005-linux-first.md) | Linux first; macOS after v1 |
| [006](006-site-generator.md) | The Pages site is a dependency-free Bun script, not an Ultimate app |
| [007](007-admin-merge-opt-in.md) | lol never merges past the owner's gates (`gh --admin` is never used), and reviews by itself when the repo's review bot does not come |
| [008](008-dev-scripts-in-bun.md) | The bin/ scripts' logic is Bun TypeScript (scripts/), tested and type-checked; bin/ stays thin |
| [009](009-few-parameterized-tools.md) | Few parameterized tools split by effect (`pr`/`pr_write`, `web`, a 4-tool MCP gateway) behind a byte budget |
| [010](010-no-undo.md) | No `/undo` and no copies of edited files: git, branches and PRs protect the work |
| [011](011-bug-report.md) | `/bug` and `lol bug` write a report from an allowlist; the user sends it, lol never does |
| [012](012-auto-staff-on-an-open-index.md) | Auto staff picks models on Epoch's open index (CC BY 4.0): quality is the floor, cost is optimised above it |
