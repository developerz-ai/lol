#include "lol/tools/walk.hpp"

#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace lol::tools::search {

namespace {

constexpr std::size_t kMaxIgnoreFile = 5UZ * 1024 * 1024;
constexpr std::string_view kGlobMeta = "*?[{\\";
constexpr std::size_t kMaxBraceAlternatives = 1024;

// A POSIX named class (`[:digit:]`, inside a bracket expression) holds `c`; nullopt for a name
// git does not know.
std::optional<bool> named_class(std::string_view name, char c) {
    using Test = bool (*)(int);
    static constexpr std::array<std::pair<std::string_view, Test>, 12> kClasses{{
        {"alnum", [](int u) { return std::isalnum(u) != 0; }},
        {"alpha", [](int u) { return std::isalpha(u) != 0; }},
        {"blank", [](int u) { return u == ' ' || u == '\t'; }},
        {"cntrl", [](int u) { return std::iscntrl(u) != 0; }},
        {"digit", [](int u) { return std::isdigit(u) != 0; }},
        {"graph", [](int u) { return std::isgraph(u) != 0; }},
        {"lower", [](int u) { return std::islower(u) != 0; }},
        {"print", [](int u) { return std::isprint(u) != 0; }},
        {"punct", [](int u) { return std::ispunct(u) != 0; }},
        {"space", [](int u) { return std::isspace(u) != 0; }},
        {"upper", [](int u) { return std::isupper(u) != 0; }},
        {"xdigit", [](int u) { return std::isxdigit(u) != 0; }},
    }};
    const auto it = std::ranges::find(kClasses, name, &std::pair<std::string_view, Test>::first);
    if (it == kClasses.end()) {
        return std::nullopt;
    }
    return it->second(static_cast<unsigned char>(c));
}

// p[i] == '['. On a well-formed class: sets `hit` and moves i past ']'. A '[' without a closing
// ']' is a literal and returns false.
bool match_class(std::string_view p, std::size_t& i, char c, bool& hit) {
    std::size_t j = i + 1;
    bool negate = false;
    if (j < p.size() && (p[j] == '!' || p[j] == '^')) {
        negate = true;
        ++j;
    }
    bool found = false;
    bool first = true;
    while (j < p.size() && (p[j] != ']' || first)) {
        first = false;
        if (p.substr(j).starts_with("[:")) {
            if (const auto end = p.find(":]", j + 2); end != std::string_view::npos) {
                if (const auto in = named_class(p.substr(j + 2, end - j - 2), c)) {
                    found = found || *in;
                    j = end + 2;
                    continue;
                }
            }
        }
        char lo = p[j];
        if (lo == '\\' && j + 1 < p.size()) {
            lo = p[++j];
        }
        char hi = lo;
        if (j + 2 < p.size() && p[j + 1] == '-' && p[j + 2] != ']') {
            hi = p[j + 2];
            if (hi == '\\' && j + 3 < p.size()) {
                hi = p[j + 3];
                ++j;
            }
            j += 2;
        }
        if (c >= lo && c <= hi) {
            found = true;
        }
        ++j;
    }
    if (j >= p.size()) {
        return false; // unterminated: the caller treats '[' literally
    }
    i = j + 1;
    hit = c != '/' && (found != negate);
    return true;
}

// Failed (pattern rest, path rest) pairs, keyed by their remaining lengths: every recursive call
// gets a suffix of the original pattern and path, so a pair is tried at most once and many stars
// cost O(pattern × path), never a combinatorial retry.
class Memo {
public:
    explicit Memo(std::size_t path_size) : cols_(path_size + 1) {}

    [[nodiscard]] bool failed(std::string_view p, std::string_view s) const {
        return failed_.contains(key(p, s));
    }

    void fail(std::string_view p, std::string_view s) { failed_.insert(key(p, s)); }

private:
    [[nodiscard]] std::size_t key(std::string_view p, std::string_view s) const {
        return (p.size() * cols_) + s.size();
    }

    std::size_t cols_;
    std::unordered_set<std::size_t> failed_;
};

bool wm(std::string_view p, std::string_view s, Memo& memo);

bool wm_once(std::string_view p, std::string_view s, Memo& memo) {
    if (memo.failed(p, s)) {
        return false;
    }
    if (wm(p, s, memo)) {
        return true;
    }
    memo.fail(p, s);
    return false;
}

bool wm(std::string_view p, std::string_view s, Memo& memo) {
    std::size_t pi = 0;
    std::size_t si = 0;
    while (pi < p.size()) {
        const char c = p[pi];
        if (c == '*') {
            std::size_t q = pi;
            while (q < p.size() && p[q] == '*') {
                ++q;
            }
            const bool segment = (pi == 0 || p[pi - 1] == '/') && (q == p.size() || p[q] == '/');
            if (q - pi >= 2 && segment) {
                if (q == p.size()) {
                    return true; // trailing "**": everything below
                }
                const auto rest = p.substr(q + 1); // "**/" = zero or more directories
                for (std::size_t k = si;;) {
                    if (wm_once(rest, s.substr(k), memo)) {
                        return true;
                    }
                    const auto slash = s.find('/', k);
                    if (slash == std::string_view::npos) {
                        return false;
                    }
                    k = slash + 1;
                }
            }
            const auto rest = p.substr(q);
            for (std::size_t k = si;; ++k) {
                if (wm_once(rest, s.substr(k), memo)) {
                    return true;
                }
                if (k >= s.size() || s[k] == '/') {
                    return false;
                }
            }
        }
        if (si >= s.size()) {
            return false;
        }
        if (c == '?') {
            if (s[si] == '/') {
                return false;
            }
            ++pi;
            ++si;
            continue;
        }
        if (c == '[') {
            bool hit = false;
            if (match_class(p, pi, s[si], hit)) {
                if (!hit) {
                    return false;
                }
                ++si;
                continue;
            }
        }
        char lit = c;
        if (c == '\\' && pi + 1 < p.size()) {
            lit = p[++pi];
        }
        if (lit != s[si]) {
            return false;
        }
        ++pi;
        ++si;
    }
    return si == s.size();
}

std::string_view basename(std::string_view rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string_view::npos ? rel : rel.substr(slash + 1);
}

// Reads an ignore file without following a symlink; a missing or oversized file is no rules.
IgnoreRules load_rules(const std::filesystem::path& file) {
    // O_NONBLOCK: a FIFO named .gitignore must not hang the walk in open(); fstat rejects it.
    const UniqueFd fd(::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!fd) {
        return {};
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
        static_cast<std::size_t>(st.st_size) > kMaxIgnoreFile) {
        return {};
    }
    std::string text(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t got = 0;
    while (got < text.size()) {
        const auto n = ::read(fd.get(), text.data() + got, text.size() - got);
        if (n <= 0) {
            break;
        }
        got += static_cast<std::size_t>(n);
    }
    text.resize(got);
    return IgnoreRules::parse(text);
}

struct Scope {
    IgnoreRules rules;
    std::string lead;      // prepended to the walk-relative path (scopes above the walk root)
    std::size_t strip = 0; // walk-relative prefix length removed (scopes inside the walk)
};

class Walker {
public:
    Walker(const WalkOptions& options, const std::function<bool(const WalkEntry&)>& on_file)
        : opt_(options), on_file_(on_file) {}

    WalkStats run() {
        if (opt_.gitignore) {
            load_ancestors();
            if (opt_.root_may_be_ignored && root_ignored()) {
                return stats_;
            }
        }
        (void)dir(opt_.root, "");
        return stats_;
    }

private:
    // Ignore files between the enclosing repo root and the walk root (and info/exclude), so a
    // walk of src/ still honours the root's rules. Outside a repo, none.
    void load_ancestors() {
        std::vector<std::filesystem::path> chain;
        std::error_code ec;
        const bool root_is_repo = std::filesystem::exists(opt_.root / ".git", ec);
        for (auto d = opt_.root.parent_path(); !root_is_repo && !d.empty(); d = d.parent_path()) {
            chain.push_back(d);
            if (std::filesystem::exists(d / ".git", ec)) {
                break;
            }
            if (d == d.root_path()) {
                chain.clear();
                break;
            }
        }
        std::filesystem::path repo;
        if (root_is_repo) {
            repo = opt_.root;
        } else if (!chain.empty()) {
            repo = chain.back();
        } else if (!opt_.ignore_base.empty() && opt_.root != opt_.ignore_base &&
                   !opt_.root.lexically_relative(opt_.ignore_base).string().starts_with("..")) {
            for (auto d = opt_.root.parent_path();; d = d.parent_path()) {
                chain.push_back(d);
                if (d == opt_.ignore_base || d == d.root_path()) {
                    break;
                }
            }
            repo = opt_.ignore_base;
        }
        if (repo.empty()) {
            return;
        }
        const auto lead_of = [this](const std::filesystem::path& base) {
            auto rel = opt_.root.lexically_relative(base).generic_string();
            return rel == "." ? std::string() : rel + "/";
        };
        if (std::filesystem::is_directory(repo / ".git", ec)) {
            auto ex = load_rules(repo / ".git" / "info" / "exclude");
            if (!ex.empty()) {
                scopes_.push_back(Scope{.rules = std::move(ex), .lead = lead_of(repo), .strip = 0});
            }
        }
        for (const auto& dir : std::views::reverse(chain)) {
            auto rules = load_rules(dir / ".gitignore");
            if (!rules.empty()) {
                scopes_.push_back(
                    Scope{.rules = std::move(rules), .lead = lead_of(dir), .strip = 0});
            }
        }
    }

    // Whether the root or a directory between it and the repo is ignored by the ancestor scopes,
    // judged as the walk judges a directory it meets (innermost scope with a verdict wins).
    [[nodiscard]] bool root_ignored() const {
        auto depth_of = [](std::string_view lead) {
            return static_cast<std::size_t>(std::ranges::count(lead, '/'));
        };
        std::size_t deepest = 0; // components between the repo and the root
        for (const auto& s : scopes_) {
            deepest = std::max(deepest, depth_of(s.lead));
        }
        for (std::size_t j = 1; j <= deepest; ++j) {
            for (const auto& scope : std::views::reverse(scopes_)) {
                const auto below = depth_of(scope.lead); // root's depth under this scope's dir
                if (below + j <= deepest) {
                    continue; // ancestor j is this scope's dir or above it
                }
                // ancestor j relative to this scope's dir: the first (j - (deepest - below))
                // components of its lead
                std::size_t want = j - (deepest - below);
                std::size_t cut = 0;
                for (; want > 0; --want) {
                    cut = scope.lead.find('/', cut) + 1;
                }
                if (const auto v = scope.rules.match(scope.lead.substr(0, cut - 1), true)) {
                    if (*v) {
                        return true;
                    }
                    break;
                }
            }
        }
        return false;
    }

    [[nodiscard]] bool ignored(const std::string& rel, bool is_dir) const {
        for (const auto& scope : std::views::reverse(scopes_)) {
            const auto local = scope.lead + rel.substr(scope.strip);
            if (const auto verdict = scope.rules.match(local, is_dir)) {
                return *verdict;
            }
        }
        return false;
    }

    [[nodiscard]] bool skipped(const std::filesystem::path& p) const {
        return std::ranges::find(opt_.skip, p) != opt_.skip.end();
    }

    // false = the callback asked to stop.
    bool dir(const std::filesystem::path& abs, const std::string& rel) {
        std::size_t pushed = 0;
        if (opt_.gitignore) {
            auto rules = load_rules(abs / ".gitignore");
            if (!rules.empty()) {
                scopes_.push_back(Scope{.rules = std::move(rules),
                                        .lead = {},
                                        .strip = rel.empty() ? 0 : rel.size() + 1});
                pushed = 1;
            }
        }

        struct Item {
            std::string name;
            bool is_dir = false;
        };

        std::vector<Item> items;
        std::error_code ec;
        std::filesystem::directory_iterator it(abs, ec);
        if (ec) {
            ++stats_.unreadable_dirs;
        }
        for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            const auto st = it->symlink_status(ec);
            if (ec) {
                break;
            }
            if (std::filesystem::is_symlink(st)) {
                continue; // never followed: loops and escapes out of the tree
            }
            if (std::filesystem::is_directory(st)) {
                items.push_back(Item{.name = it->path().filename().string(), .is_dir = true});
            } else if (std::filesystem::is_regular_file(st)) {
                items.push_back(Item{.name = it->path().filename().string(), .is_dir = false});
            }
        }
        std::ranges::sort(items, {}, &Item::name);
        bool go_on = true;
        for (const auto& item : items) {
            if (item.name == ".git") {
                continue;
            }
            const auto child_rel = rel.empty() ? item.name : rel + "/" + item.name;
            const auto child_abs = abs / item.name;
            if (item.is_dir) {
                if (pruned_name(item.name) || skipped(child_abs) ||
                    (opt_.gitignore && ignored(child_rel, true))) {
                    continue;
                }
                if (!dir(child_abs, child_rel)) {
                    go_on = false;
                    break;
                }
                continue;
            }
            if (opt_.gitignore && ignored(child_rel, false)) {
                continue;
            }
            ++stats_.files;
            if (!on_file_(WalkEntry{.path = child_abs, .rel = child_rel})) {
                go_on = false;
                break;
            }
        }
        scopes_.resize(scopes_.size() - pushed);
        return go_on;
    }

    const WalkOptions& opt_;
    const std::function<bool(const WalkEntry&)>& on_file_;
    std::vector<Scope> scopes_;
    WalkStats stats_;
};

} // namespace

bool wildmatch(std::string_view pattern, std::string_view path) {
    Memo memo(path.size());
    return wm(pattern, path, memo);
}

namespace {

std::size_t saturating_mul(std::size_t a, std::size_t b, std::size_t cap) {
    if (a == 0 || b == 0) {
        return 0;
    }
    return a > cap / b ? cap : std::min(a * b, cap);
}

// How many alternatives `pattern` expands to, counted on views without building any, saturating
// at `cap`. Each comma group multiplies, its alternatives (with their own nested groups) add.
// Nesting deeper than 32 counts as over the cap (the recursion stays shallow).
std::size_t count_alternatives(std::string_view pattern, std::size_t cap, int nesting = 0) {
    constexpr int kMaxNesting = 32;
    if (nesting > kMaxNesting) {
        return cap;
    }
    std::size_t total = 1;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        const char c = pattern[i];
        if (c == '\\') {
            ++i;
            continue;
        }
        if (c != '{') {
            continue;
        }
        int depth = 0;
        std::vector<std::size_t> commas;
        std::size_t close = std::string_view::npos;
        for (std::size_t j = i; j < pattern.size(); ++j) {
            const char d = pattern[j];
            if (d == '\\') {
                ++j;
            } else if (d == '{') {
                ++depth;
            } else if (d == ',' && depth == 1) {
                commas.push_back(j);
            } else if (d == '}' && --depth == 0) {
                close = j;
                break;
            }
        }
        if (close == std::string_view::npos) {
            break; // an unclosed brace is literal from here on
        }
        if (!commas.empty()) {
            std::size_t sum = 0;
            std::size_t start = i + 1;
            commas.push_back(close);
            for (const auto end : commas) {
                sum = std::min(
                    cap,
                    sum + count_alternatives(pattern.substr(start, end - start), cap, nesting + 1));
                start = end + 1;
            }
            total = saturating_mul(total, sum, cap);
        }
        i = close;
    }
    return total;
}

// Appends the alternatives of `pattern` to `out`; false once `out` would pass `limit`.
bool expand_into(std::string_view pattern, std::vector<std::string>& out, std::size_t limit) {
    std::size_t open = std::string_view::npos;
    int depth = 0;
    std::vector<std::size_t> commas;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        const char c = pattern[i];
        if (c == '\\') {
            ++i;
            continue;
        }
        if (c == '{') {
            if (depth++ == 0) {
                open = i;
                commas.clear();
            }
        } else if (c == ',' && depth == 1) {
            commas.push_back(i);
        } else if (c == '}' && depth > 0) {
            --depth;
            if (depth != 0 || commas.empty()) {
                continue; // nested, or "{x}" which is literal
            }
            const auto head = pattern.substr(0, open);
            const auto tail = pattern.substr(i + 1);
            std::size_t start = open + 1;
            commas.push_back(i);
            for (const auto end : commas) {
                std::string alt(head);
                alt += pattern.substr(start, end - start);
                alt += tail;
                if (!expand_into(alt, out, limit)) {
                    return false;
                }
                start = end + 1;
            }
            return true;
        }
    }
    if (out.size() >= limit) {
        return false;
    }
    out.emplace_back(pattern);
    return true;
}

} // namespace

std::expected<std::vector<std::string>, std::string> expand_braces(std::string_view pattern) {
    std::vector<std::string> out;
    // Counted first: thousands of groups must be refused before any copy of the pattern is made.
    if (count_alternatives(pattern, kMaxBraceAlternatives + 1) > kMaxBraceAlternatives ||
        !expand_into(pattern, out, kMaxBraceAlternatives)) {
        return std::unexpected(std::format(
            "pattern `{}` expands to more than {} brace alternatives; split it or use a broader "
            "glob",
            pattern,
            kMaxBraceAlternatives));
    }
    return out;
}

GlobSplit split_glob(std::string_view pattern) {
    std::size_t cut = 0; // end of the literal prefix (index of the '/' after it)
    std::size_t seg = pattern.starts_with('/') ? 1 : 0;
    while (true) {
        const auto slash = pattern.find('/', seg);
        if (slash == std::string_view::npos) {
            break; // the last segment always stays in `rest`
        }
        if (pattern.substr(seg, slash - seg).find_first_of(kGlobMeta) != std::string_view::npos) {
            break;
        }
        cut = slash;
        seg = slash + 1;
    }
    if (cut == 0) {
        if (pattern.starts_with('/') && seg == 1) {
            return {.prefix = "/", .rest = std::string(pattern.substr(1))};
        }
        return {.prefix = {}, .rest = std::string(pattern)};
    }
    return {.prefix = std::string(pattern.substr(0, cut)),
            .rest = std::string(pattern.substr(cut + 1))};
}

IgnoreRules IgnoreRules::parse(std::string_view text) {
    IgnoreRules out;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        auto line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        while (!line.empty() && line.back() == ' ' &&
               (line.size() < 2 || line[line.size() - 2] != '\\')) {
            line.remove_suffix(1);
        }
        if (line.empty() || line.front() == '#') {
            continue;
        }
        Rule r;
        if (line.front() == '!') {
            r.negate = true;
            line.remove_prefix(1);
        } else if (line.starts_with("\\!") || line.starts_with("\\#")) {
            line.remove_prefix(1);
        }
        if (line.ends_with('/')) {
            r.dir_only = true;
            line.remove_suffix(1);
        }
        if (line.empty()) {
            continue;
        }
        r.anchored = line.find('/') != std::string_view::npos;
        if (line.front() == '/') {
            line.remove_prefix(1);
        }
        r.pattern = std::string(line);
        out.rules_.push_back(std::move(r));
    }
    return out;
}

std::optional<bool> IgnoreRules::match(std::string_view rel, bool is_dir) const {
    for (const auto& rule : std::views::reverse(rules_)) {
        if (rule.dir_only && !is_dir) {
            continue;
        }
        if (wildmatch(rule.pattern, rule.anchored ? rel : basename(rel))) {
            return !rule.negate;
        }
    }
    return std::nullopt;
}

bool pruned_name(std::string_view name) noexcept {
    static constexpr std::array<std::string_view, 14> kPruned{"node_modules",
                                                              ".venv",
                                                              "target",
                                                              "dist",
                                                              "build",
                                                              ".next",
                                                              "coverage",
                                                              "__pycache__",
                                                              ".ssh",
                                                              ".aws",
                                                              ".gnupg",
                                                              ".kube",
                                                              ".docker",
                                                              ".git"};
    return std::ranges::find(kPruned, name) != kPruned.end();
}

WalkStats walk(const WalkOptions& options, const std::function<bool(const WalkEntry&)>& on_file) {
    return Walker(options, on_file).run();
}

std::string display_path(const std::filesystem::path& abs, const std::filesystem::path& cwd) {
    const auto rel = abs.lexically_normal().lexically_relative(cwd.lexically_normal());
    auto s = rel.generic_string();
    if (s.empty() || s.starts_with("..")) {
        return abs.lexically_normal().string();
    }
    return s;
}

} // namespace lol::tools::search
