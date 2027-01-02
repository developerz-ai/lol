#pragma once

// The directory walk grep's fallback and glob share (16 § FS essentials "Walk"): .gitignore scopes
// loaded as the walk descends (git-exact matching, deepest scope wins), ignored directories never
// entered, .git never entered, fixed prunes, no symlinks followed but those the call names (the
// root, a glob's literal prefix). Directories are read by a few worker threads that steal from each
// other; files still reach the caller one at a time, in the sorted order a single-threaded walk
// gives.

#include <boost/asio/any_io_executor.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools::search {

// wildmatch as git uses it for .gitignore: `*` and `?` stop at '/', `**` crosses directories
// (`a/**/b` also matches `a/b`), `[...]` classes with `!`/`^` negation and ranges, `\` escapes.
[[nodiscard]] bool wildmatch(std::string_view pattern, std::string_view path);

// `{a,b}` alternatives expanded (nested braces too), as a shell does: `{x}` stays as it is. A
// pattern without braces is returned as is. More than 1024 alternatives is an error, never a
// partial list.
[[nodiscard]] std::expected<std::vector<std::string>, std::string>
expand_braces(std::string_view pattern);
// The same for a file glob, as rg has it: `*.{c}` is `*.c`.
[[nodiscard]] std::expected<std::vector<std::string>, std::string>
expand_glob(std::string_view pattern);

// The longest leading run of '/'-separated segments with no glob metacharacter, and the rest:
// "src/api/**/*.ts" → {"src/api", "**/*.ts"}.
struct GlobSplit {
    std::string prefix;
    std::string rest;
};

[[nodiscard]] GlobSplit split_glob(std::string_view pattern);

// The rules of one ignore file, matched as git does against paths relative to that file's
// directory.
class IgnoreRules {
public:
    [[nodiscard]] static IgnoreRules parse(std::string_view text);

    // nullopt: no rule matched; true: ignored; false: re-included by a `!` rule. Last match wins.
    [[nodiscard]] std::optional<bool> match(std::string_view rel, bool is_dir) const;

    [[nodiscard]] bool empty() const noexcept { return rules_.empty() && !rg_differs_; }

    // A line of the file means something else to rg than to git: a lone `!` (nothing to git; to rg
    // it brings back every name), a class with a name in it (`[[:digit:]]`) or a brace, which is
    // one to git.
    [[nodiscard]] bool rg_differs() const noexcept { return rg_differs_; }

private:
    enum class Shape : std::uint8_t {
        general, // `fixed`, then wildmatch of the rest
        literal, // the whole name or path
        suffix,  // `*.ext`: a basename that ends so
        prefix,  // `name*`: a basename that starts so
    };

    struct Rule {
        std::string fixed;   // the literal part
        std::string pattern; // of a general rule: what follows it
        Shape shape = Shape::general;
        bool negate = false;
        bool dir_only = false;
        bool anchored = false;
    };

    [[nodiscard]] static bool hit(const Rule& rule, std::string_view rel, std::string_view name);

    std::vector<Rule> rules_;
    bool rg_differs_ = false;
};

// Directory names never entered below the walk root, tracked or not (dependency trees, caches,
// credential dirs).
[[nodiscard]] std::span<const std::string_view> pruned_names() noexcept;
[[nodiscard]] bool pruned_name(std::string_view name) noexcept;
// Directory names entered only when git tracks something in them (build output, vendored code):
// untracked, they are pruned and named in WalkStats::pruned.
[[nodiscard]] std::span<const std::string_view> prunable_names() noexcept;
[[nodiscard]] bool prunable_name(std::string_view name) noexcept;
// A minified bundle (`*.min.js`): skipped unless git tracks it.
[[nodiscard]] bool prunable_file(std::string_view name) noexcept;

// What git tracks among the prunable names, relative to the walk root ('/'-separated): a prunable
// directory is entered when it is in `dirs`, a prunable file kept when it is in `files`. Both
// sorted. No Tracked at all (outside a repo, git missing): every prunable is pruned.
struct Tracked {
    std::vector<std::string> dirs;
    std::vector<std::string> files;
};

// Which directories a walk enters (glob's literal prefixes): `no` never, `yes` by the usual rules,
// `named` even when its name is pruned or it is a link to one (the caller spelled it out;
// .gitignore still applies).
enum class Enter : std::uint8_t { no, yes, named };

// The directories on the way to, or below, one of `prefixes` (walk-root-relative, '/'-separated;
// "" = everything). A prefix and the directories leading to it are `named`.
class PrefixGate {
public:
    explicit PrefixGate(std::vector<std::string> prefixes);

    [[nodiscard]] Enter operator()(std::string_view rel_dir) const;

    [[nodiscard]] bool everything() const noexcept;

    [[nodiscard]] const std::vector<std::string>& prefixes() const noexcept { return prefixes_; }

private:
    std::vector<std::string> prefixes_;
};

// Helpers stop listing ahead of the callback once this many entries wait to be emitted (each
// listing in flight may still add one directory's entries): memory stays bounded however slow
// the callback is.
inline constexpr std::size_t kWalkAhead = std::size_t{1} << 16U;

// The files a directory hides others with, each over those before it wherever they lie, as rg has
// it: git's, `.ignore`, which every search tool since ag reads, and rg's own.
[[nodiscard]] std::span<const char* const> ignore_files() noexcept;

// Whose ignore files a walk goes by: the root's and those below it, with those above the root and
// info/exclude (`all`) or without (`own`), or nobody's.
enum class Rules : std::uint8_t { all, own, none };

struct WalkEntry {
    const std::filesystem::path& root; // the walk's
    std::string_view
        rel; // relative to the walk root, '/'-separated; good until the callback returns
    std::int64_t mtime_ns = 0;        // with WalkOptions::mtime
    std::shared_ptr<void> prepared{}; // what WalkOptions::prepare made of it

    [[nodiscard]] std::filesystem::path path() const { return root / rel; }
};

struct WalkOptions {
    std::filesystem::path root;                // a directory
    std::vector<std::filesystem::path> skip{}; // absolute dirs never entered (lol's scratch dir)
    Rules rules = Rules::all;
    // The root is a glob's literal prefix, not a path the caller named: skip it when an
    // enclosing .gitignore ignores it (or a directory between it and the repo), as a walk from
    // the top would.
    bool root_may_be_ignored = false;
    // Outside a repo: the directory the caller searched from (the cwd, a glob's base). Ignore files
    // from it down to the root apply, so `gen/*.ts` hides what `**/*.ts` from the base hides.
    std::filesystem::path ignore_base{};
    // What git tracks among the prunable names (null: prune them all).
    std::shared_ptr<const Tracked> tracked{};
    std::optional<PrefixGate> enter{}; // which directories to enter (default: all)
    // Which files to hand to on_file (default: all). Run on the worker threads, so thread-safe.
    std::function<bool(std::string_view rel)> keep{};
    // Run on a worker for each kept file, side by side: what can be done before the file's turn
    // comes (reading it). Its answer is on_file's WalkEntry::prepared; when it throws, that stays
    // null and the file counts among WalkStats::unreadable.
    std::function<std::shared_ptr<void>(const WalkEntry&)> prepare{};
    bool mtime = false;     // fill WalkEntry::mtime_ns (one fstatat per kept file, on a worker)
    std::uint64_t over = 0; // only files of more bytes than this (0: every file; one fstatat too)
    bool name_ignored = false; // fill WalkStats::ignored
    // Where helpers list directories (the blocking pool; empty: the caller alone), how many
    // workers at most counting the caller (0: one per core, at most 8), and the caller's stop.
    boost::asio::any_io_executor pool{};
    std::size_t threads = 0;
    std::stop_token stop{};
    std::size_t ahead = kWalkAhead; // see there
    // Counts the times a helper was held back by `ahead`: how a test knows the limit was reached.
    std::atomic<std::size_t>* held_back = nullptr;
};

// Names for a note: how many there are, and the first few of them in order. A tree with 100,000
// such names costs a count.
struct FirstFew {
    static constexpr std::size_t kNamed = 5;
    std::size_t count = 0;
    std::vector<std::string> names{};

    void add(std::string_view name);
    void add(const FirstFew& more);
    [[nodiscard]] std::string list() const; // "a, b and 7 more"
};

// The newest `most` files of a walk and how many it saw: the oldest one kept is on top of a heap,
// so a tree of any size costs `most` entries.
class NewestFiles {
public:
    struct File {
        std::string path;
        std::int64_t mtime_ns = 0;
    };

    explicit NewestFiles(std::size_t most) : most_(most) {}

    void add(std::string_view path, std::int64_t mtime_ns);

    [[nodiscard]] std::size_t seen() const noexcept { return seen_; }

    // Newest first, those of one time by path. Takes them out.
    [[nodiscard]] std::vector<File> take();

private:
    std::size_t most_;
    std::size_t seen_ = 0;
    std::vector<File> heap_;
};

struct WalkStats {
    std::size_t files = 0;
    std::size_t unreadable = 0; // directories, and files `prepare` threw on: said, never dropped
    FirstFew pruned{};          // prunable dirs left out because git tracks nothing there
    // What an ignore file hides: files `keep` takes in the directories walked, and directories
    // `enter` names (with a `/`; "" is the root).
    FirstFew ignored{};
    bool rg_differs = false;    // IgnoreRules::rg_differs of an ignore file it went by
    bool nested = false;        // a repository below the root, where git's rules around it end
    std::size_t peak_ahead = 0; // the most entries ever listed and not yet emitted
};

// Calls on_file for every regular, non-ignored file in a deterministic (sorted) order, on the
// calling thread; on_file returns false to stop early (the workers stop too).
WalkStats walk(const WalkOptions& options, const std::function<bool(const WalkEntry&)>& on_file);

// The directory at or above `dir` (absolute) with a `.git`; empty outside a repository.
[[nodiscard]] std::filesystem::path enclosing_repo(const std::filesystem::path& dir);
// A work tree's own git directory: its `.git`, or what that file names in a linked worktree or a
// submodule. Empty when `.git` is neither. One small read, no git process.
[[nodiscard]] std::filesystem::path git_dir(const std::filesystem::path& tree);

// The rules for a search of a directory the call names. A directory git ignores (a build output,
// `log/` under `/log/*`, a new project below the `*` of a repository at $HOME) would be empty by
// the rules that hide it, and "no matches" untrue: those are left out, and only those. Lists the
// root alone.
[[nodiscard]] Rules rules_for(const std::filesystem::path& root,
                              const std::filesystem::path& ignore_base = {});

// Whether a walk of options.root with root_may_be_ignored would skip it: the enclosing ignore
// files (from options.ignore_base outside a repo) ignore the root or a directory above it. Reads
// those files alone, never the tree below the root.
[[nodiscard]] bool root_ignored(const WalkOptions& options);

// "N dirs pruned: build, a/dist and 7 more (…)", or "" when none was; the tools show
// it in brackets.
[[nodiscard]] std::string pruned_note(const FirstFew& pruned);

// lol's own state dir (~/.lol: provider keys, sessions, logs) as $HOME spells it and with links
// resolved; empty without HOME. A dotfiles repo at $HOME holds it: every walk skips it, and read,
// glob and grep refuse a path inside it, so its keys never reach a model.
[[nodiscard]] std::vector<std::filesystem::path> lol_state_dirs();
// lol's files outside that dir: when ~/.lol/config.toml links into a dotfiles repo, the file it
// names and the `.bak` lol saves beside it (both hold provider keys). Empty when it is no link.
[[nodiscard]] std::vector<std::filesystem::path> lol_state_files();
// Whether `path` is `dir` or below it, both lexically normal (`dir/..x` is below; `dir/../x` not).
[[nodiscard]] bool within(const std::filesystem::path& path, const std::filesystem::path& dir);
// Whether `path` (absolute) is that dir, inside it, or one of those files, in any spelling.
[[nodiscard]] bool in_lol_state(const std::filesystem::path& path);
// The refusal a tool gives for such a path (`shown` as the call named it).
[[nodiscard]] std::string lol_state_refused(std::string_view shown);

// A listed name as one line of valid UTF-8: as is when it is printable text, else in double
// quotes with C escapes (`"new\nline.txt"`, `"bad\xff.txt"`), as `git status` shows such names. A
// quoted name always starts with '"'; one line of tools output stays one path.
[[nodiscard]] std::string quoted_name(std::string_view name);
// The note a listing adds once when it quoted a name (`example` is the first one quoted).
[[nodiscard]] std::string quoted_note(std::string_view example);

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
    std::size_t max = 0;           // match lines kept (0 = all); the search stops at the next one
    std::shared_ptr<const Tracked> tracked{}; // what git tracks among the prunable names
    Rules rules = Rules::all;                 // rules_for(root)
    boost::asio::any_io_executor pool{};      // the walk's helpers (WalkOptions::pool)
    std::stop_token stop{};
    const config::Scrubber* known = nullptr; // whose keys no cut line goes through (Services)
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
    bool more = false;              // a match past GrepQuery::max exists; the search stopped there
    bool context = false;  // context lines were asked for: gaps get a `--` line, as rg prints them
    int context_lines = 0; // how many: kept after the last match shown when max cuts the rest
};

// rg --glob semantics: positives whitelist, `!` negatives exclude; no '/' → basename at any depth,
// a leading '/' anchors at the search root.
class GlobFilter {
public:
    explicit GlobFilter(std::string_view glob);

    [[nodiscard]] bool keep(std::string_view rel) const;

    // What a search may narrow to before it reads a file: the literal directory prefixes the
    // positives start with ("" = anywhere), and the basename patterns every file they keep must
    // match (empty: no such pattern covers them all). Both supersets: keep() still decides.
    struct Narrowing {
        std::vector<std::string> prefixes;
        std::vector<std::string> names;
    };

    [[nodiscard]] Narrowing narrowing() const;

private:
    std::vector<std::string> positives_;
    std::vector<std::string> negatives_;
};

// Streams `rg --json` output into findings: keeps the lines of files `keep` accepts, at most
// `max` matches (0 = all), and once a match past max is seen, the context after the last kept
// one; then feed() returns false (enough: the caller kills rg).
class RgCollector {
public:
    // `known`: as in GrepQuery.
    RgCollector(std::size_t max,
                int context,
                std::function<bool(std::string_view path)> keep,
                const config::Scrubber* known = nullptr);

    // Any slicing of the output; false once nothing more is wanted. A record too long to hold is
    // left out, and its file named in the findings.
    bool feed(std::string_view chunk);
    [[nodiscard]] GrepFindings finish() &&;

private:
    bool line(std::string_view json);

    std::size_t max_;
    int context_;
    std::function<bool(std::string_view)> keep_;
    const config::Scrubber* known_;
    std::string partial_;
    bool too_long_ = false; // inside a record that is left out
    std::string current_;   // the file rg is at
    std::vector<std::string> notes_;
    std::vector<FileHits> files_; // rg prints each file's lines together: the last one grows
    std::size_t kept_ = 0;
    bool more_ = false;
    std::string last_path_;
    std::uint64_t last_line_ = 0;
};

// The Boost.Regex engine over walk(); used when rg is not on PATH (and by tests directly).
[[nodiscard]] std::expected<GrepFindings, std::string> grep_fallback(const GrepQuery& query);
// `rg --json` output → findings (exposed for tests over recorded output).
[[nodiscard]] GrepFindings parse_rg_json(std::string_view json_lines);

// Findings for lines already known (symbol definitions): `sites` sorted by path then line
// (1-based); each file is read once and its lines shown as matches with GrepQuery::context around
// them, at most GrepQuery::max of them.
struct Site {
    std::filesystem::path path; // absolute
    std::uint64_t line = 0;
};

[[nodiscard]] GrepFindings findings_at(std::span<const Site> sites, const GrepQuery& query);
// By file, in path order: the path, then `line:text` for a match and `line-text` for context, `--`
// between context groups, an empty line before the next file; at most `max` match lines, then "N+
// matches: the first N in path order are shown …" and `next_call`, the call that gets more.
[[nodiscard]] std::string
render_grep(GrepFindings findings, std::size_t max, std::string_view next_call = {});

} // namespace lol::tools::search
