#pragma once

// Where a symbol is defined (`grep {def}` and `grep {refs}`, contracts § 3): each file git tracks
// or does not ignore is read, and a per-language table of definition patterns (no parser, no
// dependency) judges the lines that hold the name. Nothing is kept from one lookup to the next, so
// an edit, a checkout or a new file is seen at once and a big repository costs no memory.

#include "lol/tools/tool.hpp"
#include "lol/tools/walk.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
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

// The definitions in `text`, in line order. Each line is judged alone.
[[nodiscard]] std::vector<Def> parse_defs(Lang lang, std::string_view text);

// `query` names `def`: the same name, the same last component (`bar` finds `Foo::bar`), or, for a
// qualified query, a definition spelled with that qualification.
[[nodiscard]] bool name_matches(std::string_view def, std::string_view query);

// The files a lookup reads.
struct Sources {
    std::filesystem::path base; // the top of the checkout, or the directory that is searched
    std::string paths{};        // from there, each ended by a NUL
};

// Those of the checkout at `repo`, as git lists them: tracked, whatever .gitignore says, or new and
// not ignored. Without a checkout, or where git refuses it: those the walk finds under the search
// root. Never lol's scratch dir.
[[nodiscard]] boost::asio::awaitable<std::expected<Sources, std::string>> sources_of(
    const search::GrepQuery& q, const std::optional<std::filesystem::path>& repo, const Ctx& ctx);

struct Hit {
    std::string path; // from Sources::base
    std::uint32_t line = 0;
    std::string name;

    bool operator==(const Hit&) const = default;
};

// Definitions of `name`, by path then line. Of a qualified name those spelled so, else those of its
// last component that no qualification contradicts.
[[nodiscard]] boost::asio::awaitable<std::vector<Hit>>
find_definitions(const Sources& sources, std::string_view name, const Ctx& ctx);

// Defined names close to `name` (a typo, another case), for "did you mean"; at most `n`. Of a name
// of six letters or more every one that is a single edit away is found, of a shorter one those
// that start with the same three.
[[nodiscard]] boost::asio::awaitable<std::vector<std::string>>
near_names(const Sources& sources, std::string_view name, std::size_t n, const Ctx& ctx);

} // namespace lol::tools::symbols
