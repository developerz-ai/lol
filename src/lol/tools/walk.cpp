#include "lol/tools/walk.hpp"

#include "lol/config/config.hpp"
#include "lol/config/env.hpp"
#include "lol/os/file.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/workers.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <deque>
#include <format>
#include <iterator>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <system_error>
#include <utility>

namespace lol::tools::search {

namespace {

constexpr std::size_t kMaxIgnoreFile = 5UZ * 1024 * 1024;
constexpr std::string_view kGlobMeta = "*?[{\\";
constexpr std::string_view kIgnoreMeta = "*?[\\"; // a brace is itself in a .gitignore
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
        if (c == lo || (c > lo && c <= hi)) { // of a range the wrong way round git takes `lo`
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

// Whether the pattern's element at p[i] (a character, `?`, a class, an escape) takes `c`; moves i
// past it.
bool takes(std::string_view p, std::size_t& i, char c) {
    if (p[i] == '[') {
        bool hit = false;
        if (match_class(p, i, c, hit)) {
            return hit;
        }
    }
    const bool any = p[i] == '?';
    if (p[i] == '\\' && i + 1 < p.size()) {
        ++i;
    }
    const char literal = p[i++];
    return any || literal == c;
}

// One segment of a pattern against one of a path: `*` is any run of characters. A miss goes back to
// the last star alone: what an earlier one could take more of, that one can too.
bool segment_match(std::string_view p, std::string_view s) {
    std::size_t pi = 0;
    std::size_t si = 0;
    std::size_t star = std::string_view::npos; // after it in the pattern
    std::size_t mark = 0;
    while (si < s.size()) {
        // The star first: a literal `*` in the name must not use it up as an equal character.
        if (pi < p.size() && p[pi] == '*') {
            star = ++pi;
            mark = si;
            continue;
        }
        if (pi < p.size() && takes(p, pi, s[si])) {
            ++si;
            continue;
        }
        if (star == std::string_view::npos) {
            return false;
        }
        pi = star;
        si = ++mark;
    }
    return p.find_first_not_of('*', pi) == std::string_view::npos;
}

// The segments of a pattern or a path still to come.
struct Segments {
    std::string_view text;
    bool more = true;

    // The first of them ends at `end`, before a '/' or a pattern's `\/`: the rest.
    [[nodiscard]] Segments after(std::size_t end) const {
        return end >= text.size()
                   ? Segments{.text = {}, .more = false}
                   : Segments{.text = text.substr(end + (text[end] == '\\' ? 2 : 1))};
    }
};

// Where the first segment of a pattern ends: a '/' in a class is part of the class.
std::size_t pattern_segment(std::string_view p) {
    const auto slash = std::min(p.find('/'), p.size());
    if (p.substr(0, slash).find_first_of("[\\") == std::string_view::npos) {
        return slash;
    }
    for (std::size_t i = 0; i < p.size();) {
        if (p[i] == '/' || p.substr(i).starts_with("\\/")) {
            return i;
        }
        (void)takes(p, i, '/');
    }
    return p.size();
}

std::string_view basename(std::string_view rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string_view::npos ? rel : rel.substr(slash + 1);
}

// Reads an ignore file from an fd opened without following a symlink; not a regular file or
// oversized is no rules.
IgnoreRules rules_from(const UniqueFd& fd) {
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

// O_NONBLOCK: a FIFO named .gitignore must not hang the walk in open(); fstat rejects it.
constexpr int kIgnoreOpen = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;

IgnoreRules load_rules(const std::filesystem::path& file) {
    return rules_from(UniqueFd(::open(file.c_str(), kIgnoreOpen)));
}

std::string first_line_of(const std::filesystem::path& file) {
    auto text = read_file_upto(file, 4096);
    std::string line = text && *text ? std::move(**text) : std::string();
    line.erase(std::min(line.find('\n'), line.size()));
    if (line.ends_with('\r')) {
        line.pop_back();
    }
    return line;
}

// Where a work tree's info/exclude lives: its git_dir, or for a linked worktree the main
// repository's, which its `commondir` names.
std::filesystem::path git_common_dir(const std::filesystem::path& tree) {
    auto own = git_dir(tree);
    const auto common = own.empty() ? std::string() : first_line_of(own / "commondir");
    return common.empty() ? own : (own / common).lexically_normal();
}

constexpr std::array<const char*, 3> kIgnoreFiles{".gitignore", ".ignore", ".rgignore"};

struct Scope {
    IgnoreRules rules;
    std::string lead;      // prepended to the walk-relative path (scopes above the walk root)
    std::size_t strip = 0; // walk-relative prefix length removed (scopes inside the walk)
    std::size_t kind = 0;  // of its file, in kIgnoreFiles
};

// The scopes in force in one directory, shared with every directory below it: by kind, the last
// first, and of one kind the innermost first. The first with a verdict decides.
struct ScopeChain {
    Scope scope;
    std::shared_ptr<const ScopeChain> outer;
};

using Scopes = std::shared_ptr<const ScopeChain>;

// `scopes` with one more, of a directory further in.
Scopes with_scope(const Scopes& scopes, Scope scope) {
    if (!scopes || scopes->scope.kind <= scope.kind) {
        return std::make_shared<const ScopeChain>(
            ScopeChain{.scope = std::move(scope), .outer = scopes});
    }
    return std::make_shared<const ScopeChain>(
        ScopeChain{.scope = scopes->scope, .outer = with_scope(scopes->outer, std::move(scope))});
}

// `scopes` without git's own files, which come last: a repository goes by no rule of the one it
// lies in. What the search tools are told holds on.
Scopes without_git(const Scopes& scopes) {
    if (!scopes || scopes->scope.kind == 0) {
        return nullptr;
    }
    return std::make_shared<const ScopeChain>(
        ScopeChain{.scope = scopes->scope, .outer = without_git(scopes->outer)});
}

// `buf` is the caller's scratch for scopes above the walk root (their lead is prepended), so a
// lookup allocates only while the buffer grows.
bool ignored_in(const Scopes& scopes, std::string_view rel, bool is_dir, std::string& buf) {
    for (const auto* s = scopes.get(); s != nullptr; s = s->outer.get()) {
        const auto tail = rel.substr(std::min(s->scope.strip, rel.size()));
        std::optional<bool> verdict;
        if (s->scope.lead.empty()) {
            verdict = s->scope.rules.match(tail, is_dir);
        } else {
            buf.assign(s->scope.lead);
            buf += tail;
            verdict = s->scope.rules.match(buf, is_dir);
        }
        if (verdict) {
            return *verdict;
        }
    }
    return false;
}

// One directory read whole, into a buffer its worker keeps: its ignore files are known before any
// of its names is judged, and none is asked for that is not there.
class Listing {
public:
    // false: it could not be read, or not to its end; what was read before that stays.
    [[nodiscard]] bool read(int dir) {
        constexpr std::size_t kRoom = 32UZ * 1024;
        constexpr std::size_t kKept = 1024UZ * 1024; // a huge directory's buffer is given back
        used_ = 0;
        if (raw_.size() > kKept) {
            std::vector<char>().swap(raw_);
        }
        for (;;) {
            if (raw_.size() - used_ < kRoom) {
                raw_.resize(std::max(2 * raw_.size(), kRoom));
            }
            // Not readdir(3), which allocates, and copies one entry a call.
            const auto n = os::read_entries(dir, std::span(raw_).subspan(used_));
            if (n <= 0) {
                return n == 0;
            }
            used_ += static_cast<std::size_t>(n);
        }
    }

    [[nodiscard]] bool has(std::string_view wanted) const {
        bool found = false;
        each([&](const char* name, unsigned char) { return !(found = wanted == name); });
        return found;
    }

    // each(name, d_type) for every entry but `.` and `..`, until it returns false. The name is a C
    // string: a system call may take it.
    template <class Each>
    void each(Each&& each) const {
        for (std::size_t at = 0; at < used_;) {
            const auto entry = os::entry_at(raw_.data(), at);
            at = entry.next;
            const std::string_view name(entry.name);
            if (name != "." && name != ".." && !each(entry.name, entry.type)) {
                return;
            }
        }
    }

private:
    std::vector<char> raw_;
    std::size_t used_ = 0;
};

// Whether an entry is a directory or a regular file; a link, a socket and the like are neither.
unsigned char type_of(int dir, const char* name, unsigned char listed) {
    if (listed != DT_UNKNOWN) {
        return listed;
    }
    struct stat st{};
    if (::fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        return DT_UNKNOWN;
    }
    return S_ISDIR(st.st_mode) ? DT_DIR : (S_ISREG(st.st_mode) ? DT_REG : DT_LNK);
}

// `outer` with the rules of the directory just listed. `strip`: how much of a walk-relative path
// leads to it.
Scopes with_own_rules(Scopes outer, int dir, const Listing& listing, std::size_t strip) {
    std::array<bool, kIgnoreFiles.size()> there{};
    listing.each([&there](const char* name, unsigned char) {
        for (std::size_t i = 0; i < there.size() && *name == '.'; ++i) {
            there.at(i) = there.at(i) || std::string_view(kIgnoreFiles.at(i)) == name;
        }
        return true;
    });
    for (std::size_t i = 0; i < there.size(); ++i) {
        if (!there.at(i)) {
            continue;
        }
        auto rules = rules_from(UniqueFd(::openat(dir, kIgnoreFiles.at(i), kIgnoreOpen)));
        if (!rules.empty()) {
            outer = with_scope(
                outer, Scope{.rules = std::move(rules), .lead = {}, .strip = strip, .kind = i});
        }
    }
    return outer;
}

// One directory's listing, in name order: the files kept and the directories walked. Written by
// one worker, then published through `ready`; read by the emitting thread only after that. The
// names share one string: a tree of 200,000 files has no 200,000 of them.
struct Node {
    struct Item {
        std::size_t at = 0; // of its name in `names`
        std::size_t size = 0;
        std::unique_ptr<Node> dir; // null: a file
        std::int64_t mtime_ns = 0;
        std::shared_ptr<void> prepared; // WalkOptions::prepare's answer
    };

    [[nodiscard]] std::string_view name(const Item& item) const {
        return std::string_view(names).substr(item.at, item.size);
    }

    std::string names;
    std::vector<Item> items;
    std::atomic<bool> ready{false}; // set once, after items: the emitter reads them only then
    // What must be done before it is ready: the listing, and each Task that prepares files.
    std::atomic<std::size_t> left{1};
    // Its task is in a lane: a worker may write it from now on. Set and read by its parent's
    // lister only, so a parent that fails mid-listing knows which children nobody will list.
    bool queued = false;
};

// One spelling for a path that is compared as a string: lexically normal, no trailing slash
// ("/repo/" and "/repo//tmp/lol" are "/repo" and "/repo/tmp/lol").
std::string normal_path(const std::filesystem::path& p) {
    auto out = p.lexically_normal().string();
    while (out.size() > 1 && out.ends_with('/')) {
        out.pop_back();
    }
    return out;
}

// Work on one directory: listing it, or preparing the files [from, to) of its items.
struct Task {
    Node* node = nullptr;
    std::string rel;
    Scopes scopes;
    std::size_t from = 0;
    std::size_t to = 0;
};

class Walker {
public:
    Walker(const WalkOptions& options, const std::function<bool(const WalkEntry&)>& on_file)
        : opt_(options), on_file_(on_file), root_path_(normal_path(options.root)) {
        // Under a root named through a link, what is skipped may be spelled either way.
        std::error_code ec;
        std::vector<std::filesystem::path> dirs = lol_state_dirs();
        for (const auto& dir : opt_.skip) {
            dirs.push_back(dir);
            if (auto real = std::filesystem::weakly_canonical(dir, ec); !ec) {
                dirs.push_back(std::move(real));
            }
        }
        const auto files = lol_state_files();
        leave_out(root_path_, {}, dirs, files);
        if (const auto real = std::filesystem::weakly_canonical(opt_.root, ec); !ec) {
            leave_out(normal_path(real), {}, dirs, files);
        }
        if (opt_.enter) {
            for (const auto& prefix : opt_.enter->prefixes()) {
                follow_links_in(prefix, dirs, files);
            }
        }
    }

    Walker(const Walker&) = delete;
    Walker& operator=(const Walker&) = delete;
    Walker(Walker&&) = delete;
    Walker& operator=(Walker&&) = delete;

    ~Walker() { halt(); } // every helper returns before the tree they write into goes

    // Whether an enclosing ignore file ignores the root (or a directory between it and the
    // repo): the ancestors' rules alone, nothing below the root is listed.
    [[nodiscard]] bool ignores_root() {
        load_ancestors();
        return root_ignored();
    }

    // rules_for(): whose rules leave something of the root to see.
    [[nodiscard]] Rules rules() {
        load_ancestors();
        const UniqueFd dir(::open(root_path_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        Listing listing;
        if (!dir || !listing.read(dir.get())) {
            return Rules::all; // the walk says so
        }
        const bool outside = root_ignored();
        if (!outside && shows(listing, with_own_rules(chained(), dir.get(), listing, 0))) {
            return Rules::all;
        }
        return shows(listing, with_own_rules({}, dir.get(), listing, 0)) ? Rules::own : Rules::none;
    }

    WalkStats run() {
        Scopes scopes;
        if (opt_.rules == Rules::all) {
            load_ancestors();
            if (opt_.root_may_be_ignored && root_ignored()) {
                WalkStats none;
                if (opt_.name_ignored) {
                    none.ignored.add("");
                }
                return none;
            }
            scopes = chained();
            rg_differs_ = std::ranges::any_of(ancestors_,
                                              [](const Scope& s) { return s.rules.rg_differs(); });
        }
        // Lane 0 is the calling thread's; helpers come from the blocking pool, bounded by the
        // cores (and by `threads` when the caller asks for fewer).
        auto helpers = opt_.pool ? crew_helpers() : 0;
        if (opt_.threads != 0) {
            helpers = std::min(helpers, opt_.threads - 1);
        }
        for (std::size_t i = 0; i <= helpers; ++i) {
            lanes_.push_back(std::make_unique<Lane>());
        }
        push(0, one(Task{.node = &root_, .rel = {}, .scopes = std::move(scopes)}));
        on_stop_.emplace(opt_.stop, std::function<void()>([this] {
                             stop_.store(true);
                             wake();
                         }));
        crew_.emplace(opt_.pool, helpers, [this](std::size_t i) { work(i); });
        WalkStats stats;
        std::string rel;
        (void)emit(root_, rel, stats);
        halt();
        stats.peak_ahead = peak_ahead_.load();
        stats.unreadable = unreadable_.load();
        stats.pruned = std::move(pruned_);
        stats.ignored = std::move(ignored_);
        stats.rg_differs = rg_differs_.load();
        stats.nested = nested_.load();
        return stats;
    }

private:
    // A worker's own: the tasks it queued, and the buffer it reads a directory into.
    struct Lane {
        std::mutex m;
        std::deque<Task> tasks;
        Listing listing;
    };

    static std::vector<Task> one(Task task) {
        std::vector<Task> out;
        out.push_back(std::move(task));
        return out;
    }

    // `path` relative to `root`; nullopt when it is not below it.
    [[nodiscard]] static std::optional<std::string> below(std::string_view path,
                                                          std::string_view root) {
        if (root == "/") {
            root = {};
        }
        if (path.size() <= root.size() || !path.starts_with(root) || path[root.size()] != '/') {
            return std::nullopt;
        }
        return std::string(path.substr(root.size() + 1));
    }

    // Notes what of `dirs` and `files` is not to be met at or below `lead`, the walk's name for the
    // directory `real` ("": the root, which the call named itself).
    void leave_out(const std::string& real,
                   const std::string& lead,
                   std::span<const std::filesystem::path> dirs,
                   std::span<const std::filesystem::path> files) {
        const auto start = lead.empty() ? lead : lead + "/";
        for (const auto& dir : dirs) {
            const auto path = normal_path(dir);
            if (auto rel = below(path, real)) {
                skip_.push_back(start + *rel);
            } else if (!lead.empty() && !path.empty() && (path == real || below(real, path))) {
                skip_.push_back(lead);
            }
        }
        for (const auto& file : files) {
            if (auto rel = below(normal_path(file), real)) {
                skip_files_.push_back(start + *rel);
            }
        }
    }

    // A link to a directory in a glob's literal prefix was named by the call, as a root that is
    // one: it is walked, wherever it leads. One met below it is not, so none leads round in a
    // circle.
    void follow_links_in(const std::string& prefix,
                         std::span<const std::filesystem::path> dirs,
                         std::span<const std::filesystem::path> files) {
        for (auto end = prefix.find('/');; end = prefix.find('/', end + 1)) {
            const auto rel = prefix.substr(0, end);
            const auto path = opt_.root / rel;
            std::error_code ec;
            if (!rel.empty() && std::filesystem::is_symlink(path, ec) &&
                std::filesystem::is_directory(path, ec)) {
                const auto real = std::filesystem::canonical(path, ec);
                if (!ec) {
                    links_.push_back(rel);
                    leave_out(normal_path(real), rel, dirs, files);
                }
            }
            if (end == std::string::npos) {
                return;
            }
        }
    }

    // The ancestors' scopes as a chain.
    [[nodiscard]] Scopes chained() const {
        Scopes scopes;
        for (const auto& s : ancestors_) {
            scopes = std::make_shared<const ScopeChain>(
                ScopeChain{.scope = s, .outer = std::move(scopes)});
        }
        return scopes;
    }

    // Whether these rules leave an entry of the root in sight. A placeholder is none (`/log/*` with
    // `!/log/.keep`); a directory that holds nothing else has nothing they hide.
    [[nodiscard]] static bool shows(const Listing& listing, const Scopes& scopes) {
        bool hidden = false;
        bool shown = false;
        std::string buf;
        listing.each([&](const char* entry, unsigned char type) {
            const std::string_view name(entry);
            if (name.starts_with('.')) {
                return true;
            }
            shown = !ignored_in(scopes, name, type == DT_DIR, buf);
            hidden = true;
            return !shown;
        });
        return shown || !hidden;
    }

    // Ignore files between the enclosing repo root and the walk root (and info/exclude), so a
    // walk of src/ still honours the root's rules. Outside a repo, none.
    void load_ancestors() {
        auto top = enclosing_repo(opt_.root);
        if (top.empty() && within(opt_.root, opt_.ignore_base)) {
            top = opt_.ignore_base;
        }
        if (top.empty()) {
            return;
        }
        std::vector<std::filesystem::path> chain; // from the root's parent up
        for (auto d = opt_.root; d != top && d != d.root_path();) {
            d = d.parent_path();
            chain.push_back(d);
        }
        const auto lead_of = [this](const std::filesystem::path& base) {
            auto rel = opt_.root.lexically_relative(base).generic_string();
            return rel == "." ? std::string() : rel + "/";
        };
        if (const auto common = git_common_dir(top); !common.empty()) {
            auto ex = load_rules(common / "info" / "exclude");
            if (!ex.empty()) {
                ancestors_.push_back(Scope{.rules = std::move(ex), .lead = lead_of(top)});
            }
        }
        for (const auto& dir : std::views::reverse(chain)) {
            for (std::size_t kind = 0; kind < kIgnoreFiles.size(); ++kind) {
                auto rules = load_rules(dir / kIgnoreFiles.at(kind));
                if (!rules.empty()) {
                    ancestors_.push_back(
                        Scope{.rules = std::move(rules), .lead = lead_of(dir), .kind = kind});
                }
            }
        }
        std::ranges::stable_sort(ancestors_, {}, &Scope::kind); // the last with a verdict decides
    }

    // Whether the root or a directory between it and the repo is ignored by the ancestor scopes,
    // judged as the walk judges a directory it meets.
    [[nodiscard]] bool root_ignored() const {
        auto depth_of = [](std::string_view lead) {
            return static_cast<std::size_t>(std::ranges::count(lead, '/'));
        };
        std::size_t deepest = 0; // components between the repo and the root
        for (const auto& s : ancestors_) {
            deepest = std::max(deepest, depth_of(s.lead));
        }
        for (std::size_t j = 1; j <= deepest; ++j) {
            for (const auto& scope : std::views::reverse(ancestors_)) {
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

    // Queues tasks of worker `lane`'s, the last one to be taken first. All of them, or (out of
    // memory) none and an exception.
    void push(std::size_t lane, std::vector<Task> tasks) {
        if (tasks.empty()) {
            return;
        }
        pending_.fetch_add(tasks.size()); // first: a worker may be done with one at once
        try {
            auto& to = *lanes_[lane];
            const std::scoped_lock lock(to.m);
            to.tasks.insert(to.tasks.end(),
                            std::make_move_iterator(tasks.begin()),
                            std::make_move_iterator(tasks.end()));
            for (const auto& t : std::views::reverse(to.tasks) | std::views::take(tasks.size())) {
                if (t.to == 0) {
                    t.node->queued = true;
                }
            }
            queued_.fetch_add(tasks.size());
        } catch (...) {
            pending_.fetch_sub(tasks.size());
            throw;
        }
        wake(); // all: the emitter waits on the same signal, and must not take a helper's wake-up
    }

    // Own lane from the back (depth first, warm caches), else steal the oldest from another. The
    // emitter (lane 0) takes the newest everywhere: it lists only while it waits, and the newest
    // task is the one it needs next; the oldest would list the far end of the tree ahead of it,
    // past the bound the helpers keep.
    std::optional<Task> take(std::size_t self) {
        if (queued_.load() == 0) {
            return std::nullopt;
        }
        for (std::size_t k = 0; k < lanes_.size(); ++k) {
            auto& lane = *lanes_[(self + k) % lanes_.size()];
            const std::scoped_lock lock(lane.m);
            if (lane.tasks.empty()) {
                continue;
            }
            Task t;
            if (k == 0 || self == 0) {
                t = std::move(lane.tasks.back());
                lane.tasks.pop_back();
            } else {
                t = std::move(lane.tasks.front());
                lane.tasks.pop_front();
            }
            queued_.fetch_sub(1);
            return t;
        }
        return std::nullopt;
    }

    [[nodiscard]] bool stopping() const noexcept {
        return stop_.load() || opt_.stop.stop_requested();
    }

    // Does one queued task; false when none was queued.
    bool step(std::size_t self) {
        auto task = take(self);
        if (!task) {
            return false;
        }
        if (task->to > 0) {
            prepare(*task->node, task->rel, task->from, task->to);
            done(*task->node);
        } else {
            list(self, *task);
        }
        if (pending_.fetch_sub(1) == 1) {
            wake();
        }
        return true;
    }

    // A lock and a system call only when a worker sleeps. No wake-up is lost: who goes to sleep
    // counts itself first and then looks at the state, who changes the state then looks at the
    // count, and both are in the one order of sequentially consistent operations.
    void wake() {
        if (asleep_.load() == 0) {
            return;
        }
        const std::scoped_lock lock(idle_m_);
        idle_.notify_all();
    }

    template <class Ready>
    void sleep_until(Ready ready) {
        std::unique_lock lock(idle_m_);
        asleep_.fetch_add(1);
        idle_.wait(lock, ready);
        asleep_.fetch_sub(1);
    }

    // A helper's loop: list until every directory is done or the walk stops.
    // A helper lists ahead of the emitter only while at most `ahead` entries wait to be
    // emitted: a slow callback (a big file scanned) must not let the helpers hold the whole tree.
    void work(std::size_t self) {
        while (!stopping()) {
            if (!too_far_ahead() && step(self)) {
                continue;
            }
            bool counted = false;
            sleep_until([&] {
                const bool far = too_far_ahead();
                const bool go = stopping() || pending_.load() == 0 || (queued_.load() > 0 && !far);
                if (!go && far && opt_.held_back != nullptr && !std::exchange(counted, true)) {
                    opt_.held_back->fetch_add(1);
                }
                return go;
            });
            if (pending_.load() == 0) {
                return;
            }
        }
    }

    [[nodiscard]] bool too_far_ahead() const noexcept { return held_.load() > opt_.ahead; }

    // `n` listed entries were emitted and freed: a helper held back may list again.
    void release(std::size_t n) {
        const auto before = held_.fetch_sub(n);
        if (before > opt_.ahead && before - n <= opt_.ahead) {
            wake();
        }
    }

    // The emitting thread waits for a node by listing directories itself while any is queued, so
    // the walk finishes on the caller alone when the pool has no thread to spare. false: stopped.
    bool await_ready(const Node& node) {
        while (!node.ready.load()) {
            if (stopping()) {
                return false;
            }
            if (!step(0)) {
                sleep_until([&] { return node.ready.load() || queued_.load() > 0 || stopping(); });
            }
        }
        return true;
    }

    [[nodiscard]] bool tracked(const std::vector<std::string> Tracked::* which,
                               std::string_view rel) const {
        return opt_.tracked && std::ranges::binary_search((*opt_.tracked).*which, rel);
    }

    // One part of what a node waits for is done; the last one publishes it.
    void done(Node& node) {
        if (node.left.fetch_sub(1) == 1) {
            node.ready.store(true);
            wake();
        }
    }

    // The scopes of a repository met below the root (a submodule, a clone), for its top.
    [[nodiscard]] Scopes of_nested_repo(const Scopes& outer, const std::string& rel) {
        for (const auto* s = outer.get(); s != nullptr; s = s->outer.get()) {
            if (s->scope.kind == 0) {
                nested_.store(true);
            }
        }
        auto scopes = without_git(outer);
        const auto common = git_common_dir(std::filesystem::path(root_path_) / rel);
        auto own = common.empty() ? IgnoreRules() : load_rules(common / "info" / "exclude");
        if (!own.empty()) {
            scopes = with_scope(
                scopes, Scope{.rules = std::move(own), .lead = {}, .strip = rel.size() + 1});
        }
        return scopes;
    }

    // Reads one directory into its node and queues its subdirectories; always publishes the node,
    // so the emitting thread never waits for ever.
    void list(std::size_t self, Task& task) {
        auto& node = *task.node;
        try {
            list_into(self, task);
        } catch (...) {
            // Out of memory mid-listing: reported as unreadable, never a hang and never a free of
            // a child a worker may hold. A child already queued stays (it is listed as usual); one
            // never queued is published empty, so the emitter does not wait for it for ever.
            for (auto& item : node.items) {
                if (item.dir && !item.dir->queued) {
                    item.dir->ready.store(true);
                }
            }
            unreadable_.fetch_add(1);
        }
        done(node);
    }

    void list_into(std::size_t self, Task& task) {
        // From the root's own descriptor: the kernel looks up what lies below it, not the way
        // there.
        const bool at_root = task.rel.empty();
        const int follow = std::ranges::contains(links_, task.rel) ? 0 : O_NOFOLLOW;
        const UniqueFd dir(at_root ? ::open(root_path_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)
                                   : ::openat(root_fd_.get(),
                                              task.rel.c_str(),
                                              O_RDONLY | O_DIRECTORY | O_CLOEXEC | follow));
        auto& listing = lanes_[self]->listing;
        if (!dir || !listing.read(dir.get())) {
            unreadable_.fetch_add(1);
            if (!dir) {
                return;
            }
        }
        if (at_root) { // no other task is queued yet: this is read from now on, never written
            root_fd_ = UniqueFd(::fcntl(dir.get(), F_DUPFD_CLOEXEC, 0));
        }
        auto scopes = std::move(task.scopes);
        const bool obey = opt_.rules != Rules::none;
        if (obey) {
            if (!at_root && listing.has(".git")) {
                scopes = of_nested_repo(scopes, task.rel);
            }
            const auto outer = scopes;
            scopes = with_own_rules(
                std::move(scopes), dir.get(), listing, at_root ? 0 : task.rel.size() + 1);
            for (const auto* in = scopes == outer ? nullptr : scopes.get(); in != nullptr;
                 in = in->outer.get()) {
                if (in->scope.rules.rg_differs()) {
                    rg_differs_.store(true);
                }
            }
        }
        std::vector<Node::Item> items;
        FirstFew pruned;
        FirstFew ignored;
        std::string names;
        std::string lead_buf; // ignored_in's scratch
        // One buffer for every child's path: the directory's own, then each name in turn.
        std::string rel = task.rel;
        if (!rel.empty()) {
            rel += '/';
        }
        const auto rel_base = rel.size();
        listing.each([&](const char* entry, unsigned char listed) {
            const std::string_view name(entry);
            if (name == ".git") {
                return true;
            }
            auto type = type_of(dir.get(), entry, listed);
            rel.resize(rel_base);
            rel += name;
            if (type == DT_LNK && std::ranges::contains(links_, rel)) {
                type = DT_DIR;
            }
            if (type != DT_DIR && type != DT_REG) {
                return true; // no other link is followed: loops and escapes out of the tree
            }
            Node::Item item{.at = names.size(), .size = name.size(), .dir = {}, .prepared = {}};
            if (type == DT_DIR) {
                const auto gate = opt_.enter ? (*opt_.enter)(rel) : Enter::yes;
                if (gate == Enter::no || std::ranges::contains(skip_, rel)) {
                    return true;
                }
                if (obey && ignored_in(scopes, rel, true, lead_buf)) {
                    if (gate == Enter::named && opt_.name_ignored) {
                        ignored.add(rel + "/");
                    }
                    return true;
                }
                if (gate != Enter::named) {
                    if (pruned_name(name)) {
                        return true;
                    }
                    if (prunable_name(name) && !tracked(&Tracked::dirs, rel)) {
                        pruned.add(rel);
                        return true;
                    }
                }
                item.dir = std::make_unique<Node>();
            } else {
                const bool hidden = obey && ignored_in(scopes, rel, false, lead_buf);
                if ((hidden && !opt_.name_ignored) ||
                    (prunable_file(name) && !tracked(&Tracked::files, rel)) ||
                    std::ranges::contains(skip_files_, rel) || (opt_.keep && !opt_.keep(rel))) {
                    return true;
                }
                if (hidden) {
                    ignored.add(rel);
                    return true;
                }
                if (opt_.mtime || opt_.over > 0) {
                    struct stat st{};
                    const bool known = ::fstatat(dir.get(), entry, &st, AT_SYMLINK_NOFOLLOW) == 0;
                    if (opt_.over > 0 &&
                        (!known || static_cast<std::uint64_t>(st.st_size) <= opt_.over)) {
                        return true;
                    }
                    item.mtime_ns = (static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1'000'000'000) +
                                    st.st_mtim.tv_nsec;
                }
            }
            names += name;
            items.push_back(std::move(item));
            return true;
        });
        auto& node = *task.node;
        node.names = std::move(names);
        node.items = std::move(items);
        std::ranges::sort(node.items, {}, [&node](const Node::Item& i) { return node.name(i); });
        const auto held = held_.fetch_add(node.items.size()) + node.items.size();
        for (auto peak = peak_ahead_.load(); held > peak;) {
            if (peak_ahead_.compare_exchange_weak(peak, held)) {
                break;
            }
        }
        // What can fail (the lists, building each task) is done before any child is published: a
        // worker may hold a queued child from then on.
        if (pruned.count + ignored.count > 0) {
            const std::scoped_lock lock(said_m_);
            pruned_.add(pruned);
            ignored_.add(ignored);
        }
        // Last pushed is taken first by this worker: queued in reverse, so the first subdirectory
        // (the one the emitting thread waits for next) is listed first.
        std::vector<Task> below;
        for (auto& item : std::views::reverse(node.items)) {
            if (item.dir) {
                rel.resize(rel_base);
                rel += node.name(item);
                below.push_back(Task{.node = item.dir.get(), .rel = rel, .scopes = scopes});
            }
        }
        push(self, std::move(below));
        if (opt_.prepare) {
            prepare_all(self, node, task.rel);
        }
    }

    // The files of a directory in pieces, so that a directory with thousands is no one worker's.
    void prepare_all(std::size_t self, Node& node, const std::string& rel) {
        constexpr std::size_t kPiece = 64;
        std::vector<Task> pieces;
        for (std::size_t from = kPiece; from < node.items.size(); from += kPiece) {
            pieces.push_back(Task{.node = &node,
                                  .rel = rel,
                                  .scopes = {},
                                  .from = from,
                                  .to = std::min(from + kPiece, node.items.size())});
        }
        std::ranges::reverse(pieces);
        const auto n = pieces.size();
        node.left.fetch_add(n);
        try {
            push(self, std::move(pieces));
        } catch (...) { // nothing was queued: nobody but this worker will do it
            node.left.fetch_sub(n);
            prepare(node, rel, kPiece, node.items.size());
        }
        prepare(node, rel, 0, std::min(kPiece, node.items.size()));
    }

    void prepare(Node& node, const std::string& dir, std::size_t from, std::size_t to) {
        std::string rel;
        for (auto i = from; i < to && !stopping(); ++i) {
            auto& item = node.items[i];
            if (item.dir) {
                continue;
            }
            try {
                rel.assign(dir);
                rel += dir.empty() ? "" : "/";
                rel += node.name(item);
                item.prepared = opt_.prepare(
                    WalkEntry{.root = opt_.root, .rel = rel, .mtime_ns = item.mtime_ns});
            } catch (...) { // out of memory for this one: the walk goes on without its answer
                unreadable_.fetch_add(1);
            }
        }
    }

    // On the calling thread, in name order; false = the callback asked to stop. A subtree emitted
    // whole was published whole, so no worker touches it again and its listing is freed. `rel` is
    // the directory's path, and the one buffer every path of the walk is built in.
    bool emit(Node& node, std::string& rel, WalkStats& stats) {
        if (!await_ready(node)) {
            return false;
        }
        const auto dir = rel.size();
        for (auto& item : node.items) {
            rel.resize(dir);
            if (dir != 0) {
                rel += '/';
            }
            rel += node.name(item);
            if (item.dir) {
                if (!emit(*item.dir, rel, stats)) {
                    return false;
                }
                release(item.dir->items.size());
                item.dir.reset();
                continue;
            }
            if (stopping()) {
                return false;
            }
            ++stats.files;
            if (!on_file_(WalkEntry{.root = opt_.root,
                                    .rel = rel,
                                    .mtime_ns = item.mtime_ns,
                                    .prepared = std::move(item.prepared)})) {
                return false;
            }
        }
        rel.resize(dir);
        return true;
    }

    void halt() noexcept {
        stop_.store(true);
        {
            const std::scoped_lock lock(idle_m_);
            idle_.notify_all();
        }
        if (crew_) {
            crew_->close(); // a helper still listing finishes its directory, then returns
        }
    }

    const WalkOptions& opt_;
    const std::function<bool(const WalkEntry&)>& on_file_;
    std::string root_path_;
    UniqueFd root_fd_;
    std::vector<std::string> skip_;       // below the root, relative to it
    std::vector<std::string> skip_files_; // lol_state_files(): never listed
    std::vector<std::string> links_;      // to directories: followed (follow_links_in)
    std::vector<Scope> ancestors_;        // by kind, of one kind the outermost first
    Node root_;
    std::vector<std::unique_ptr<Lane>> lanes_;
    std::atomic<std::size_t> pending_{0}; // tasks queued or being done
    std::atomic<std::size_t> queued_{0};  // tasks in a lane
    std::atomic<bool> stop_{false};
    std::atomic<std::size_t> unreadable_{0};
    std::atomic<std::size_t> held_{0};       // entries listed and not yet emitted
    std::atomic<std::size_t> peak_ahead_{0}; // the most held_ reached
    std::mutex said_m_;
    FirstFew pruned_;
    FirstFew ignored_;
    std::atomic<bool> rg_differs_{false};
    std::atomic<bool> nested_{false};
    std::atomic<std::size_t> asleep_{0};
    std::mutex idle_m_;
    std::condition_variable idle_;
    // A stop from the caller (the tool call was cancelled) wakes every waiting worker.
    std::optional<std::stop_callback<std::function<void()>>> on_stop_;
    std::optional<Crew> crew_; // last: closed before anything its helpers touch is destroyed
};

} // namespace

// The same walk as segment_match, a segment for a character and `**` for the star: at worst the
// pattern's length times the path's, and nothing allocated.
bool wildmatch(std::string_view pattern, std::string_view path) {
    Segments p{.text = pattern};
    Segments s{.text = path};
    std::optional<Segments> star; // after the last `**/`
    Segments mark{};              // where it has taken up to
    while (s.more) {
        const auto end = p.more ? pattern_segment(p.text) : 0;
        const auto want = p.text.substr(0, end);
        if (p.more && want.size() > 1 && want.find_first_not_of('*') == std::string_view::npos) {
            star = p.after(end);
            if (!star->more) {
                return true; // everything below
            }
            p = *star;
            mark = s;
            continue;
        }
        const auto slash = std::min(s.text.find('/'), s.text.size());
        if (p.more && segment_match(want, s.text.substr(0, slash))) {
            p = p.after(end);
            s = s.after(slash);
            continue;
        }
        if (!star) {
            return false;
        }
        p = *star;
        mark = mark.after(std::min(mark.text.find('/'), mark.text.size()));
        s = mark;
    }
    return !p.more;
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
std::size_t
count_alternatives(std::string_view pattern, bool lone, std::size_t cap, int nesting = 0) {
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
        if (!commas.empty() || lone) {
            std::size_t sum = 0;
            std::size_t start = i + 1;
            commas.push_back(close);
            for (const auto end : commas) {
                sum =
                    std::min(cap,
                             sum + count_alternatives(
                                       pattern.substr(start, end - start), lone, cap, nesting + 1));
                start = end + 1;
            }
            total = saturating_mul(total, sum, cap);
        }
        i = close;
    }
    return total;
}

// Appends the alternatives of `pattern` to `out`; false once `out` would pass `limit`.
bool expand_into(std::string_view pattern,
                 bool lone,
                 std::vector<std::string>& out,
                 std::size_t limit) {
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
            if (depth != 0 || (commas.empty() && !lone)) {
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
                if (!expand_into(alt, lone, out, limit)) {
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

// `lone`: braces around a single alternative go too.
std::expected<std::vector<std::string>, std::string> expand(std::string_view pattern, bool lone) {
    std::vector<std::string> out;
    // Counted first: thousands of groups must be refused before any copy of the pattern is made.
    if (count_alternatives(pattern, lone, kMaxBraceAlternatives + 1) > kMaxBraceAlternatives ||
        !expand_into(pattern, lone, out, kMaxBraceAlternatives)) {
        return std::unexpected(std::format(
            "pattern `{}` expands to more than {} brace alternatives; split it or use a broader "
            "glob",
            pattern,
            kMaxBraceAlternatives));
    }
    return out;
}

} // namespace

std::expected<std::vector<std::string>, std::string> expand_braces(std::string_view pattern) {
    return expand(pattern, false);
}

std::expected<std::vector<std::string>, std::string> expand_glob(std::string_view pattern) {
    return expand(pattern, true);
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

namespace {

// Where the spaces git drops from the end of a line start: one after a backslash is a character of
// the name, and a backslash after another one is not that one.
std::size_t trailing_spaces(std::string_view line) {
    std::size_t end = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '\\') {
            ++i;
        } else if (line[i] == ' ') {
            continue;
        }
        end = std::min(i + 1, line.size());
    }
    return end;
}

} // namespace

IgnoreRules IgnoreRules::parse(std::string_view text) {
    IgnoreRules out;
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3); // a BOM an editor saved: git skips it too
    }
    while (!text.empty()) {
        const auto nl = text.find('\n');
        auto line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        line = line.substr(0, trailing_spaces(line));
        if (line.empty() || line.front() == '#') {
            continue;
        }
        out.rg_differs_ =
            out.rg_differs_ || line == "!" || line.contains("[:") || line.contains('{');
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
        // The part before the first wildcard is compared as it is, and most lines (a name, `*.ext`)
        // never get to wildmatch. It gets the rest with the character before it: `**` stands for
        // directories only after a '/', and `foo**/bar` is `foo*/bar` (git before 2.52 left that
        // character out, and took it for any depth).
        const auto meta = std::min(line.find_first_of(kIgnoreMeta), line.size());
        r.fixed = std::string(line.substr(0, meta));
        const auto rest = line.substr(meta == 0 ? 0 : meta - 1);
        line.remove_prefix(meta);
        const auto tail = line.substr(std::min(line.find_first_not_of('*'), line.size()));
        if (line.empty()) {
            r.shape = Shape::literal;
        } else if (!r.anchored && tail.find_first_of(kIgnoreMeta) == std::string_view::npos &&
                   (tail.empty() || r.fixed.empty())) {
            r.shape = tail.empty() ? Shape::prefix : Shape::suffix;
            r.fixed += tail;
        } else {
            r.pattern = std::string(rest);
        }
        out.rules_.push_back(std::move(r));
    }
    return out;
}

bool IgnoreRules::hit(const Rule& rule, std::string_view rel, std::string_view name) {
    auto subject = rule.anchored ? rel : name;
    switch (rule.shape) {
    case Shape::literal:
        return subject == rule.fixed;
    case Shape::suffix:
        return subject.ends_with(rule.fixed);
    case Shape::prefix:
        return subject.starts_with(rule.fixed);
    case Shape::general:
        break;
    }
    if (!subject.starts_with(rule.fixed)) {
        return false;
    }
    subject.remove_prefix(rule.fixed.empty() ? 0 : rule.fixed.size() - 1);
    return wildmatch(rule.pattern, subject);
}

std::optional<bool> IgnoreRules::match(std::string_view rel, bool is_dir) const {
    const auto name = basename(rel);
    for (const auto& rule : std::views::reverse(rules_)) {
        if (rule.dir_only && !is_dir) {
            continue;
        }
        if (hit(rule, rel, name)) {
            return !rule.negate;
        }
    }
    return std::nullopt;
}

namespace {

constexpr std::array<std::string_view, 10> kPruned{"node_modules",
                                                   ".venv",
                                                   ".next",
                                                   "__pycache__",
                                                   ".ssh",
                                                   ".aws",
                                                   ".gnupg",
                                                   ".kube",
                                                   ".docker",
                                                   ".git"};
constexpr std::array<std::string_view, 6> kPrunable{
    "build", "target", "dist", "coverage", "vendor", "third_party"};

} // namespace

std::span<const std::string_view> pruned_names() noexcept {
    return kPruned;
}

bool pruned_name(std::string_view name) noexcept {
    return std::ranges::find(kPruned, name) != kPruned.end();
}

std::span<const std::string_view> prunable_names() noexcept {
    return kPrunable;
}

bool prunable_name(std::string_view name) noexcept {
    return std::ranges::find(kPrunable, name) != kPrunable.end();
}

bool prunable_file(std::string_view name) noexcept {
    return name.ends_with(".min.js");
}

PrefixGate::PrefixGate(std::vector<std::string> prefixes) : prefixes_(std::move(prefixes)) {
}

bool PrefixGate::everything() const noexcept {
    return std::ranges::any_of(prefixes_, &std::string::empty);
}

Enter PrefixGate::operator()(std::string_view rel_dir) const {
    auto verdict = Enter::no;
    for (const auto& p : prefixes_) {
        const std::string_view prefix(p);
        if (prefix.empty() || (rel_dir.size() > prefix.size() && rel_dir.starts_with(prefix) &&
                               rel_dir[prefix.size()] == '/')) {
            verdict = verdict == Enter::named ? Enter::named : Enter::yes; // below a prefix
        } else if (prefix == rel_dir ||
                   (prefix.size() > rel_dir.size() && prefix.starts_with(rel_dir) &&
                    prefix[rel_dir.size()] == '/')) {
            return Enter::named; // the prefix itself or a directory on the way to it
        }
    }
    return verdict;
}

std::filesystem::path git_dir(const std::filesystem::path& tree) {
    std::error_code ec;
    auto dot_git = tree / ".git";
    if (std::filesystem::is_directory(dot_git, ec)) {
        return dot_git;
    }
    const auto line = first_line_of(dot_git);
    constexpr std::string_view kMark = "gitdir: ";
    return line.starts_with(kMark) ? tree / line.substr(kMark.size()) : std::filesystem::path();
}

std::span<const char* const> ignore_files() noexcept {
    return kIgnoreFiles;
}

std::filesystem::path enclosing_repo(const std::filesystem::path& dir) {
    std::error_code ec;
    for (auto d = dir;; d = d.parent_path()) {
        if (std::filesystem::exists(d / ".git", ec)) {
            return d;
        }
        if (d.empty() || d == d.root_path()) {
            return {};
        }
    }
}

Rules rules_for(const std::filesystem::path& root, const std::filesystem::path& ignore_base) {
    std::error_code ec;
    if (std::filesystem::exists(root / ".git", ec)) {
        return Rules::all; // a checkout's own top: what it hides from itself stays hidden
    }
    const WalkOptions options{.root = root, .ignore_base = ignore_base};
    const std::function<bool(const WalkEntry&)> none = [](const WalkEntry&) { return false; };
    return Walker(options, none).rules();
}

bool root_ignored(const WalkOptions& options) {
    const std::function<bool(const WalkEntry&)> none = [](const WalkEntry&) { return false; };
    return Walker(options, none).ignores_root();
}

WalkStats walk(const WalkOptions& options, const std::function<bool(const WalkEntry&)>& on_file) {
    return Walker(options, on_file).run();
}

void FirstFew::add(std::string_view name) {
    ++count;
    if (names.size() < kNamed || name < names.back()) {
        names.emplace(std::ranges::upper_bound(names, name), name);
        names.resize(std::min(names.size(), kNamed));
    }
}

void FirstFew::add(const FirstFew& more) {
    const auto unnamed = more.count - more.names.size();
    for (const auto& name : more.names) {
        add(name);
    }
    count += unnamed;
}

std::string FirstFew::list() const {
    std::string out;
    for (const auto& name : names) {
        out += out.empty() ? "" : ", ";
        out += name;
    }
    return count > names.size() ? std::format("{} and {} more", out, count - names.size()) : out;
}

namespace {

bool newer(std::int64_t a_ns, std::string_view a, std::int64_t b_ns, std::string_view b) noexcept {
    return a_ns != b_ns ? a_ns > b_ns : a < b;
}

constexpr auto kNewestFirst = [](const NewestFiles::File& a, const NewestFiles::File& b) {
    return newer(a.mtime_ns, a.path, b.mtime_ns, b.path);
};

} // namespace

void NewestFiles::add(std::string_view path, std::int64_t mtime_ns) {
    ++seen_;
    if (heap_.size() >= most_) {
        if (!newer(mtime_ns, path, heap_.front().mtime_ns, heap_.front().path)) {
            return;
        }
        std::ranges::pop_heap(heap_, kNewestFirst);
        heap_.pop_back();
    }
    heap_.push_back(File{.path = std::string(path), .mtime_ns = mtime_ns});
    std::ranges::push_heap(heap_, kNewestFirst);
}

std::vector<NewestFiles::File> NewestFiles::take() {
    std::ranges::sort_heap(heap_, kNewestFirst);
    return std::move(heap_);
}

std::string pruned_note(const FirstFew& pruned) {
    if (pruned.count == 0) {
        return {};
    }
    return std::format("{} dirs pruned: {} (untracked build output or vendored code; name one as "
                       "the path to search it)",
                       pruned.count,
                       pruned.list());
}

std::vector<std::filesystem::path> lol_state_dirs() {
    auto home = config::lol_home(config::process_env());
    if (!home) {
        return {};
    }
    std::vector<std::filesystem::path> out{home->lexically_normal()};
    std::error_code ec;
    if (auto real = std::filesystem::weakly_canonical(*home, ec); !ec && real != out.front()) {
        out.push_back(std::move(real));
    }
    return out;
}

std::vector<std::filesystem::path> lol_state_files() {
    const auto home = config::lol_home(config::process_env());
    if (!home) {
        return {};
    }
    const auto config = *home / "config.toml";
    std::error_code ec;
    if (!std::filesystem::is_symlink(config, ec)) {
        return {}; // a plain file (and its .bak) is inside the state dir already
    }
    auto target = std::filesystem::weakly_canonical(config, ec);
    if (ec) {
        return {};
    }
    auto backup = std::filesystem::path(target.string() + ".bak"); // config::save's name for it
    return {std::move(target), std::move(backup)};
}

bool within(const std::filesystem::path& path, const std::filesystem::path& dir) {
    if (dir.empty()) {
        return false;
    }
    const auto rel = path.lexically_normal().lexically_relative(dir);
    return !rel.empty() && *rel.begin() != "..";
}

bool in_lol_state(const std::filesystem::path& path) {
    const auto dirs = lol_state_dirs();
    if (dirs.empty()) {
        return false;
    }
    std::error_code ec;
    const auto real = std::filesystem::weakly_canonical(path, ec);
    if (std::ranges::any_of(dirs, [&](const std::filesystem::path& dir) {
            return within(path, dir) || (!ec && within(real, dir));
        })) {
        return true;
    }
    return std::ranges::any_of(lol_state_files(), [&](const std::filesystem::path& file) {
        return path.lexically_normal() == file || (!ec && real == file);
    });
}

std::string lol_state_refused(std::string_view shown) {
    return std::format(
        "{} is lol's own state (provider keys, sessions, logs): tools do not read it "
        "into the conversation. `lol init` changes providers and keys",
        shown);
}

namespace {

bool control(unsigned char c) {
    return c < 0x20U || c == 0x7FU;
}

} // namespace

std::string quoted_name(std::string_view name) {
    bool plain = !name.starts_with('"');
    for (std::size_t i = 0; plain && i < name.size();) {
        const auto n = simd::character_at(name.substr(i)).size;
        plain = n != 0 && !control(static_cast<unsigned char>(name[i]));
        i += std::max<std::size_t>(n, 1);
    }
    if (plain) {
        return std::string(name);
    }
    std::string out = "\"";
    for (std::size_t i = 0; i < name.size();) {
        const auto c = static_cast<unsigned char>(name[i]);
        const auto n = simd::character_at(name.substr(i)).size;
        if (n > 1) {
            out += name.substr(i, n);
            i += n;
            continue;
        }
        switch (c) {
        case '\n':
            out += "\\n";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        default:
            if (n == 0 || control(c)) {
                out += std::format("\\x{:02x}", c);
            } else {
                out += static_cast<char>(c);
            }
        }
        ++i;
    }
    out += '"';
    return out;
}

std::string quoted_note(std::string_view example) {
    auto inner = example.substr(1, example.size() - 2);
    return std::format("[a quoted name holds bytes that are not text, written as C escapes: bash "
                       "reads it as $'{}']",
                       inner);
}

std::string display_path(const std::filesystem::path& abs, const std::filesystem::path& cwd) {
    const auto path = abs.lexically_normal();
    const auto dir = cwd.lexically_normal();
    return within(path, dir) ? path.lexically_relative(dir).generic_string() : path.string();
}

} // namespace lol::tools::search
