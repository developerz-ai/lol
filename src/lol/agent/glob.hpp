#pragma once

#include <string_view>

namespace lol::agent {

// Path glob as agents write them in `files_owned`, Cursor `globs` and Copilot `applyTo`:
// `**` spans directories, `*` and `?` stay inside one segment, `[abc]` classes, `{a,b}`
// alternatives. A pattern with no `/` also matches the basename at any depth (`*.ts`).
// `path` is relative and `/`-separated.
[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view path);

} // namespace lol::agent
