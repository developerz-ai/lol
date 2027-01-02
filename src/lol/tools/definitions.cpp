#include "lol/tools/definitions.hpp"

#include "lol/simd/simd.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/index_git.hpp"
#include "lol/tools/near.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/workers.hpp"

#include <boost/regex.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <functional>
#include <iterator>
#include <map>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace lol::tools::symbols {

namespace asio = boost::asio;

namespace {

// Bigger files are generated or data: never read.
constexpr std::size_t kMaxSourceBytes = 2UZ * 1024 * 1024;
// A definition line is short; a longer one is minified code and is skipped.
constexpr std::size_t kMaxLineChars = 400;

struct Pattern {
    std::string_view hint; // a word the line must hold before the regex runs ("" = none)
    boost::regex re;       // group 1: the name
    bool body = false;     // a definition only when a body follows: a line ending in `;` is not
};

boost::regex compile(const char* re) {
    return boost::regex(re, boost::regex::perl | boost::regex::optimize);
}

std::vector<Pattern> table_of(Lang lang) {
    std::vector<Pattern> t;
    auto add = [&t](std::string_view hint, const char* re, bool body = false) {
        t.push_back(Pattern{.hint = hint, .re = compile(re), .body = body});
    };
    // A type, a modifier or a qualified name before `name(`, and no statement word first.
    switch (lang) {
    case Lang::c_cpp:
        add("define", R"(^\s*#\s*define\s+([A-Za-z_]\w*))");
        add("namespace", R"(^\s*namespace\s+([A-Za-z_][\w:]*)\s*\{)");
        add("using", R"(^\s*(?:template\s*<.*>\s*)?using\s+([A-Za-z_]\w*)\s*=)");
        add("typedef", R"(^\s*typedef\s+[^;()]*?\b([A-Za-z_]\w*)\s*;)");
        add("",
            R"(^\s*(?:template\s*<.*>\s*)?(?:typedef\s+)?(?:class|struct|union|enum(?:\s+class|\s+struct)?|concept)\s+(?:\[\[[^\]]*\]\]\s*)?(?:alignas\([^)]*\)\s*)?(?:[A-Z_][A-Z0-9_]*\s+)?([A-Za-z_]\w*)\s*(?:final\b\s*)?(?:[:{=]|$))");
        add("",
            R"(^(?!\s*(?:return|else|case|throw|co_return|co_yield|co_await|delete|new|goto|using|typedef|friend)\b)\s*(?:template\s*<[^;]*>\s*)?(?:\[\[[^\]]*\]\]\s*)?(?:[\w:<>,\*&~\[\]]+\s+)+[\*&]*((?:[A-Za-z_]\w*::)*~?[A-Za-z_]\w*)\s*\()",
            true);
        add("::", R"(^\s*((?:[A-Za-z_]\w*::)+~?[A-Za-z_]\w*)\s*\()", true);
        break;
    case Lang::python:
        add("def", R"(^\s*(?:async\s+)?def\s+([A-Za-z_]\w*))");
        add("class", R"(^\s*class\s+([A-Za-z_]\w*))");
        add("", R"(^([A-Z_][A-Z0-9_]*)\s*(?::[^=]*)?=[^=])");
        break;
    case Lang::js_ts:
        add("function",
            R"(^\s*(?:export\s+)?(?:default\s+)?(?:async\s+)?function\s*\*?\s*([A-Za-z_$][\w$]*))");
        add("class",
            R"(^\s*(?:export\s+)?(?:default\s+)?(?:abstract\s+)?class\s+([A-Za-z_$][\w$]*))");
        add("",
            R"(^\s*(?:export\s+)?(?:declare\s+)?(?:const\s+)?(?:interface|type|enum|namespace)\s+([A-Za-z_$][\w$]*))");
        add("",
            R"(^\s*(?:export\s+)?(?:const|let|var)\s+([A-Za-z_$][\w$]*)\s*(?::[^=]+)?=\s*(?:async\s+)?(?:function\b|\([^)]*\)\s*(?::[^=]+)?=>|[A-Za-z_$][\w$]*\s*=>))");
        add("export", R"(^export\s+(?:const|let|var)\s+([A-Za-z_$][\w$]*))");
        add("",
            R"(^\s+(?:(?:public|private|protected|static|async|readonly|override|abstract|get|set)\s+)*\*?([A-Za-z_$][\w$]*)\s*(?:<[^>]*>)?\([^;]*\)\s*(?::\s*[^;{=]+)?\{\s*$)");
        break;
    case Lang::go:
        add("func", R"(^func\s+(?:\([^)]*\)\s*)?([A-Za-z_]\w*))");
        add("type", R"(^\s*type\s+([A-Za-z_]\w*))");
        add("", R"(^(?:const|var)\s+([A-Za-z_]\w*))");
        break;
    case Lang::rust:
        add("fn",
            R"(^\s*(?:pub(?:\([^)]*\))?\s+)?(?:(?:const|async|unsafe|extern(?:\s+"[^"]*")?)\s+)*fn\s+([A-Za-z_]\w*))");
        add("",
            R"(^\s*(?:pub(?:\([^)]*\))?\s+)?(?:struct|enum|trait|type|union|mod)\s+([A-Za-z_]\w*))");
        add("macro_rules", R"(^\s*macro_rules!\s*([A-Za-z_]\w*))");
        add("", R"(^\s*(?:pub(?:\([^)]*\))?\s+)?(?:const|static)\s+(?:mut\s+)?([A-Za-z_]\w*)\s*:)");
        break;
    case Lang::jvm:
        add("",
            R"(^\s*(?:@\w+(?:\([^)]*\))?\s+)*(?:(?:public|private|protected|internal|static|final|abstract|sealed|open|data|partial|inline|value|enum|annotation|readonly|fileprivate|case)\s+)*(?:class|interface|enum|record|struct|object|trait|protocol|extension|actor)\s+([A-Za-z_]\w*))");
        add("",
            R"(^\s*(?:(?:public|private|protected|internal|static|final|abstract|synchronized|native|override|virtual|async|sealed|default|extern|unsafe|new)\s+)+(?:<[^>]*>\s*)?[\w<>\[\],.?]+(?:\s*<[^>]*>)?\s+([A-Za-z_]\w*)\s*\()");
        add("",
            R"(^\s*(?:[\w@]+\s+)*(?:fun|func|def)\s+(?:<[^>]*>\s*)?(?:[\w.]+\.)?([A-Za-z_]\w*))");
        break;
    case Lang::ruby:
        add("def", R"(^\s*def\s+(?:self\.)?([A-Za-z_]\w*[?!=]?))");
        add("", R"(^\s*(?:class|module)\s+((?:[A-Z]\w*::)*[A-Z]\w*))");
        break;
    case Lang::php:
        add("function",
            R"(^\s*(?:(?:public|private|protected|static|abstract|final)\s+)*function\s+&?([A-Za-z_]\w*))");
        add("",
            R"(^\s*(?:(?:abstract|final|readonly)\s+)*(?:class|interface|trait|enum)\s+([A-Za-z_]\w*))");
        break;
    case Lang::shell:
        add("()", R"(^\s*(?:function\s+)?([A-Za-z_][\w:-]*)\s*\(\))");
        add("function", R"(^\s*function\s+([A-Za-z_][\w:-]*))");
        break;
    case Lang::lua:
        add("function", R"(^\s*(?:local\s+)?function\s+([\w.:]+))");
        break;
    case Lang::elixir:
        add("def", R"(^\s*def(?:p|macro|macrop)?\s+([a-z_]\w*[?!]?))");
        add("defmodule", R"(^\s*defmodule\s+([\w.]+))");
        break;
    }
    return t;
}

const std::vector<Pattern>& table(Lang lang) {
    static const auto all = [] {
        std::array<std::vector<Pattern>, static_cast<std::size_t>(Lang::elixir) + 1> out;
        for (std::size_t i = 0; i < out.size(); ++i) {
            out.at(i) = table_of(static_cast<Lang>(i));
        }
        return out;
    }();
    return all.at(static_cast<std::size_t>(lang));
}

// Words a loose pattern can capture that never name a definition.
bool keyword(std::string_view name) {
    static const std::unordered_set<std::string_view> kWords{
        "if",       "for",      "while",         "switch",   "return",      "sizeof",   "catch",
        "else",     "do",       "case",          "new",      "delete",      "throw",    "decltype",
        "alignof",  "typeof",   "static_assert", "function", "constructor", "operator", "defined",
        "noexcept", "requires", "co_await",      "assert",   "await",       "super",    "this"};
    return kWords.contains(name);
}

std::string_view last_component(std::string_view name) {
    const auto at = name.find_last_of(":.");
    return at == std::string_view::npos ? name : name.substr(at + 1);
}

bool in_word(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

char folded(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

// `text` holds `piece` (in small letters) at `at`, in any case.
bool stands_at(std::string_view text, std::size_t at, std::string_view piece) {
    return text.size() - at >= piece.size() &&
           std::ranges::equal(text.substr(at, piece.size()), piece, {}, folded);
}

// A file, read whole. The views are good until the callback returns.
struct Source {
    std::string_view path;
    Lang lang;
    std::string_view text;
};

// Reads the files side by side, the caller and helpers from `pool`, and gives each to `look` with
// the number of its worker. What is gone, unreadable, too big or binary has no definitions.
void read_each(const Sources& sources,
               const asio::any_io_executor& pool,
               const std::stop_token& stop,
               const std::function<void(std::size_t worker, const Source&)>& look) {
    std::vector<std::pair<std::string_view, Lang>> files;
    for (std::string_view rest = sources.paths, last; !rest.empty();) {
        const auto path = rest.substr(0, rest.find('\0'));
        rest.remove_prefix(std::min(path.size() + 1, rest.size()));
        if (path == std::exchange(last, path)) {
            continue; // in conflict: git lists each side
        }
        if (const auto lang = language_of(path)) {
            files.emplace_back(path, *lang);
        }
    }
    std::atomic<std::size_t> next{0};
    const auto work = [&](std::size_t worker) {
        for (auto i = next.fetch_add(1); i < files.size() && !stop.stop_requested();
             i = next.fetch_add(1)) {
            const auto& [path, lang] = files[i];
            const auto bytes = read_file_upto(sources.base / path, kMaxSourceBytes);
            if (bytes && *bytes && !looks_binary(**bytes)) {
                look(worker, {.path = path, .lang = lang, .text = **bytes});
            }
        }
    };
    constexpr std::size_t kFilesPerHelper = 64; // fewer: a helper costs more than it saves
    Crew crew(pool, std::min(crew_helpers(), files.size() / kFilesPerHelper), work);
    work(0);
}

// What each worker found, as one.
template <class T>
std::vector<T> joined(std::vector<std::vector<T>> parts) {
    std::vector<T> out;
    for (auto& part : parts) {
        std::ranges::move(part, std::back_inserter(out));
    }
    return out;
}

// The line of `text` around `at`, and where it begins.
std::pair<std::string_view, std::size_t> line_around(std::string_view text, std::size_t at) {
    const auto begin = text.substr(0, at).rfind('\n') + 1; // npos + 1: the first line
    return {text.substr(begin, text.find('\n', at) - begin), begin};
}

// The definitions in `source` whose last component is `last`.
void defined_in(const Source& source, std::string_view last, std::vector<Hit>& out) {
    const auto text = source.text;
    // The table takes a name of letters, digits and `_` whole: next to one more it is another.
    const bool word = std::ranges::all_of(last, in_word);
    std::uint32_t number = 1;
    std::size_t counted = 0;
    for (std::size_t at = 0; at < text.size();) {
        const auto found = simd::find_literal(text.substr(at), last);
        if (found == simd::kNpos) {
            return;
        }
        at += found;
        const auto end = at + last.size();
        if (word && ((at > 0 && in_word(text[at - 1])) || (end < text.size() && in_word(text[end])))) {
            at = end;
            continue;
        }
        const auto [line, begin] = line_around(text, at);
        for (auto& def : parse_defs(source.lang, line)) {
            if (last_component(def.name) == last) {
                number += static_cast<std::uint32_t>(
                    std::ranges::count(text.substr(counted, begin - counted), '\n'));
                counted = begin;
                out.push_back({.path = std::string(source.path),
                               .line = number,
                               .name = std::move(def.name)});
            }
        }
        at = begin + line.size() + 1;
    }
}

// What a name with a slip in it still has as it is: one of its halves. Of a short one the start,
// as half of it stands in every other line.
std::vector<std::string> pieces_of(std::string_view name) {
    constexpr std::size_t kLeast = 3;
    std::string small(name);
    std::ranges::transform(small, small.begin(), folded);
    if (small.size() < kLeast) {
        return {};
    }
    if (small.size() < 2 * kLeast) {
        return {small.substr(0, kLeast)};
    }
    const auto half = small.size() / 2;
    return {small.substr(0, half), small.substr(half)};
}

// Finds where one of some pieces may start, in any case: by its first two letters.
simd::MultiLiteral starts_of(const std::vector<std::string>& pieces) {
    const auto either = [](char c) {
        return std::array{c, c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c};
    };
    std::vector<std::string> out;
    for (const auto& piece : pieces) {
        for (const char first : either(piece[0])) {
            for (const char second : either(piece[1])) {
                out.push_back({first, second});
            }
        }
    }
    return simd::MultiLiteral(out);
}

// `path` from `dir`; empty for `dir` itself and for what is not in it.
std::string path_in(const std::filesystem::path& dir, const std::filesystem::path& path) {
    return path != dir && search::within(path, dir) ? path.lexically_relative(dir).generic_string()
                                                    : std::string();
}

} // namespace

std::optional<Lang> language_of(std::string_view path) {
    static const std::map<std::string_view, Lang, std::less<>> kByExt{
        {"c", Lang::c_cpp},   {"h", Lang::c_cpp},   {"cc", Lang::c_cpp},   {"cpp", Lang::c_cpp},
        {"cxx", Lang::c_cpp}, {"hpp", Lang::c_cpp}, {"hh", Lang::c_cpp},   {"hxx", Lang::c_cpp},
        {"ipp", Lang::c_cpp}, {"inl", Lang::c_cpp}, {"cu", Lang::c_cpp},   {"m", Lang::c_cpp},
        {"mm", Lang::c_cpp},  {"py", Lang::python}, {"pyi", Lang::python}, {"js", Lang::js_ts},
        {"jsx", Lang::js_ts}, {"mjs", Lang::js_ts}, {"cjs", Lang::js_ts},  {"ts", Lang::js_ts},
        {"tsx", Lang::js_ts}, {"mts", Lang::js_ts}, {"cts", Lang::js_ts},  {"go", Lang::go},
        {"rs", Lang::rust},   {"java", Lang::jvm},  {"kt", Lang::jvm},     {"kts", Lang::jvm},
        {"scala", Lang::jvm}, {"cs", Lang::jvm},    {"swift", Lang::jvm},  {"rb", Lang::ruby},
        {"php", Lang::php},   {"sh", Lang::shell},  {"bash", Lang::shell}, {"zsh", Lang::shell},
        {"lua", Lang::lua},   {"ex", Lang::elixir}, {"exs", Lang::elixir},
    };
    const auto slash = path.rfind('/');
    const auto base = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const auto dot = base.rfind('.');
    if (dot == std::string_view::npos || dot == 0) {
        return std::nullopt;
    }
    if (base.ends_with(".min.js") || base.ends_with(".d.ts")) {
        return std::nullopt; // bundles and generated declarations
    }
    const auto it = kByExt.find(base.substr(dot + 1));
    return it == kByExt.end() ? std::nullopt : std::optional<Lang>(it->second);
}

std::vector<Def> parse_defs(Lang lang, std::string_view text) {
    const auto& patterns = table(lang);
    std::vector<Def> out;
    std::uint32_t number = 0;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        auto line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        ++number;
        if (line.size() > kMaxLineChars ||
            line.find_first_not_of(" \t\r") == std::string_view::npos) {
            continue;
        }
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        const bool ends_statement = line[line.find_last_not_of(" \t")] == ';';
        for (const auto& p : patterns) {
            if (p.body && ends_statement) {
                continue; // a declaration or a call, never the definition
            }
            if (!p.hint.empty() && line.find(p.hint) == std::string_view::npos) {
                continue;
            }
            boost::cmatch m;
            bool hit = false;
            try {
                hit = boost::regex_search(line.data(), line.data() + line.size(), m, p.re);
            } catch (const std::runtime_error&) {
                continue; // Boost.Regex's backtracking limit: this line is no definition we know
            }
            if (!hit || !m[1].matched) {
                continue;
            }
            std::string name(m[1].first, m[1].second);
            if (keyword(last_component(name))) {
                continue;
            }
            out.push_back(Def{.name = std::move(name), .line = number});
            break; // one definition per line
        }
    }
    return out;
}

bool name_matches(std::string_view def, std::string_view query) {
    if (def == query) {
        return true;
    }
    const auto q_last = last_component(query);
    if (q_last.size() == query.size()) {
        return last_component(def) == query; // `bar` finds `Foo::bar` and `Foo.bar`
    }
    // qualified: the definition ends with it after a separator (`ns::Foo::bar` for `Foo::bar`)
    if (def.size() > query.size() && def.ends_with(query)) {
        const char sep = def[def.size() - query.size() - 1];
        return sep == ':' || sep == '.';
    }
    return false;
}

asio::awaitable<std::expected<Sources, std::string>>
sources_of(const search::GrepQuery& q,
           const std::optional<std::filesystem::path>& repo,
           const Ctx& ctx) {
    if (repo) {
        // A search below the top reads no more than that; one that is spelled through a link, all.
        auto listed = co_await gitq::working_files(
            *repo, path_in(*repo, q.root), path_in(*repo, q.scratch), ctx);
        if (!listed) {
            co_return std::unexpected(std::move(listed.error()));
        }
        if (std::optional<std::string>& paths = *listed) {
            co_return Sources{.base = *repo, .paths = std::move(*paths)};
        }
    }
    std::error_code ec;
    Sources out{.base = std::filesystem::is_directory(q.root, ec) ? q.root : q.root.parent_path()};
    const auto& pool = ctx.services.blocking;
    co_return co_await offload(pool, [&](const std::stop_token& stop) {
        (void)search::walk(
            search::WalkOptions{
                .root = out.base,
                .skip = {q.scratch},
                .rules = search::rules_for(out.base),
                .keep = [](std::string_view rel) { return language_of(rel).has_value(); },
                .pool = pool,
                .stop = stop},
            [&out](const search::WalkEntry& e) {
                out.paths.append(e.rel).push_back('\0');
                return true;
            });
        return std::move(out);
    });
}

asio::awaitable<std::vector<Hit>>
find_definitions(const Sources& sources, std::string_view name, const Ctx& ctx) {
    const auto last = last_component(name);
    if (last.empty()) {
        co_return std::vector<Hit>{};
    }
    const auto& pool = ctx.services.blocking;
    auto hits = co_await offload(pool, [&](const std::stop_token& stop) {
        std::vector<std::vector<Hit>> found(crew_helpers() + 1);
        read_each(sources, pool, stop, [&](std::size_t worker, const Source& source) {
            defined_in(source, last, found[worker]);
        });
        return joined(std::move(found));
    });
    if (last.size() != name.size()) {
        const auto spelled = [name](const Hit& hit) { return name_matches(hit.name, name); };
        // `Foo::bar` asked, `bar` defined inside a class body: the best there is
        const auto bare = [last](const Hit& hit) { return hit.name == last; };
        if (std::ranges::any_of(hits, spelled)) {
            std::erase_if(hits, std::not_fn(spelled));
        } else {
            std::erase_if(hits, std::not_fn(bare));
        }
    }
    std::ranges::sort(hits, [](const Hit& a, const Hit& b) {
        return std::tie(a.path, a.line) < std::tie(b.path, b.line);
    });
    co_return hits;
}

asio::awaitable<std::vector<std::string>>
near_names(const Sources& sources, std::string_view name, std::size_t n, const Ctx& ctx) {
    const auto last = last_component(name);
    const auto pieces = pieces_of(last);
    if (pieces.empty()) {
        co_return std::vector<std::string>{};
    }
    const auto starts = starts_of(pieces);
    const auto& pool = ctx.services.blocking;
    auto names = co_await offload(pool, [&](const std::stop_token& stop) {
        std::vector<std::vector<std::string>> found(crew_helpers() + 1);
        read_each(sources, pool, stop, [&](std::size_t worker, const Source& source) {
            const auto text = source.text;
            for (auto at = starts.find(text); at != simd::kNpos; at = starts.find(text, at)) {
                if (std::ranges::none_of(pieces, [text, at](const std::string& piece) {
                        return stands_at(text, at, piece);
                    })) {
                    ++at;
                    continue;
                }
                const auto [line, begin] = line_around(text, at);
                for (const auto& def : parse_defs(source.lang, line)) {
                    auto defined = std::string(last_component(def.name));
                    if (!nearest(last, std::span(&defined, 1), 1).empty()) {
                        found[worker].push_back(std::move(defined));
                    }
                }
                at = begin + line.size();
            }
        });
        return joined(std::move(found));
    });
    std::ranges::sort(names);
    const auto again = std::ranges::unique(names);
    names.erase(again.begin(), again.end());
    co_return nearest(last, names, n);
}

} // namespace lol::tools::symbols
