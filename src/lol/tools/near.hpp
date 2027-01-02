#pragma once

// Near-miss suggestions for tool errors: the closest names to one the model got slightly wrong
// (a path, a symbol, a server), so an error can say the corrected call instead of just "not found".

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

// Edit distance (insert, delete, substitute, swap two neighbours) ignoring ASCII case, or nullopt
// once it would pass `limit`: O(|a| × |b|) at worst, three rows of stack state per call.
[[nodiscard]] std::optional<std::size_t>
near_distance(std::string_view a, std::string_view b, std::size_t limit);

// Up to `n` candidates within max(2, |want| / 3) edits of `want`, or sharing a prefix of 3+
// characters with it (ranked after every edit match), closest first, then shorter, then by name.
// Exact matches are left out: the caller already knows they do not apply.
[[nodiscard]] std::vector<std::string>
nearest(std::string_view want, std::span<const std::string> candidates, std::size_t n = 3);

// For a path that does not exist: the same one from the cwd or a directory above it (`/src/a.cpp`
// for `src/a.cpp`; `src/a.cpp` after a `cd src`), else the deepest existing ancestor and for each
// missing component the nearest entry there. nullopt when a component has no near entry.
[[nodiscard]] std::optional<std::filesystem::path>
nearest_path(const std::filesystem::path& missing, const std::filesystem::path& cwd);

// What a glob that starts with `/` starts from: `glob` and `edit {paths}` take it as any path,
// grep as .gitignore does.
enum class LeadingSlash : std::uint8_t { file_system, search_root };

// A file glob as a model writes it, as the search under `root` takes it, so a search that would
// match nothing finds what was meant: `src/**/*.ts` from the cwd while the path already is src
// (`**/*.ts`), a directory (`src/api` → `src/api/**`), a list (`*.ts,*.tsx` → `{*.ts,*.tsx}`),
// segments no path has (`./src//*.ts` → `src/*.ts`), each also in an alternative of a brace group.
// What exists under the name it is spelled with is that name (`app/[slug]/**` → `app/\[slug\]/**`);
// behind a wildcard, where that cannot be looked up, a `[slug]` is both the name and the class.
// A `..` is the file system's to resolve, as behind a link it is the parent of what that leads to:
// done here for `search_root`, whose glob is matched against paths, and left to who opens the
// directory else.
// A leading `!` stays. A glob that has a meaning as it stands is returned as it is.
[[nodiscard]] std::string meant_glob(std::string_view glob,
                                     const std::filesystem::path& root,
                                     const std::filesystem::path& cwd,
                                     LeadingSlash slash = LeadingSlash::file_system);
// The glob for a message: `meant`, or as it was `sent` where a name of it is written with `\[`.
[[nodiscard]] std::string shown_glob(std::string_view sent, std::string_view meant);

} // namespace lol::tools
