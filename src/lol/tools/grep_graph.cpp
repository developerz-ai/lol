#include "lol/tools/grep_graph.hpp"

#include "lol/tools/code_index.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/workers.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <stop_token>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace lol::tools {

namespace asio = boost::asio;
namespace fs = std::filesystem;

namespace {

bool is_file(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

} // namespace

LookupScope::LookupScope(const search::GrepQuery& q)
    : root_(q.root)
    , scratch_(q.scratch)
    , filter_(q.glob)
    , any_name_(q.glob.empty())
    , one_file_(is_file(q.root)) {
}

bool LookupScope::holds(const fs::path& abs) const {
    if (one_file_) {
        return abs == root_;
    }
    const auto rel = abs.lexically_relative(root_).generic_string();
    return !rel.empty() && !rel.starts_with("..") && filter_.keep(rel) &&
           (scratch_.empty() || !search::within(abs, scratch_)) && !search::in_lol_state(abs);
}

bool LookupScope::whole(const fs::path& base) const {
    return !one_file_ && any_name_ && root_ == base;
}

namespace {

constexpr std::size_t kMaxSourceBytes = 5UZ * 1024 * 1024; // as a search reads
// Uncertain uses shown when the call names no max: of `find` or `close` there are hundreds, nearly
// all of them another class's.
constexpr std::size_t kUncertain = 40;
constexpr std::size_t kNamedOthers = 6;
constexpr std::size_t kNamedCuts = 5;

using Line = std::pair<fs::path, std::uint64_t>;

bool in_word(char c) {
    const auto byte = static_cast<unsigned char>(c);
    return std::isalnum(byte) != 0 || c == '_' || byte >= 0x80U;
}

bool holds_word(std::string_view line, std::string_view word) {
    for (auto at = line.find(word); at != std::string_view::npos; at = line.find(word, at + 1)) {
        const auto end = at + word.size();
        if ((at == 0 || !in_word(word.front()) || !in_word(line[at - 1])) &&
            (end == line.size() || !in_word(word.back()) || !in_word(line[end]))) {
            return true;
        }
    }
    return false;
}

// What the answer says of one file.
struct InFile {
    std::set<std::uint64_t> named;
    std::vector<const ulsp::Row*> cut; // rows that count more lines than they name
};

// The lines the cut rows of a file count and do not name (ulsp names five of a function). They hold
// the name and stand behind the named ones: when no more such lines are left than are counted, they
// are these. Else nullopt: some are another symbol's, or a comment, and nobody says which.
std::optional<std::vector<std::uint64_t>>
unnamed_lines(const fs::path& path, const InFile& file, std::string_view word) {
    std::size_t counted = 0;
    auto behind = std::numeric_limits<std::uint64_t>::max();
    for (const auto* row : file.cut) {
        counted += row->more;
        behind = std::min(behind, row->lines.empty() ? row->in.line : row->lines.back());
    }
    const auto read = read_file_upto(path, kMaxSourceBytes);
    if (word.empty() || !read || !*read) {
        return std::nullopt;
    }
    std::vector<std::uint64_t> out;
    std::string_view text = **read;
    for (std::uint64_t number = 1; !text.empty(); ++number) {
        const auto line = text.substr(0, text.find('\n'));
        text.remove_prefix(std::min(line.size() + 1, text.size()));
        if (number > behind && !file.named.contains(number) && holds_word(line, word)) {
            out.push_back(number);
        }
    }
    return out.size() <= counted ? std::optional(std::move(out)) : std::nullopt;
}

struct Lines {
    std::set<Line> sure;
    std::map<Line, std::size_t> uncertain; // → how many definitions the use may mean
    std::size_t elsewhere = 0;             // uses outside the files asked for
    std::vector<std::string> cut;          // proven, not found: `4 in function `f` (src/a.cpp:3)`
    std::size_t cut_uncertain = 0;

    void add(bool certain, const Line& line, std::size_t fits) {
        if (certain) {
            sure.insert(line);
        } else if (const auto [it, fresh] = uncertain.emplace(line, fits); !fresh) {
            it->second = std::min(it->second, fits);
        }
    }
};

Lines lines_of(const CodeIndex::Uses& uses, const fs::path& base, const LookupScope& scope) {
    Lines out;
    std::map<fs::path, InFile> files;
    for (const auto& row : uses.rows) {
        const auto path = (base / row.in.path).lexically_normal();
        if (!scope.holds(path)) {
            out.elsewhere += std::max(row.lines.size() + row.more, 1UZ);
            continue;
        }
        auto& file = files[path];
        if (row.lines.empty()) { // an edge without a place of its own: the one it starts at
            out.add(row.certain, {path, row.in.line}, row.fits);
        }
        for (const auto line : row.lines) {
            out.add(row.certain, {path, line}, row.fits);
            file.named.insert(line);
        }
        if (row.more > 0) {
            file.cut.push_back(&row);
        }
    }
    for (const auto& place : uses.unplaced) {
        const auto path = (base / place.path).lexically_normal();
        if (scope.holds(path)) {
            files[path].named.insert(place.line);
            if (!uses.more_unplaced) { // a whole list; a cut one is common words
                out.add(false, {path, place.line}, std::numeric_limits<std::size_t>::max());
            }
        }
    }
    if (const auto it = files.find((base / uses.of.path).lexically_normal()); it != files.end()) {
        it->second.named.insert(uses.of.line);
    }
    for (const auto& [path, file] : files) {
        if (file.cut.empty()) {
            continue;
        }
        const auto rest = unnamed_lines(path, file, ulsp::last_name(uses.of.name));
        const bool certain = std::ranges::all_of(file.cut, &ulsp::Row::certain);
        for (const auto line : rest.value_or(std::vector<std::uint64_t>{})) {
            out.add(certain, {path, line}, file.cut.front()->fits);
        }
        for (const auto* row : rest ? std::vector<const ulsp::Row*>{} : file.cut) {
            if (!row->certain) {
                out.cut_uncertain += row->more;
                continue;
            }
            out.cut.push_back(std::format("{} in {} `{}` ({}:{})",
                                          row->more,
                                          row->in.kind,
                                          row->in.name,
                                          row->in.path,
                                          row->in.line));
        }
    }
    for (const auto& line : out.sure) {
        out.uncertain.erase(line);
    }
    return out;
}

std::vector<search::Site> sites_of(const std::set<Line>& lines) {
    std::vector<search::Site> out;
    out.reserve(lines.size());
    std::ranges::transform(lines, std::back_inserter(out), [](const Line& line) {
        return search::Site{.path = line.first, .line = line.second};
    });
    return out;
}

// The end of a name with the class or namespace around it: `PrLedger::upsert`. "" for one in a
// place that has no such name (a test, whose title is a sentence).
std::string_view with_owner(std::string_view name) {
    const auto last = ulsp::last_name(name);
    auto owner = name.substr(0, name.size() - last.size());
    while (!owner.empty() && !in_word(owner.back())) {
        owner.remove_suffix(1);
    }
    const auto start = owner.size() - ulsp::last_name(owner).size();
    const auto out = name.substr(start);
    return owner.empty() || out.contains(' ') ? std::string_view() : out;
}

// The shortest name that is `symbol` and no other of `all`, for the next call: `PrLedger::upsert`,
// else with its file, `src/pick.ts:pick`.
std::string exact_name(const ulsp::Symbol& symbol, std::span<const ulsp::Symbol> all) {
    const auto name = with_owner(symbol.name);
    const auto same = std::ranges::count_if(
        all, [name](const ulsp::Symbol& other) { return with_owner(other.name) == name; });
    return name.empty() || same > 1
               ? std::format("{}:{}", symbol.path, ulsp::last_name(symbol.name))
               : std::string(name);
}

// `parts` as one text, the first `most` of them.
std::string listed(std::span<const std::string> parts, std::size_t most, std::size_t more = 0) {
    std::string out;
    for (const auto& part : parts.first(std::min(most, parts.size()))) {
        out += std::format("{}{}", out.empty() ? "" : ", ", part);
    }
    more += parts.size() - std::min(most, parts.size());
    return more == 0 ? out : std::format("{}, +{} more", out, more);
}

std::string at(const ulsp::Symbol& symbol) {
    return std::format("{}:{}", symbol.path, symbol.line);
}

// The other definitions of the name, each as the next call would ask for it.
std::string namesakes_note(const GraphLookup& what, const CodeIndex::Uses& uses) {
    std::vector<ulsp::Symbol> all{uses.of};
    all.insert(all.end(), uses.others.begin(), uses.others.end());
    std::vector<std::string> others;
    for (const auto& other : uses.others) {
        auto name = std::format("`{}`", exact_name(other, all));
        if (!std::ranges::contains(others, name)) {
            others.push_back(std::move(name));
        }
    }
    return std::format("of the definitions of `{}`, these are the uses of `{}` ({}); for another, "
                       "refs with its name: {}",
                       what.name,
                       exact_name(uses.of, all),
                       at(uses.of),
                       listed(others, kNamedOthers, uses.more_others));
}

// nullopt: lol's own index has more to say.
std::optional<std::string> render_uses(const CodeIndex::Uses& uses,
                                       const search::GrepQuery& q,
                                       const GraphLookup& what,
                                       const fs::path& base) {
    const auto lines = lines_of(uses, base, LookupScope(q));
    if (lines.sure.empty() && lines.uncertain.empty()) {
        if (!uses.others.empty() || uses.more_unplaced) {
            return std::nullopt;
        }
        return lines.elsewhere == 0
                   ? std::format("no uses of `{}` ({})", what.name, at(uses.of))
                   : std::format("no uses of `{}` ({}) in these files, {} outside them",
                                 what.name,
                                 at(uses.of),
                                 lines.elsewhere);
    }
    std::string out = lines.sure.empty()
                          ? std::format("no proven use of `{}` ({})", what.name, at(uses.of))
                          : search::render_grep(search::findings_at(sites_of(lines.sure), q),
                                                q.max,
                                                what.more_call);
    const auto left = q.max - std::min(q.max, lines.sure.size());
    const auto room = what.max_given ? left : std::min(left, kUncertain);
    std::vector<std::pair<Line, std::size_t>> likely(lines.uncertain.begin(),
                                                     lines.uncertain.end());
    std::ranges::stable_sort(likely, {}, &std::pair<Line, std::size_t>::second);
    likely.resize(std::min(likely.size(), room));
    if (!likely.empty()) {
        std::set<Line> shown;
        for (auto& [line, fits] : likely) {
            shown.insert(std::move(line));
        }
        out += std::format("\n\nuncertain (the name fits, the type is not known):\n\n{}",
                           search::render_grep(search::findings_at(sites_of(shown), q), q.max));
    }
    const auto note = [&out](const std::string& text) { out += std::format("\n[{}]", text); };
    const auto hidden = lines.uncertain.size() - likely.size();
    if (hidden + lines.cut_uncertain > 0) {
        note(std::format("{} more uncertain uses{}",
                         hidden + lines.cut_uncertain,
                         hidden > 0 ? ": " + what.more_call : ""));
    }
    if (!lines.cut.empty()) {
        note("more uses, not listed: " + listed(lines.cut, kNamedCuts));
    }
    if (!uses.others.empty()) {
        note(namesakes_note(what, uses));
    }
    return out;
}

// `class Foo;`: it says that there is one, and defines nothing.
bool only_announces(std::string_view line) {
    line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
    constexpr std::array<std::string_view, 4> kTypes{"class ", "struct ", "enum ", "union "};
    return std::ranges::any_of(kTypes,
                               [line](std::string_view t) { return line.starts_with(t); }) &&
           line.contains(';') && !line.contains('{');
}

std::optional<std::string> render_definitions(const std::vector<ulsp::Symbol>& found,
                                              const search::GrepQuery& q,
                                              const GraphLookup& what,
                                              const fs::path& base) {
    const LookupScope scope(q);
    std::set<Line> lines;
    for (const auto& symbol : found) {
        auto path = (base / symbol.path).lexically_normal();
        // A title that starts with the name reads as a path that is not there.
        if (scope.holds(path) && is_file(path)) {
            lines.emplace(std::move(path), symbol.line);
        }
    }
    auto findings = search::findings_at(sites_of(lines), q);
    const auto defines = [](const search::HitLine& line) {
        return line.match && !only_announces(line.text);
    };
    if (std::ranges::any_of(findings.files, [&](const search::FileHits& file) {
            return std::ranges::any_of(file.lines, defines);
        })) {
        std::erase_if(findings.files, [&](const search::FileHits& file) {
            return std::ranges::none_of(file.lines, defines);
        });
        for (auto& file : findings.files) {
            for (auto& line : file.lines) {
                line.match = defines(line);
            }
            if (!findings.context) {
                std::erase_if(file.lines, [](const search::HitLine& line) { return !line.match; });
            }
        }
    }
    if (findings.files.empty()) {
        return std::nullopt;
    }
    return search::render_grep(std::move(findings), q.max, what.more_call);
}

} // namespace

asio::awaitable<std::optional<ToolResult>> lookup_in_graph(const search::GrepQuery& q,
                                                           const GraphLookup& what,
                                                           const fs::path& base,
                                                           const Ctx& ctx) {
    auto* index = ctx.services.code_index;
    // Through a symlink the search root is not below what git calls the top of the repository.
    if (index == nullptr || !search::within(q.root, base)) {
        co_return std::nullopt;
    }
    const auto& pool = ctx.services.blocking;
    std::optional<std::string> text;
    if (what.refs) {
        const auto uses =
            co_await index->uses(what.name, base, LookupScope(q).whole(base) ? q.max : 0);
        if (uses) {
            const auto& known = *uses;
            text = co_await offload(
                pool, [&](const std::stop_token&) { return render_uses(known, q, what, base); });
        }
    } else if (const auto found = co_await index->definitions(what.name, base); found) {
        const auto& known = *found;
        text = co_await offload(
            pool, [&](const std::stop_token&) { return render_definitions(known, q, what, base); });
    }
    co_return text ? std::optional(ok(std::move(*text))) : std::nullopt;
}

} // namespace lol::tools
