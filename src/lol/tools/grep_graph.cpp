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
#include <ranges>
#include <set>
#include <span>
#include <stop_token>
#include <system_error>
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
    return search::within(abs, root_) &&
           filter_.keep(abs.lexically_relative(root_).generic_string()) &&
           (scratch_.empty() || !search::within(abs, scratch_)) && !search::in_lol_state(abs);
}

bool LookupScope::whole(const fs::path& base) const {
    return !one_file_ && any_name_ && root_ == base;
}

namespace {

// Uncertain uses shown when the call names no max: of `find` or `close` there are hundreds, nearly
// all of them another class's.
constexpr std::size_t kUncertain = 40;
constexpr std::size_t kNamedOthers = 6;
constexpr std::size_t kNamedCuts = 5;
// The places that are not told apart are named while they are few; of more the count says enough.
constexpr std::size_t kNamedLines = 50;
constexpr std::size_t kNamedFiles = 6;
constexpr std::size_t kNamedInFile = 3;

using Line = std::pair<fs::path, std::uint64_t>;
using LineNumbers = std::set<std::uint64_t>;
using Words = std::map<fs::path, LineNumbers>; // the lines that hold the name, by file

bool in_word(char c) {
    const auto byte = static_cast<unsigned char>(c);
    return std::isalnum(byte) != 0 || c == '_' || byte >= 0x80U;
}

Words words_of(const search::GrepFindings& found, const fs::path& cwd) {
    Words out;
    for (const auto& file : found.files) {
        auto& lines = out[(cwd / file.path).lexically_normal()];
        for (const auto& line : file.lines) {
            lines.insert(line.number);
        }
    }
    return out;
}

// `src/a.cpp:3`; of a file's own top level the path says it all.
std::string at(const ulsp::Symbol& symbol) {
    return symbol.kind == "file" ? symbol.path : std::format("{}:{}", symbol.path, symbol.line);
}

// The lines the graph names. What it only counts stays a count: which lines those are is a guess,
// as one of them may use an alias (`import { f as g }`) while a comment holds the name.
struct Lines {
    std::set<Line> sure;
    std::map<Line, std::size_t> uncertain; // → how many definitions the use may mean
    std::vector<std::string> unnamed;      // proven: `4 in function `f` (src/a.cpp:3)`
    std::size_t unnamed_uncertain = 0;

    void add(bool certain, const Line& line, std::size_t fits) {
        if (certain) {
            sure.insert(line);
        } else if (const auto [it, fresh] = uncertain.emplace(line, fits); !fresh) {
            it->second = std::min(it->second, fits);
        }
    }

    void count(const ulsp::Row& row, std::size_t uses) {
        if (!row.certain) {
            unnamed_uncertain += uses;
        } else if (row.in.kind == "file") {
            unnamed.push_back(std::format("{} in {}", uses, row.in.path));
        } else {
            unnamed.push_back(
                std::format("{} in {} `{}` ({})", uses, row.in.kind, row.in.name, at(row.in)));
        }
    }
};

Lines lines_of(const CodeIndex::Uses& uses,
               const Words& words,
               const fs::path& base,
               const LookupScope& scope) {
    Lines out;
    for (const auto& row : uses.rows) {
        const auto path = (base / row.in.path).lexically_normal();
        if (!scope.holds(path)) {
            continue;
        }
        for (const auto line : row.lines) {
            out.add(row.certain, {path, line}, row.fits);
        }
        // An edge without a line is a use somewhere in there.
        if (const auto more = row.lines.empty() ? std::max<std::size_t>(row.more, 1) : row.more;
            more > 0) {
            out.count(row, more);
        }
    }
    for (const auto& place : uses.hints) {
        const auto path = (base / place.path).lexically_normal();
        if (const auto it = words.find(path);
            it != words.end() && it->second.contains(place.line)) {
            out.add(false, {path, place.line}, std::numeric_limits<std::size_t>::max());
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

// Documents and data hold the word, not a use of it: named behind the rest.
bool is_text(const fs::path& path) {
    constexpr std::array<std::string_view, 9> kText{
        ".md", ".mdx", ".txt", ".json", ".jsonl", ".csv", ".svg", ".lock", ".log"};
    return std::ranges::contains(kText, std::string_view(path.extension().native()));
}

// The lines with the word that the answer does not account for, "" when there are none: an import,
// a comment, a use of another definition, or a use the graph cannot see. Which of them, only
// reading tells.
std::string rest_note(Words words,
                      bool cut,
                      const Lines& lines,
                      const CodeIndex::Uses& uses,
                      const search::GrepQuery& q,
                      const GraphLookup& what,
                      const fs::path& base) {
    const auto drop = [&words](const Line& line) {
        if (const auto it = words.find(line.first); it != words.end()) {
            it->second.erase(line.second);
        }
    };
    std::ranges::for_each(lines.sure, drop);
    std::ranges::for_each(lines.uncertain | std::views::keys, drop);
    for (const auto& own : uses.overloads) {
        drop({(base / own.path).lexically_normal(), own.line});
    }
    drop({(base / uses.of.path).lexically_normal(), uses.of.line});
    std::erase_if(words, [](const auto& file) { return file.second.empty(); });
    std::size_t count = 0;
    for (const auto& [path, numbers] : words) {
        count += numbers.size();
    }
    if (count == 0 && !cut) {
        return {};
    }
    std::string named;
    if (count <= kNamedLines && !cut) {
        std::vector<std::string> places;
        for (const bool text : {false, true}) {
            for (const auto& [path, numbers] : words) {
                if (is_text(path) != text) {
                    continue;
                }
                std::string shown;
                for (const auto line : numbers | std::views::take(kNamedInFile)) {
                    shown += std::format("{}{}", shown.empty() ? "" : ",", line);
                }
                places.push_back(std::format("{}:{}{}",
                                             search::quoted_name(search::display_path(path, q.cwd)),
                                             shown,
                                             numbers.size() > kNamedInFile ? ",…" : ""));
            }
        }
        const auto files = places.size();
        places.resize(std::min(files, kNamedFiles));
        named = ": " + listed(places, places.size());
        if (files > kNamedFiles) {
            named += std::format(" and {} more files", files - kNamedFiles);
        }
    }
    const auto word = ulsp::last_name(uses.of.name);
    return std::format("not told apart: {}{} more line{} with `{}` (an import, a comment, another "
                       "`{}`, a file ulsp does not read){}; {}",
                       count,
                       cut ? "+" : "",
                       count == 1 ? "" : "s",
                       word,
                       word,
                       named,
                       what.words_call(word));
}

// nullopt: lol's own index has more to say.
std::optional<std::string> render_uses(const CodeIndex::Uses& uses,
                                       const search::GrepFindings& found,
                                       const search::GrepQuery& q,
                                       const GraphLookup& what,
                                       const fs::path& base) {
    auto words = words_of(found, q.cwd);
    const auto lines = lines_of(uses, words, base, LookupScope(q));
    const auto left = q.max - std::min(q.max, lines.sure.size());
    const auto room = what.max_given ? left : std::min(left, kUncertain);
    std::vector<std::pair<Line, std::size_t>> likely(lines.uncertain.begin(),
                                                     lines.uncertain.end());
    std::ranges::stable_sort(likely, {}, &std::pair<Line, std::size_t>::second);
    likely.resize(std::min(likely.size(), room));
    std::set<Line> shown;
    for (auto& [line, fits] : likely) {
        shown.insert(std::move(line));
    }
    auto proven = search::findings_at(sites_of(lines.sure), q);
    auto possible = search::findings_at(sites_of(shown), q);
    const bool lines_shown = !proven.files.empty();
    if (!lines_shown && !lines.sure.empty()) {
        return std::nullopt; // none of them is there any more: the files changed since
    }
    if (!lines_shown && possible.files.empty() && lines.unnamed.empty()) {
        return std::nullopt;
    }
    const auto unnamed = listed(lines.unnamed, kNamedCuts);
    std::string out;
    if (lines_shown) {
        out = search::render_grep(std::move(proven), q.max, what.more_call);
    } else if (unnamed.empty()) {
        out = std::format("no proven use of `{}` ({})", what.name, at(uses.of));
    } else {
        out =
            std::format("uses of `{}` ({}), lines not known: {}", what.name, at(uses.of), unnamed);
    }
    if (!possible.files.empty()) {
        out += std::format("\n\nuncertain (the name fits, the type is not known):\n\n{}",
                           search::render_grep(std::move(possible), q.max));
    }
    const auto note = [&out](const std::string& text) { out += std::format("\n[{}]", text); };
    const auto hidden = lines.uncertain.size() - likely.size();
    if (hidden + lines.unnamed_uncertain > 0) {
        note(std::format("{} more uncertain uses{}",
                         hidden + lines.unnamed_uncertain,
                         hidden > 0 ? ": " + what.more_call : ""));
    }
    if (lines_shown && !unnamed.empty()) {
        note("more uses, not listed: " + unnamed);
    }
    if (!uses.others.empty()) {
        note(namesakes_note(what, uses));
    }
    if (lines.sure.size() <= q.max) { // else it says already that it is cut
        if (const auto rest = rest_note(std::move(words), found.more, lines, uses, q, what, base);
            !rest.empty()) {
            note(rest);
        }
        std::ranges::for_each(found.notes, note);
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

// `sites` without the lines that only announce a type, unless they are all there is.
std::vector<search::Site> without_announcements(std::vector<search::Site> sites,
                                                const search::GrepQuery& q) {
    search::GrepQuery alone = q;
    alone.context = 0;
    alone.max = 0;
    std::set<Line> defined;
    for (const auto& file : search::findings_at(sites, alone).files) {
        for (const auto& line : file.lines) {
            if (!only_announces(line.text)) {
                defined.emplace((q.cwd / file.path).lexically_normal(), line.number);
            }
        }
    }
    return defined.empty() ? std::move(sites) : sites_of(defined);
}

} // namespace

asio::awaitable<std::optional<ToolResult>> uses_in_graph(const search::GrepQuery& q,
                                                         const GraphLookup& what,
                                                         const fs::path& base,
                                                         const Ctx& ctx) {
    auto* index = ctx.services.code_index;
    // Through a symlink the search root is not below what git calls the top of the repository.
    if (index == nullptr || !search::within(q.root, base)) {
        co_return std::nullopt;
    }
    const auto uses = co_await index->uses(what.name, base, LookupScope(q).whole(base) ? q.max : 0);
    if (!uses || uses->rows.empty()) {
        co_return std::nullopt;
    }
    const auto& known = *uses;
    const auto words = co_await what.words(ulsp::last_name(known.of.name));
    if (!words) {
        co_return std::nullopt; // the search of lol's own answer says why
    }
    const auto& found = *words;
    auto text = co_await offload(ctx.services.blocking, [&](const std::stop_token&) {
        return render_uses(known, found, q, what, base);
    });
    co_return text ? std::optional(ok(std::move(*text))) : std::nullopt;
}

asio::awaitable<std::vector<search::Site>> definitions_in_graph(const search::GrepQuery& q,
                                                                const std::string& name,
                                                                const fs::path& base,
                                                                const Ctx& ctx) {
    auto* index = ctx.services.code_index;
    if (index == nullptr || !search::within(q.root, base)) {
        co_return std::vector<search::Site>{};
    }
    const auto found = co_await index->definitions(name, base);
    if (!found) {
        co_return std::vector<search::Site>{};
    }
    const auto& known = *found;
    co_return co_await offload(ctx.services.blocking, [&](const std::stop_token&) {
        const LookupScope scope(q);
        std::set<Line> lines;
        for (const auto& symbol : known) {
            auto path = (base / symbol.path).lexically_normal();
            // A title that starts with the name reads as a path that is not there.
            if (scope.holds(path) && is_file(path)) {
                lines.emplace(std::move(path), symbol.line);
            }
        }
        return without_announcements(sites_of(lines), q);
    });
}

} // namespace lol::tools
