#pragma once

// The directory walk grep's fallback and glob share (16 § FS essentials "Walk"): .gitignore scopes
// loaded as the walk descends (git-exact matching, deepest scope wins), ignored directories never
// entered, .git never entered, fixed prunes, no symlinks followed.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::search {

// wildmatch as git uses it for .gitignore: `*` and `?` stop at '/', `**` crosses directories
// (`a/**/b` also matches `a/b`), `[...]` classes with `!`/`^` negation and ranges, `\` escapes.
[[nodiscard]] bool wildmatch(std::string_view pattern, std::string_view path);

// `{a,b}` alternatives expanded (nested braces too); a pattern without braces is returned as is.
// More than 1024 alternatives is an error, never a partial list.
[[nodiscard]] std::expected<std::vector<std::string>, std::string>
expand_braces(std::string_view pattern);

// The longest leading run of '/'-separated segments with no glob metacharacter, and the rest:
// "src/api/**/*.ts" → {"src/api", "**/*.ts"}.
struct GlobSplit {
    std::string prefix;
    std::string rest;
};

[[nodiscard]] GlobSplit split_glob(std::string_view pattern);

// The rules of one ignore file, matched against paths relative to that file's directory.
class IgnoreRules {
public:
    [[nodiscard]] static IgnoreRules parse(std::string_view text);

    // nullopt: no rule matched; true: ignored; false: re-included by a `!` rule. Last match wins.
    [[nodiscard]] std::optional<bool> match(std::string_view rel, bool is_dir) const;

    [[nodiscard]] bool empty() const noexcept { return rules_.empty(); }

private:
    struct Rule {
        std::string pattern;
        bool negate = false;
        bool dir_only = false;
        bool anchored = false;
    };

    std::vector<Rule> rules_;
};

// Directory names never entered below the walk root (heavy, generated or credential dirs).
[[nodiscard]] bool pruned_name(std::string_view name) noexcept;

struct WalkOptions {
    std::filesystem::path root;              // a directory
    std::vector<std::filesystem::path> skip; // absolute dirs never entered (lol's scratch dir)
    bool gitignore = true;
    // The root is a glob's literal prefix, not a path the caller named: skip it when an
    // enclosing .gitignore ignores it (or a directory between it and the repo), as a walk from
    // the top would.
    bool root_may_be_ignored = false;
    // Outside a repo: the directory the caller searched from (a glob's base). Ignore files from it
    // down to the root apply, so `gen/*.ts` hides what `**/*.ts` from the base hides.
    std::filesystem::path ignore_base{};
};

struct WalkEntry {
    std::filesystem::path path; // absolute
    std::string rel;            // relative to the walk root, '/'-separated
};

struct WalkStats {
    std::size_t files = 0;
    std::size_t unreadable_dirs = 0; // reported to the model, never silently dropped
};

// Calls on_file for every regular, non-ignored file in a deterministic (sorted) order; on_file
// returns false to stop early.
WalkStats walk(const WalkOptions& options, const std::function<bool(const WalkEntry&)>& on_file);

// Display form of a result path: relative to the session cwd when inside it, else absolute.
[[nodiscard]] std::string display_path(const std::filesystem::path& abs,
                                       const std::filesystem::path& cwd);

// ---- grep: two engines, one result shape, one renderer ---------------------------------------

struct GrepQuery {
    std::string pattern;
    std::filesystem::path root; // absolute; a directory or one file
    std::string glob;           // rg --glob semantics; "" = every file
    int context = 0;
    bool case_insensitive = false;
    std::filesystem::path cwd;     // result paths are shown relative to it
    std::filesystem::path scratch; // never searched (lol's own logs)
    std::size_t max = 0;           // match lines kept (0 = all); later matches are only counted
};

struct HitLine {
    std::uint64_t number = 0;
    std::string text;
    bool match = false; // false: a context line
};

struct FileHits {
    std::string path; // display form
    std::vector<HitLine> lines;
};

struct GrepFindings {
    std::vector<FileHits> files;
    std::vector<std::string> notes; // partial results, unreadable paths: said, never dropped
    std::size_t omitted = 0;        // matches counted past GrepQuery::max, their text not kept
    bool context = false;  // context lines were asked for: gaps get a `--` line, as rg prints them
    int context_lines = 0; // how many: kept after the last match shown when max cuts the rest
};

// The Boost.Regex engine over walk(); used when rg is not on PATH (and by tests directly).
[[nodiscard]] std::expected<GrepFindings, std::string> grep_fallback(const GrepQuery& query);
// `rg --json` output → findings (exposed for tests over recorded output).
[[nodiscard]] GrepFindings parse_rg_json(std::string_view json_lines);
// `path:line:text` for matches, `path-line-text` for context, `--` between context groups; at most
// `max` match lines, then "N more matches; …".
[[nodiscard]] std::string render_grep(GrepFindings findings, std::size_t max);

} // namespace lol::tools::search
