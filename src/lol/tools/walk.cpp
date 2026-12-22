#include "lol/tools/walk.hpp"

#include "lol/config/config.hpp"
#include "lol/config/env.hpp"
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
#include <deque>
#include <format>
#include <iterator>
#include <mutex>
#include <optional>
#include <ranges>
#include <stop_token>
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

// A pattern of literals, `*` and `?` only: `*` never crosses '/', so pattern and path have the
// same segments, each matched alone by the classic one-star backtrack, with no memo to allocate.
// That is every common .gitignore line; `**`, classes and escapes take wm().
bool simple_pattern(std::string_view p) noexcept {
    return p.find("**") == std::string_view::npos &&
           p.find_first_of("[\\") == std::string_view::npos;
}

bool segment_match(std::string_view p, std::string_view s) noexcept {
    std::size_t pi = 0;
    std::size_t si = 0;
    std::size_t star = std::string_view::npos;
    std::size_t mark = 0;
    while (si < s.size()) {
        // The star first: a literal `*` in the name must not use it up as an equal character.
        if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = si;
        } else if (pi < p.size() && (p[pi] == '?' || p[pi] == s[si])) {
            ++pi;
            ++si;
        } else if (star != std::string_view::npos) {
            pi = star + 1;
            si = ++mark;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') {
        ++pi;
    }
    return pi == p.size();
}

bool simple_match(std::string_view p, std::string_view s) noexcept {
    for (;;) {
        const auto ps = p.find('/');
        const auto ss = s.find('/');
        if (!segment_match(p.substr(0, ps), s.substr(0, ss))) {
            return false;
        }
        if (ps == std::string_view::npos || ss == std::string_view::npos) {
            return ps == ss;
        }
        p.remove_prefix(ps + 1);
        s.remove_prefix(ss + 1);
    }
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

// Where a work tree's info/exclude lives: its `.git` directory, or for a linked worktree (a
// `.git` file, `gitdir: …`) the main repository's, which its `commondir` names. Empty when
// `.git` is neither. Two small reads, no git process.
std::filesystem::path git_common_dir(const std::filesystem::path& tree) {
    std::error_code ec;
    const auto dot_git = tree / ".git";
    if (std::filesystem::is_directory(dot_git, ec)) {
        return dot_git;
    }
    const auto first_line = [](const std::filesystem::path& file) {
        auto text = read_file_upto(file, 4096);
        std::string line = text && *text ? std::move(**text) : std::string();
        line.erase(std::min(line.find('\n'), line.size()));
        if (line.ends_with('\r')) {
            line.pop_back();
        }
        return line;
    };
    auto gitdir = first_line(dot_git);
    if (!gitdir.starts_with("gitdir: ")) {
        return {};
    }
    const std::filesystem::path own = tree / gitdir.substr(8); // an absolute path replaces tree
    const auto common = first_line(own / "commondir");
    return common.empty() ? own : (own / common).lexically_normal();
}

struct Scope {
    IgnoreRules rules;
    std::string lead;      // prepended to the walk-relative path (scopes above the walk root)
    std::size_t strip = 0; // walk-relative prefix length removed (scopes inside the walk)
};

// The scopes in force in one directory, innermost first, shared with every directory below it.
struct ScopeChain {
    Scope scope;
    std::shared_ptr<const ScopeChain> outer;
};

using Scopes = std::shared_ptr<const ScopeChain>;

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

struct DirCloser {
    void operator()(DIR* d) const noexcept { ::closedir(d); }
};

// One directory's listing, in name order: the files kept and the directories walked. Written by
// one worker, then published through `ready`; read by the emitting thread only after that.
struct Node {
    struct Item {
        std::string name;
        std::unique_ptr<Node> dir; // null: a file
        std::int64_t mtime_ns = 0;
    };

    std::vector<Item> items;
    std::atomic<bool> ready{false}; // set once, after items: the emitter reads them only then
    // Its task is in a lane: a worker may write it from now on. Set and read by its parent's
    // lister only, so a parent that fails mid-listing knows which children nobody will list.
    bool queued = false;
};

// A directory's path below `dir` ("/" alone is the root, not a separator to double).
std::string child_path(std::string_view dir, std::string_view name) {
    std::string out(dir);
    if (!out.ends_with('/')) {
        out += '/';
    }
    out += name;
    return out;
}

// One spelling for a path that is compared as a string: lexically normal, no trailing slash
// ("/repo/" and "/repo//tmp/lol" are "/repo" and "/repo/tmp/lol").
std::string normal_path(const std::filesystem::path& p) {
    auto out = p.lexically_normal().string();
    while (out.size() > 1 && out.ends_with('/')) {
        out.pop_back();
    }
    return out;
}

struct Task {
    Node* node = nullptr;
    std::string abs;
    std::string rel;
    Scopes scopes;
};

class Walker {
public:
    Walker(const WalkOptions& options, const std::function<bool(const WalkEntry&)>& on_file)
        : opt_(options), on_file_(on_file) {
        for (const auto& s : opt_.skip) {
            skip_.push_back(normal_path(s));
        }
        for (const auto& s : lol_state_dirs()) {
            skip_.push_back(normal_path(s));
        }
        for (const auto& f : lol_state_files()) {
            skip_files_.push_back(normal_path(f));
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

    WalkStats run() {
        Scopes scopes;
        if (opt_.gitignore) {
            load_ancestors();
            if (opt_.root_may_be_ignored && root_ignored()) {
                return {};
            }
            for (auto& s : ancestors_) {
                scopes = std::make_shared<const ScopeChain>(
                    ScopeChain{.scope = std::move(s), .outer = std::move(scopes)});
            }
            ancestors_.clear();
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
        push(0,
             Task{.node = &root_,
                  .abs = normal_path(opt_.root),
                  .rel = {},
                  .scopes = std::move(scopes)});
        on_stop_.emplace(opt_.stop, std::function<void()>([this] {
                             stop_.store(true);
                             wake();
                         }));
        crew_.emplace(opt_.pool, helpers, [this](std::size_t i) { work(i); });
        WalkStats stats;
        (void)emit(root_, opt_.root, "", stats);
        halt();
        stats.peak_ahead = peak_ahead_.load();
        stats.unreadable_dirs = unreadable_.load();
        stats.pruned = std::move(pruned_);
        std::ranges::sort(stats.pruned);
        return stats;
    }

private:
    struct Lane {
        std::mutex m;
        std::deque<Task> tasks;
    };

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
        if (const auto common = git_common_dir(repo); !common.empty()) {
            auto ex = load_rules(common / "info" / "exclude");
            if (!ex.empty()) {
                ancestors_.push_back(Scope{.rules = std::move(ex), .lead = lead_of(repo)});
            }
        }
        for (const auto& dir : std::views::reverse(chain)) {
            auto rules = load_rules(dir / ".gitignore");
            if (!rules.empty()) {
                ancestors_.push_back(Scope{.rules = std::move(rules), .lead = lead_of(dir)});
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

    void push(std::size_t lane, Task task) {
        pending_.fetch_add(1);
        {
            const std::scoped_lock lock(lanes_[lane]->m);
            lanes_[lane]->tasks.push_back(std::move(task));
        }
        queued_.fetch_add(1);
        wake(); // all: the emitter waits on the same signal, and must not take a helper's wake-up
    }

    // Own lane from the back (depth first, warm caches), else steal the oldest from another. The
    // emitter (lane 0) takes the newest everywhere: it lists only while it waits, and the newest
    // task is the one it needs next; the oldest would list the far end of the tree ahead of it,
    // past the bound the helpers keep.
    std::optional<Task> take(std::size_t self) {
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

    // Lists one queued directory; false when none was queued.
    bool step(std::size_t self) {
        auto task = take(self);
        if (!task) {
            return false;
        }
        list(self, *task);
        if (pending_.fetch_sub(1) == 1) {
            wake();
        }
        return true;
    }

    void wake() {
        const std::scoped_lock lock(idle_m_);
        idle_.notify_all();
    }

    // A helper's loop: list until every directory is done or the walk stops.
    // A helper lists ahead of the emitter only while at most `ahead` entries wait to be
    // emitted: a slow callback (a big file scanned) must not let the helpers hold the whole tree.
    void work(std::size_t self) {
        while (!stopping()) {
            if (!too_far_ahead() && step(self)) {
                continue;
            }
            std::unique_lock lock(idle_m_);
            bool counted = false;
            idle_.wait(lock, [&] {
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
        while (!node.ready.load(std::memory_order_acquire)) {
            if (stopping()) {
                return false;
            }
            if (step(0)) {
                continue;
            }
            std::unique_lock lock(idle_m_);
            idle_.wait(lock, [&] {
                return node.ready.load(std::memory_order_acquire) || queued_.load() > 0 ||
                       stopping();
            });
        }
        return true;
    }

    [[nodiscard]] bool skipped(std::string_view abs) const {
        return std::ranges::find(skip_, abs) != skip_.end();
    }

    [[nodiscard]] bool tracked(const std::vector<std::string> Tracked::* which,
                               std::string_view rel) const {
        return opt_.tracked && std::ranges::binary_search((*opt_.tracked).*which, rel);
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
                    item.dir->ready.store(true, std::memory_order_release);
                }
            }
            unreadable_.fetch_add(1);
        }
        node.ready.store(true, std::memory_order_release);
        wake();
    }

    void list_into(std::size_t self, Task& task) {
        const int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | (task.rel.empty() ? 0 : O_NOFOLLOW);
        const UniqueFd dfd(::open(task.abs.c_str(), flags));
        if (!dfd) {
            unreadable_.fetch_add(1);
            return;
        }
        auto scopes = std::move(task.scopes);
        if (opt_.gitignore) {
            auto rules = rules_from(UniqueFd(::openat(dfd.get(), ".gitignore", kIgnoreOpen)));
            if (!rules.empty()) {
                scopes = std::make_shared<const ScopeChain>(
                    ScopeChain{.scope = Scope{.rules = std::move(rules),
                                              .lead = {},
                                              .strip = task.rel.empty() ? 0 : task.rel.size() + 1},
                               .outer = std::move(scopes)});
            }
        }
        const int listing = ::dup(dfd.get());
        const std::unique_ptr<DIR, DirCloser> dir(listing < 0 ? nullptr : ::fdopendir(listing));
        if (!dir) {
            if (listing >= 0) {
                ::close(listing);
            }
            unreadable_.fetch_add(1);
            return;
        }
        auto& items = task.node->items;
        std::vector<std::string> pruned;
        std::string lead_buf; // ignored_in's scratch
        // One buffer for every child's path: the directory's own, then each name in turn.
        std::string rel = task.rel;
        if (!rel.empty()) {
            rel += '/';
        }
        const auto rel_base = rel.size();
        std::string abs = child_path(task.abs, "");
        const auto abs_base = abs.size();
        // NOLINTNEXTLINE(concurrency-mt-unsafe): one DIR stream per thread, which readdir allows
        while (const auto* ent = ::readdir(dir.get())) {
            const std::string_view name(static_cast<const char*>(ent->d_name));
            if (name == "." || name == ".." || name == ".git") {
                continue;
            }
            auto type = ent->d_type;
            if (type == DT_UNKNOWN) {
                struct stat st{};
                if (::fstatat(dfd.get(), ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
                    continue;
                }
                type = S_ISDIR(st.st_mode) ? DT_DIR : (S_ISREG(st.st_mode) ? DT_REG : DT_LNK);
            }
            if (type != DT_DIR && type != DT_REG) {
                continue; // symlinks are never followed: loops and escapes out of the tree
            }
            rel.resize(rel_base);
            rel += name;
            if (type == DT_DIR) {
                const auto gate = opt_.enter ? opt_.enter(rel) : Enter::yes;
                if (gate == Enter::no) {
                    continue;
                }
                abs.resize(abs_base);
                abs += name;
                if (skipped(abs) || (opt_.gitignore && ignored_in(scopes, rel, true, lead_buf))) {
                    continue;
                }
                if (gate != Enter::named) {
                    if (pruned_name(name)) {
                        continue;
                    }
                    if (prunable_name(name) && !tracked(&Tracked::dirs, rel)) {
                        pruned.push_back(rel);
                        continue;
                    }
                }
                items.push_back(Node::Item{
                    .name = std::string(name), .dir = std::make_unique<Node>(), .mtime_ns = 0});
                continue;
            }
            if ((opt_.gitignore && ignored_in(scopes, rel, false, lead_buf)) ||
                (prunable_file(name) && !tracked(&Tracked::files, rel)) ||
                (opt_.keep && !opt_.keep(rel))) {
                continue;
            }
            if (!skip_files_.empty()) {
                abs.resize(abs_base);
                abs += name;
                if (std::ranges::find(skip_files_, abs) != skip_files_.end()) {
                    continue;
                }
            }
            std::int64_t mtime = 0;
            if (opt_.mtime) {
                struct stat st{};
                if (::fstatat(dfd.get(), ent->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
                    mtime = (static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1'000'000'000) +
                            st.st_mtim.tv_nsec;
                }
            }
            items.push_back(
                Node::Item{.name = std::string(name), .dir = nullptr, .mtime_ns = mtime});
        }
        std::ranges::sort(items, {}, &Node::Item::name);
        const auto held = held_.fetch_add(items.size()) + items.size();
        for (auto peak = peak_ahead_.load(); held > peak;) {
            if (peak_ahead_.compare_exchange_weak(peak, held)) {
                break;
            }
        }
        // What can fail (the pruned list, building each task) is done before any child is
        // published: a worker may hold a queued child from then on.
        if (!pruned.empty()) {
            const std::scoped_lock lock(pruned_m_);
            std::ranges::move(pruned, std::back_inserter(pruned_));
        }
        // Last pushed is taken first by this worker: queue in reverse, so the first subdirectory
        // (the one the emitting thread waits for next) is listed first.
        for (auto& item : std::views::reverse(items)) {
            if (item.dir) {
                push(self,
                     Task{.node = item.dir.get(),
                          .abs = child_path(task.abs, item.name),
                          .rel = task.rel.empty() ? item.name : task.rel + "/" + item.name,
                          .scopes = scopes});
                item.dir->queued = true;
            }
        }
    }

    // On the calling thread, in name order; false = the callback asked to stop. A subtree emitted
    // whole was published whole, so no worker touches it again and its listing is freed.
    bool
    emit(Node& node, const std::filesystem::path& abs, const std::string& rel, WalkStats& stats) {
        if (!await_ready(node)) {
            return false;
        }
        for (auto& item : node.items) {
            auto child_rel = rel.empty() ? item.name : rel + "/" + item.name;
            auto child_abs = abs / item.name;
            if (item.dir) {
                if (!emit(*item.dir, child_abs, child_rel, stats)) {
                    return false;
                }
                release(item.dir->items.size());
                std::vector<Node::Item>().swap(item.dir->items);
                continue;
            }
            if (stopping()) {
                return false;
            }
            ++stats.files;
            if (!on_file_(WalkEntry{.path = std::move(child_abs),
                                    .rel = std::move(child_rel),
                                    .mtime_ns = item.mtime_ns})) {
                return false;
            }
        }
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
    std::vector<std::string> skip_;
    std::vector<std::string> skip_files_; // lol_state_files(): never listed
    std::vector<Scope> ancestors_;
    Node root_;
    std::vector<std::unique_ptr<Lane>> lanes_;
    std::atomic<std::size_t> pending_{0}; // tasks queued or being listed
    std::atomic<std::size_t> queued_{0};  // tasks in a lane
    std::atomic<bool> stop_{false};
    std::atomic<std::size_t> unreadable_{0};
    std::atomic<std::size_t> held_{0};       // entries listed and not yet emitted
    std::atomic<std::size_t> peak_ahead_{0}; // the most held_ reached
    std::mutex pruned_m_;
    std::vector<std::string> pruned_;
    std::mutex idle_m_;
    std::condition_variable idle_;
    // A stop from the caller (the tool call was cancelled) wakes every waiting worker.
    std::optional<std::stop_callback<std::function<void()>>> on_stop_;
    std::optional<Crew> crew_; // last: closed before anything its helpers touch is destroyed
};

} // namespace

bool wildmatch(std::string_view pattern, std::string_view path) {
    if (simple_pattern(pattern)) {
        return simple_match(pattern, path);
    }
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
        // Precompiled shapes: most lines are a name, `*.ext` or `name*`, matched without
        // wildmatch.
        const auto meta = line.find_first_of(kGlobMeta);
        if (meta == std::string_view::npos) {
            r.shape = Shape::literal;
            r.fixed = r.pattern;
        } else if (!r.anchored && line.size() > 1) {
            const auto rest = line.substr(1);
            const auto head = line.substr(0, line.size() - 1);
            if (line.front() == '*' && rest.find_first_of(kGlobMeta) == std::string_view::npos) {
                r.shape = Shape::suffix;
                r.fixed = std::string(rest);
            } else if (line.back() == '*' &&
                       head.find_first_of(kGlobMeta) == std::string_view::npos) {
                r.shape = Shape::prefix;
                r.fixed = std::string(head);
            }
        }
        out.rules_.push_back(std::move(r));
    }
    return out;
}

bool IgnoreRules::hit(const Rule& rule, std::string_view rel) {
    const auto subject = rule.anchored ? rel : basename(rel);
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
    return wildmatch(rule.pattern, subject);
}

std::optional<bool> IgnoreRules::match(std::string_view rel, bool is_dir) const {
    for (const auto& rule : std::views::reverse(rules_)) {
        if (rule.dir_only && !is_dir) {
            continue;
        }
        if (hit(rule, rel)) {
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

bool root_ignored(const WalkOptions& options) {
    const std::function<bool(const WalkEntry&)> none = [](const WalkEntry&) { return false; };
    return Walker(options, none).ignores_root();
}

WalkStats walk(const WalkOptions& options, const std::function<bool(const WalkEntry&)>& on_file) {
    return Walker(options, on_file).run();
}

std::string pruned_note(const std::vector<std::string>& pruned) {
    if (pruned.empty()) {
        return {};
    }
    constexpr std::size_t kNamed = 5;
    std::string names;
    for (std::size_t i = 0; i < pruned.size() && i < kNamed; ++i) {
        names += i == 0 ? "" : ", ";
        names += pruned[i];
    }
    if (pruned.size() > kNamed) {
        names += ", …";
    }
    return std::format("{} dirs pruned: {} (untracked build output or vendored code; name one as "
                       "the path to search it)",
                       pruned.size(),
                       names);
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

// The length of the valid UTF-8 character at s[i] (RFC 3629: no overlong form, no surrogate,
// nothing past U+10FFFF), 0 when the byte starts none.
std::size_t char_length(std::string_view s, std::size_t i) {
    const auto at = [&](std::size_t k) { return static_cast<unsigned char>(s[i + k]); };
    const auto b0 = at(0);
    if (b0 < 0x80U) {
        return 1;
    }
    std::size_t n = 0;
    unsigned char lo = 0x80U;
    unsigned char hi = 0xBFU;
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
        n = 2;
    } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
        n = 3;
        lo = b0 == 0xE0U ? 0xA0U : 0x80U;
        hi = b0 == 0xEDU ? 0x9FU : 0xBFU;
    } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
        n = 4;
        lo = b0 == 0xF0U ? 0x90U : 0x80U;
        hi = b0 == 0xF4U ? 0x8FU : 0xBFU;
    } else {
        return 0;
    }
    if (i + n > s.size() || at(1) < lo || at(1) > hi) {
        return 0;
    }
    for (std::size_t k = 2; k < n; ++k) {
        if (at(k) < 0x80U || at(k) > 0xBFU) {
            return 0;
        }
    }
    return n;
}

bool control(unsigned char c) {
    return c < 0x20U || c == 0x7FU;
}

} // namespace

std::string quoted_name(std::string_view name) {
    bool plain = !name.starts_with('"');
    for (std::size_t i = 0; plain && i < name.size();) {
        const auto n = char_length(name, i);
        plain = n != 0 && !control(static_cast<unsigned char>(name[i]));
        i += std::max<std::size_t>(n, 1);
    }
    if (plain) {
        return std::string(name);
    }
    std::string out = "\"";
    for (std::size_t i = 0; i < name.size();) {
        const auto c = static_cast<unsigned char>(name[i]);
        const auto n = char_length(name, i);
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
    const auto rel = abs.lexically_normal().lexically_relative(cwd.lexically_normal());
    auto s = rel.generic_string();
    if (s.empty() || s.starts_with("..")) {
        return abs.lexically_normal().string();
    }
    return s;
}

} // namespace lol::tools::search
