#include "lol/tools/index.hpp"

#include "lol/net/digest.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/near.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/workers.hpp"

#include <openssl/evp.h>

#include <boost/regex.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <format>
#include <map>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace lol::tools::symbols {

namespace {

// Bumped whenever a pattern below changes: an older cache is then rebuilt, never trusted.
// 2: every key names the language the bytes were parsed as.
constexpr std::string_view kTableVersion = "lol-symbols\t2";
// Bigger files are generated or data: never parsed.
constexpr std::size_t kMaxSourceBytes = 2UZ * 1024 * 1024;
// A definition line is short; a longer one is minified code and is skipped.
constexpr std::size_t kMaxLineChars = 400;
// The cache keeps content no current file has (another branch's) up to this many times the tree.
constexpr std::size_t kKeepFactor = 2;
// Checkouts whose index stays in memory (the main one and the worktrees in use); the least
// recently used one past this is dropped, and its cache file read again if it is asked for.
constexpr std::size_t kOpenIndexes = 8;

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

// Keys name the language: the same bytes in demo.py and demo.cpp have different definitions.
std::string key_of_bytes(Lang lang, std::string_view bytes) {
    return std::format("w{}:{:016x}:{}", std::to_underlying(lang), hash_bytes(bytes), bytes.size());
}

std::string key_of_blob(Lang lang, std::string_view oid) {
    return std::format("g{}:{}", std::to_underlying(lang), oid);
}

// Git's id of a blob with these bytes: SHA-1 (40 hex) or SHA-256 (64 hex) of "blob <size>\0"
// and the bytes. Empty for another length.
std::string blob_id(std::string_view bytes, std::size_t hex_size) {
    constexpr std::size_t kSha1Hex = 40;
    constexpr std::size_t kSha256Hex = 64;
    const EVP_MD* md = nullptr;
    if (hex_size == kSha1Hex) {
        md = net::sha1();
    } else if (hex_size == kSha256Hex) {
        md = net::sha256();
    } else {
        return {};
    }
    const auto header = std::format("blob {}", bytes.size());
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),
                                                                      &EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), md, nullptr) != 1 ||
        EVP_DigestUpdate(ctx.get(), header.data(), header.size() + 1) != 1 || // with its NUL
        EVP_DigestUpdate(ctx.get(), bytes.data(), bytes.size()) != 1 ||
        EVP_DigestFinal_ex(ctx.get(), digest.data(), &size) != 1) {
        return {};
    }
    std::string hex;
    hex.reserve(std::size_t{size} * 2);
    for (unsigned int i = 0; i < size; ++i) {
        hex += std::format("{:02x}", digest.at(i));
    }
    return hex;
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

std::vector<Source> sources_of(const gitq::RepoFiles& files, std::string_view skip) {
    const auto& changes = files.changes;
    std::vector<Source> out;
    out.reserve(files.indexed.size() + changes.untracked.size());
    for (const auto& f : files.indexed) {
        if (std::ranges::binary_search(changes.deleted, f.path)) {
            continue;
        }
        const bool changed = std::ranges::binary_search(changes.modified, f.path);
        out.push_back(Source{.path = f.path, .oid = changed ? std::string() : f.oid});
    }
    for (const auto& path : changes.untracked) {
        const std::string_view p(path);
        if (!skip.empty() && p.starts_with(skip) &&
            (p.size() == skip.size() || p[skip.size()] == '/')) {
            continue;
        }
        out.push_back(Source{.path = path, .oid = {}});
    }
    return out;
}

Index::Index(std::filesystem::path cache_file) : file_(std::move(cache_file)) {
}

void Index::load() {
    loaded_ = true;
    const auto text = read_file(file_);
    if (!text) {
        return; // no cache yet, or unreadable: rebuilt from the sources
    }
    std::string_view rest = *text;
    const auto first = rest.find('\n');
    if (rest.substr(0, first) != kTableVersion) {
        return; // another table: its definitions may differ
    }
    rest.remove_prefix(first == std::string_view::npos ? rest.size() : first + 1);
    std::unordered_map<std::string, std::vector<Def>> loaded;
    std::vector<Def>* current = nullptr;
    while (!rest.empty()) {
        const auto nl = rest.find('\n');
        const auto line = rest.substr(0, nl);
        rest = nl == std::string_view::npos ? std::string_view{} : rest.substr(nl + 1);
        if (line.starts_with('@')) {
            current = &loaded[std::string(line.substr(1))];
            continue;
        }
        const auto tab = line.find('\t');
        if (current == nullptr || tab == std::string_view::npos) {
            continue;
        }
        const auto digits = line.substr(0, tab);
        std::uint32_t number = 0;
        if (std::from_chars(digits.data(), digits.data() + digits.size(), number).ec !=
            std::errc{}) {
            continue;
        }
        current->push_back(Def{.name = std::string(line.substr(tab + 1)), .line = number});
    }
    const std::scoped_lock lock(m_);
    by_key_ = std::move(loaded);
}

void Index::save() const {
    std::string text(kTableVersion);
    text += '\n';
    for (const auto& [key, defs] : by_key_) {
        text += '@';
        text += key;
        text += '\n';
        for (const auto& d : defs) {
            text += std::format("{}\t{}\n", d.line, d.name);
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    // A cache: one that cannot be written is dropped (an old one would only cost a parse of what
    // changed since), and the next session parses again; nothing is lost.
    if (!write_private(file_, text)) {
        std::filesystem::remove(file_, ec);
    }
}

std::size_t Index::refresh(const std::filesystem::path& root,
                           std::span<const Source> files,
                           const boost::asio::any_io_executor& pool,
                           std::stop_token stop) {
    // One refresh at a time (the only writer of by_key_ and tree_, so it reads them unlocked);
    // m_ is taken only to publish, never across a file read or write: find() stays fast.
    const std::scoped_lock building(build_m_);
    if (!loaded_) {
        load();
    }

    struct Todo {
        std::string path;
        Lang lang;
        std::string oid; // empty: keyed by the bytes on disk
        // its key, and its definitions unless the cache had that key (then nothing is parsed)
        std::optional<std::pair<std::string, std::vector<Def>>> got;
    };

    std::vector<Todo> todo;
    std::vector<std::pair<std::string, std::string>> tree;
    tree.reserve(files.size());
    for (const auto& f : files) {
        const auto lang = language_of(f.path);
        if (!lang) {
            continue;
        }
        if (!f.oid.empty()) {
            auto key = key_of_blob(*lang, f.oid);
            if (by_key_.contains(key)) {
                tree.emplace_back(f.path, std::move(key));
                continue;
            }
            todo.push_back(Todo{.path = f.path, .lang = *lang, .oid = f.oid, .got = {}});
        } else {
            todo.push_back(Todo{.path = f.path, .lang = *lang, .oid = {}, .got = {}});
        }
    }
    // Files are claimed one at a time from a shared cursor: the caller and up to one helper per
    // core from the blocking pool; a stop ends every worker after its current file.
    std::atomic<std::size_t> next{0};
    auto work = [&](std::size_t) {
        for (auto i = next.fetch_add(1); i < todo.size() && !stop.stop_requested();
             i = next.fetch_add(1)) {
            auto& t = todo[i];
            auto bytes = read_file_upto(root / t.path, kMaxSourceBytes);
            if (!bytes || !*bytes || looks_binary(**bytes)) {
                continue; // gone, unreadable, too big or binary: no definitions to offer
            }
            // A blob id is trusted only for the bytes it names: a file edited (or staged) between
            // git's answer and this read is keyed by its bytes, so the blob never holds another
            // content's definitions.
            const std::string_view text = **bytes;
            auto key = !t.oid.empty() && blob_id(text, t.oid.size()) == t.oid
                           ? key_of_blob(t.lang, t.oid)
                           : key_of_bytes(t.lang, text);
            // Read without a lock: workers only read by_key_, and this refresh alone writes it,
            // after the crew is done. Unchanged content is never parsed again.
            auto defs = by_key_.contains(key) ? std::vector<Def>{} : parse_defs(t.lang, text);
            t.got.emplace(std::move(key), std::move(defs));
        }
    };
    {
        constexpr std::size_t kFilesPerHelper = 64; // fewer: a helper costs more than it saves
        Crew crew(pool, std::min(crew_helpers(), todo.size() / kFilesPerHelper), work);
        work(0);
    }
    std::size_t parsed = 0;
    bool changed = false;
    std::unique_lock lock(m_);
    for (auto& t : todo) {
        if (!t.got) {
            continue;
        }
        auto& [key, defs] = *t.got;
        if (const auto [it, added] = by_key_.try_emplace(key, std::move(defs)); added) {
            ++parsed;
            changed = true;
        }
        tree.emplace_back(std::move(t.path), std::move(key));
    }
    std::ranges::sort(tree);
    tree_ = std::move(tree);
    if (by_key_.size() > kKeepFactor * std::max<std::size_t>(tree_.size(), 1)) {
        std::unordered_set<std::string_view> live;
        for (const auto& [path, key] : tree_) {
            live.insert(key);
        }
        std::erase_if(by_key_, [&](const auto& kv) { return !live.contains(kv.first); });
        changed = true;
    }
    build_names();
    lock.unlock();
    if (changed) {
        save();
    }
    return parsed;
}

void Index::build_names() {
    names_.clear();
    for (std::uint32_t i = 0; i < tree_.size(); ++i) {
        const auto it = by_key_.find(tree_[i].second);
        if (it == by_key_.end()) {
            continue;
        }
        for (const auto& d : it->second) {
            names_.push_back(NameRef{.last = last_component(d.name), .file = i, .def = &d});
        }
    }
    std::ranges::sort(names_, [](const NameRef& a, const NameRef& b) {
        return std::tie(a.last, a.file, a.def->line) < std::tie(b.last, b.file, b.def->line);
    });
}

std::vector<Hit> Index::find(std::string_view name) const {
    const std::scoped_lock lock(m_);
    const auto last = last_component(name);
    const bool qualified = last.size() != name.size();
    const auto [from, to] = std::ranges::equal_range(names_, last, {}, &NameRef::last);
    std::vector<Hit> exact;
    std::vector<Hit> loose;
    for (const auto& ref : std::ranges::subrange(from, to)) {
        auto hit = Hit{.path = tree_[ref.file].first, .line = ref.def->line, .name = ref.def->name};
        if (name_matches(ref.def->name, name)) {
            exact.push_back(std::move(hit));
        } else if (qualified && ref.last.size() == ref.def->name.size()) {
            // `Foo::bar` asked, `bar` defined inside a class body: the best there is
            loose.push_back(std::move(hit));
        }
    }
    return exact.empty() ? loose : exact;
}

std::vector<std::string> Index::near_names(std::string_view name, std::size_t n) const {
    std::vector<std::string> distinct;
    {
        const std::scoped_lock lock(m_);
        for (const auto& ref : names_) { // sorted by `last`: equal names are neighbours
            if (distinct.empty() || distinct.back() != ref.last) {
                distinct.emplace_back(ref.last);
            }
        }
    }
    return nearest(last_component(name), distinct, n);
}

std::shared_ptr<Index> index_for(const std::filesystem::path& cache_file) {
    struct Open {
        std::filesystem::path file;
        std::shared_ptr<Index> index;
    };

    static std::mutex m;
    static std::vector<Open> open; // most recently used last; at most kOpenIndexes
    const std::scoped_lock lock(m);
    const auto it = std::ranges::find(open, cache_file, &Open::file);
    if (it != open.end()) {
        std::rotate(it, it + 1, open.end());
        return open.back().index;
    }
    if (open.size() == kOpenIndexes) {
        open.erase(open.begin()); // a caller still holding it keeps it alive until done
    }
    open.push_back(Open{.file = cache_file, .index = std::make_shared<Index>(cache_file)});
    return open.back().index;
}

} // namespace lol::tools::symbols
