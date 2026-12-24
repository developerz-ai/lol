#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

[[nodiscard]] bool has_wildcard(std::string_view pattern);

// The literal directories in front of the first wildcard, which every path it matches lies in:
// `src/net/**` → `src/net`, `src/a*` → `src`, `*.md` → "". A path → itself.
[[nodiscard]] std::string_view literal_prefix(std::string_view pattern);

// Is there a path both patterns match (glob_match_anchored)? Exact: the two patterns' automata
// are walked side by side, so `**/*.test.ts` and `src/**/*.cpp` never meet while `**/*.test.ts`
// and `src/**` do. nullopt when a pattern has more `{a,b}` alternatives than are expanded
// (kOverlapAlternatives): the caller decides on the files that exist instead.
[[nodiscard]] std::optional<bool> globs_overlap(std::string_view a, std::string_view b);

inline constexpr std::size_t kOverlapAlternatives = 256;

// The brace-free patterns `pattern` spells (`{a,b}/*.h`: `a/*.h`, `b/*.h`); nullopt = more than
// kOverlapAlternatives.
[[nodiscard]] std::optional<std::vector<std::string>> glob_alternatives(std::string_view pattern);

// Does `pattern` spell at most kOverlapAlternatives brace-free patterns? Matching one with more
// costs time exponential in its groups: refused where a glob comes in (claims, rule files).
[[nodiscard]] bool glob_expands(std::string_view pattern);

} // namespace lol::agent
