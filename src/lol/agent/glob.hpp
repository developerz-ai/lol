#pragma once

#include <string_view>

namespace lol::agent {

// Path glob as agents write them in `files_owned`, Cursor `globs` and Copilot `applyTo`:
// `**` spans directories, `*` and `?` stay inside one segment, `[abc]` classes, `{a,b}`
// alternatives. A pattern with no `/` also matches the basename at any depth (`*.ts`).
// `path` is relative and `/`-separated.
// A literal pattern (no wildcard) also owns everything below the dir it names: `src/net` and
// `src/net/` match `src/net/a.cpp`. Brace groups are matched lazily, one alternative at a time.
[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view path);

// `glob_match` without the basename rule: every pattern is anchored at the root, so `README.md`
// names only the root file. For ownership, where `README.md` must not claim `docs/README.md`.
[[nodiscard]] bool glob_match_anchored(std::string_view pattern, std::string_view path);

} // namespace lol::agent
