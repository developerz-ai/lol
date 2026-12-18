#pragma once

// The symbol index behind `grep {def}` / `grep {refs}` (contracts § 3): where a name is defined,
// found by a per-language table of definition patterns (no parser, no dependency), cached per file
// content. A tracked file is keyed by its blob id from `git ls-files -s`, so an unchanged file is
// never read again; a file git reports changed or untracked is keyed by the hash of its bytes on
// disk, so an unstaged edit or rename is seen at once. The cache lives in tmp/lol/index/ (no
// lol.db migration) and is built lazily: by the first lookup, then only for what changed.

#include "lol/tools/index_git.hpp"

#include <boost/asio/any_io_executor.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lol::tools::symbols {

enum class Lang : std::uint8_t {
    c_cpp,
    python,
    js_ts,
    go,
    rust,
    jvm, // Java, Kotlin, Scala, C#, Swift
    ruby,
    php,
    shell,
    lua,
    elixir,
};

// By extension; nullopt for a file no table covers.
[[nodiscard]] std::optional<Lang> language_of(std::string_view path);

struct Def {
    std::string name; // as written: `bar`, or qualified where the source spells it (`Foo::bar`)
    std::uint32_t line = 0;

    bool operator==(const Def&) const = default;
};

// The definitions in one file's text, in line order.
[[nodiscard]] std::vector<Def> parse_defs(Lang lang, std::string_view text);

// `query` names `def`: the same name, the same last component (`bar` finds `Foo::bar`), or, for a
// qualified query, a definition spelled with that qualification.
[[nodiscard]] bool name_matches(std::string_view def, std::string_view query);

// One file of the tree as the index sees it: its path from the root, and its blob id when git
// says the working tree holds exactly that blob (empty: read and hash the bytes on disk).
struct Source {
    std::string path;
    std::string oid;
};

// The tree as git sees it: every indexed file but those deleted on disk, by blob id unless the
// working tree changed it, plus the untracked ones outside `skip` (lol's scratch dir, a path
// from the root; "" = none).
[[nodiscard]] std::vector<Source> sources_of(const gitq::RepoFiles& files, std::string_view skip);

struct Hit {
    std::string path; // from the root
    std::uint32_t line = 0;
    std::string name;
};

class Index {
public:
    explicit Index(std::filesystem::path cache_file);

    Index(const Index&) = delete;
    Index& operator=(const Index&) = delete;
    Index(Index&&) = delete;
    Index& operator=(Index&&) = delete;
    ~Index() = default;

    // Brings the index to `files` under `root`: parses what the cache lacks (the caller and
    // helpers from `pool`, the blocking pool; empty: the caller alone), forgets what the tree no
    // longer has, writes the cache file when anything changed. Returns how many files were parsed
    // now. A stop leaves the files not parsed yet out of this refresh (found by the next).
    std::size_t refresh(const std::filesystem::path& root,
                        std::span<const Source> files,
                        const boost::asio::any_io_executor& pool = {},
                        std::stop_token stop = {});

    // Definitions of `name` in the files of the last refresh, by path then line. Qualified matches
    // first when the query is qualified and any exists.
    [[nodiscard]] std::vector<Hit> find(std::string_view name) const;

    // Defined names close to `name` (a typo, another case), for "did you mean"; at most `n`.
    [[nodiscard]] std::vector<std::string> near_names(std::string_view name, std::size_t n) const;

private:
    void load();
    void save() const;

    std::filesystem::path file_;
    std::mutex build_m_;   // one refresh at a time; held across its file I/O
    mutable std::mutex m_; // what find() reads: taken briefly to publish and to look up
    bool loaded_ = false;  // under build_m_
    void build_names();

    // A definition of the current tree, by its last name component: find() is a binary search.
    struct NameRef {
        std::string_view last;  // into the Def's name
        std::uint32_t file = 0; // into tree_
        const Def* def = nullptr;
    };

    std::unordered_map<std::string, std::vector<Def>> by_key_; // content key → its definitions
    std::vector<std::pair<std::string, std::string>> tree_;    // path → content key, by path
    std::vector<NameRef> names_; // rebuilt by refresh(): points into by_key_, sorted by `last`
};

// The process-wide index whose cache is `cache_file` (one per checkout's tmp/lol/index/), created
// on first use and kept for the session.
[[nodiscard]] std::shared_ptr<Index> index_for(const std::filesystem::path& cache_file);

} // namespace lol::tools::symbols
