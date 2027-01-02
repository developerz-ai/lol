#include "lol/agent/ownership.hpp"

#include "lol/agent/glob.hpp"

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace lol::agent {

namespace {

// `outer` is `inner` or one of its parent directories ("" = the root).
bool under(std::string_view outer, std::string_view inner) {
    return outer.empty() || inner == outer ||
           (inner.starts_with(outer) && inner.size() > outer.size() && inner[outer.size()] == '/');
}

std::string normalize_claim(std::string_view glob) {
    while (glob.starts_with("./")) {
        glob.remove_prefix(2);
    }
    std::string out;
    for (std::size_t i = 0; i < glob.size(); ++i) {
        // `a//b` and `a/./b` → `a/b`
        if (glob[i] == '/' && !out.empty() && out.back() == '/') {
            continue;
        }
        if (glob[i] == '.' && !out.empty() && out.back() == '/' &&
            (i + 1 == glob.size() || glob[i + 1] == '/')) {
            ++i;
            continue;
        }
        out += glob[i];
    }
    while (out.size() > 1 && out.back() == '/') {
        out.pop_back();
    }
    // `.` (and `./`, `/`): the whole tree, as a glob.
    if (out.empty() || out == "." || out == "/") {
        return "**";
    }
    return out;
}

// How claims and paths are compared: the `[` and `{` of a name are bytes that no wildcard is
// spelled with, so that the path `app/[slug]/page.tsx` is no glob, and no class matches it.
constexpr std::string_view kSpelled = "[{";
constexpr std::string_view kNamed = "\x01\x02";

std::string translated(std::string_view text, std::string_view from, std::string_view to) {
    std::string out(text);
    for (auto& c : out) {
        if (const auto at = from.find(c); at != std::string_view::npos) {
            c = to[at];
        }
    }
    return out;
}

std::string as_name(std::string_view path) {
    return translated(path, kSpelled, kNamed);
}

std::string as_written(std::string_view text) {
    return translated(text, kNamed, kSpelled);
}

// A segment of a claim with a `[` and neither `*` nor `?` is a name, whether it is there or not:
// `[slug]`, `[...rest]`, `[id].tsx`. Of a brace group each alternative is looked at alone.
std::string brackets_named(std::string_view segment) {
    std::string out;
    while (!segment.empty()) {
        const auto end = std::min(segment.find_first_of("{,}"), segment.size() - 1) + 1;
        const auto part = segment.substr(0, end);
        out += part.find_first_of("*?") == std::string_view::npos ? translated(part, "[", kNamed)
                                                                  : std::string(part);
        segment.remove_prefix(end);
    }
    return out;
}

// The directory a brace-free glob holds with all that is below: `src/**` → `src`, `**` → "" (the
// root), a path → itself; nullopt = only some of a directory.
std::optional<std::string_view> whole_dir(std::string_view glob) {
    if (glob.ends_with("**/*")) {
        glob.remove_suffix(2);
    }
    if (glob.ends_with("**")) {
        glob.remove_suffix(2);
        if (!glob.empty() && !glob.ends_with('/')) {
            return std::nullopt; // `src/net**`
        }
        while (glob.ends_with('/')) {
            glob.remove_suffix(1);
        }
    }
    return has_wildcard(glob) ? std::nullopt : std::optional{glob};
}

// The worktree a path is in; empty = the checkout. Each is a tree of its own: `**/*.md` claimed in
// the checkout takes no README.md from the worker of a worktree.
std::string_view tree_of(std::string_view path) {
    constexpr std::string_view kWorktrees = ".claude/worktrees/";
    return path.starts_with(kWorktrees) ? path.substr(0, path.find('/', kWorktrees.size()))
                                        : std::string_view{};
}

// Can the claim `held` match something at `path`? Before any matching: most cannot.
bool reaches(const auto& held, std::string_view path) {
    return under(held.dir, path) && tree_of(held.dir) == tree_of(path);
}

// Do two claims share a path?
bool meet(const auto& held, std::string_view glob) {
    // Every path a glob matches starts with its literal directories: two globs under unrelated
    // directories never meet, and most pairs end here, without an automaton.
    const auto dir = literal_prefix(glob);
    if ((!under(held.dir, dir) && !under(dir, held.dir)) || tree_of(held.dir) != tree_of(dir)) {
        return false;
    }
    if (!has_wildcard(held.glob) && !has_wildcard(glob)) {
        return true; // two paths: one holds the other
    }
    // claim() let in only globs that expand: the answer is exact.
    return globs_overlap(held.glob, glob).value_or(true);
}

// The entries of `index` (sorted by `dir`) at `path` and at each directory above it, up to the
// root; stops at the first that `visit` takes.
template <typename Index, typename Visit>
bool any_above(const Index& index, std::string_view path, Visit&& visit) {
    const auto dir_of = [](const auto& held) { return held.dir; };
    for (auto at = path;;) {
        if (std::ranges::any_of(std::ranges::equal_range(index, at, {}, dir_of), visit)) {
            return true;
        }
        if (at.empty()) {
            return false;
        }
        const auto slash = at.rfind('/');
        at = at.substr(0, slash == std::string_view::npos ? 0 : slash);
    }
}

using ByHolder = std::map<std::string_view, std::vector<std::string_view>>;

// One holder's globs in a line: as they are, or past kRosterGlobs summed up by their first
// two directories (`src/net/ (412 paths)`), so an agent's thousands of paths stay short.
std::string globs_line(const std::vector<std::string_view>& globs) {
    std::string out;
    if (globs.size() <= kRosterGlobs) {
        for (const auto g : globs) {
            out += std::format("{}{}", out.empty() ? "" : ", ", g);
        }
        return out;
    }
    std::map<std::string, std::vector<std::string_view>, std::less<>> by_dir;
    for (const auto g : globs) {
        auto dir = literal_prefix(g);
        auto first = dir.find('/');
        auto second = first == std::string_view::npos ? first : dir.find('/', first + 1);
        by_dir[std::string(dir.substr(0, second))].emplace_back(g);
    }
    for (const auto& [dir, members] : by_dir) {
        auto item = members.size() == 1 ? std::string(members.front())
                                        : std::format("{}/ ({} paths)",
                                                      dir.empty() ? std::string_view{"."} : dir,
                                                      members.size());
        out += out.empty() ? item : ", " + item;
    }
    return out;
}

// `say(holder, globs)` for each holder in one line, at most kRosterBytes; the rest is counted.
template <typename Say>
std::string holders_line(const ByHolder& holders, Say&& say) {
    std::string out;
    std::size_t left = 0;
    for (const auto& [holder, globs] : holders) {
        const auto line = (out.empty() ? "" : "; ") + say(holder, globs);
        if (left > 0 || (!out.empty() && out.size() + line.size() > kRosterBytes)) {
            ++left;
            continue;
        }
        out += line;
    }
    if (left > 0) {
        out += std::format("; and {} more agents", left);
    }
    return as_written(out);
}

} // namespace

std::string Ownership::relative(const std::filesystem::path& path) const {
    // Through symlinked directories to the real path, so `alias/a.cpp` and `real/a.cpp` are one
    // file to every claim and check (the root itself resolved the same way).
    auto abs = path.is_absolute() ? path : root_ / path;
    std::error_code ec;
    std::error_code root_ec;
    auto real = std::filesystem::weakly_canonical(abs, ec);
    auto root = std::filesystem::weakly_canonical(root_, root_ec);
    if (ec || root_ec) {
        return abs.lexically_normal().lexically_relative(root_.lexically_normal()).generic_string();
    }
    return real.lexically_relative(root).generic_string();
}

std::string Ownership::with_names(std::string_view glob) const {
    std::string out;
    bool literal = true; // so far
    for (std::size_t at = 0; at <= glob.size();) {
        const auto end = std::min(glob.find('/', at), glob.size());
        const auto segment = glob.substr(at, end - at);
        out += at == 0 ? "" : "/";
        std::error_code ec;
        const bool there = literal && segment.find_first_of(kSpelled) != std::string_view::npos &&
                           std::filesystem::exists(root_ / as_written(out) / segment, ec);
        out += there ? as_name(segment) : brackets_named(segment);
        literal = literal && !has_wildcard(out);
        at = end + 1;
    }
    return out;
}

std::string Ownership::resolve_claim(std::string_view given) const {
    // The literal directory part goes through relative() too; the wildcard rest stays as is.
    auto glob = with_names(normalize_claim(given));
    const auto prefix = literal_prefix(glob);
    if (prefix.empty()) {
        return glob;
    }
    const auto real = relative(std::filesystem::path(as_written(prefix)));
    if (real.empty() || real == "." || real.starts_with("..")) {
        return glob; // outside the root: kept literal, and so matches nothing there
    }
    return as_name(real) + glob.substr(prefix.size());
}

bool Ownership::covers(const std::vector<std::string>& globs, std::string_view path) const {
    return std::ranges::any_of(globs, [&](const std::string& glob) {
        return glob_match_anchored(resolve_claim(glob), as_name(path));
    });
}

std::expected<std::string, std::string> Ownership::claim(std::string agent,
                                                         std::vector<std::string> globs) {
    std::vector<Glob> asked;
    std::vector<std::vector<std::string>> spelled; // each glob without its braces
    asked.reserve(globs.size());
    spelled.reserve(globs.size());
    for (const auto& g : globs) {
        if (g.find_first_not_of(" \t") == std::string::npos) {
            return std::unexpected(std::string(
                "files_owned has an empty entry: name a path or a glob, `.` for the whole tree"));
        }
        // One spelling per set: `./src/`, `src/` and `src` are compared and stored as `src`.
        Glob one{.text = resolve_claim(g), .whole = {}};
        // Decided by the glob alone, never by a walk of the tree under the lock.
        auto alternatives = glob_alternatives(one.text);
        if (!alternatives) {
            return std::unexpected(std::format(
                "files_owned {} has more than {} {{a,b}} alternatives: split the braces into "
                "several globs",
                g,
                kOverlapAlternatives));
        }
        for (const auto& a : *alternatives) {
            if (const auto dir = whole_dir(a); dir && has_wildcard(one.text)) {
                one.whole.emplace_back(*dir);
            }
        }
        asked.push_back(std::move(one));
        spelled.push_back(std::move(*alternatives));
    }
    const std::scoped_lock lock(mu_);
    const auto mine = claims_.find(agent);
    const auto seq =
        mine != claims_.end() && mine->second.globs == asked ? mine->second.seq : ++claimed_;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto& glob = asked[i];
        auto met = taken_locked(agent, seq, glob.text);
        if (!met && spelled[i].size() > 1) { // each of its alternatives may be another's
            for (const auto& alternative : spelled[i]) {
                if (met = taken_locked(agent, seq, alternative); !met) {
                    break;
                }
            }
        }
        if (met) {
            return std::unexpected(std::format(
                "files_owned {} overlaps {} held by {}; two agents never write one file",
                as_written(glob.text),
                as_written(met->glob),
                met->holder));
        }
    }
    auto shared = shared_locked(agent, seq, asked);
    claims_.insert_or_assign(std::move(agent), Claim{.seq = seq, .globs = std::move(asked)});
    index_locked();
    return shared;
}

void Ownership::index_locked() {
    paths_.clear();
    dirs_.clear();
    globs_.clear();
    for (const auto& [holder, claim] : claims_) {
        for (const auto& g : claim.globs) {
            const Held held{
                .glob = g.text, .holder = holder, .dir = literal_prefix(g.text), .seq = claim.seq};
            (has_wildcard(g.text) ? globs_ : paths_).push_back(held);
            for (const auto& dir : g.whole) {
                if (tree_of(dir) == tree_of(held.dir)) {
                    dirs_.push_back(held);
                    dirs_.back().dir = dir;
                }
            }
        }
    }
    std::ranges::sort(paths_, {}, &Held::dir);
    std::ranges::sort(dirs_, {}, &Held::dir);
    std::ranges::stable_sort(globs_, {}, &Held::seq);
}

std::optional<Ownership::Held>
Ownership::taken_locked(std::string_view agent, std::uint64_t seq, std::string_view spelled) const {
    std::optional<Held> met;
    const auto dir = literal_prefix(spelled);
    const auto takes = [&](const Held& held) {
        if (held.holder != agent && held.seq < seq && tree_of(held.dir) == tree_of(dir)) {
            met = held;
        }
        return met.has_value();
    };
    if (any_above(paths_, dir, takes) || any_above(dirs_, dir, takes)) {
        return met;
    }
    (void)std::ranges::any_of(globs_, [&](const Held& held) {
        const bool all = has_wildcard(spelled)
                             ? held.glob == spelled
                             : reaches(held, spelled) && glob_match_anchored(held.glob, spelled);
        return all && takes(held);
    });
    return met;
}

std::string Ownership::shared_locked(std::string_view agent,
                                     std::uint64_t seq,
                                     const std::vector<Glob>& globs) const {
    std::set<std::pair<std::string_view, std::string_view>> shared; // holder, its glob
    for (const auto& g : globs) {
        const auto note = [&](const Held& held) {
            if (held.holder != agent && held.seq < seq && meet(held, g.text)) {
                shared.emplace(held.holder, held.glob);
            }
            return false;
        };
        // A path meets it only above or below its literal directories.
        const auto dir = literal_prefix(g.text);
        (void)any_above(paths_, dir, note);
        const auto below = dir.empty() ? std::string{} : std::format("{}/", dir);
        for (auto it = std::ranges::lower_bound(paths_, below, {}, &Held::dir);
             it != paths_.end() && it->dir.starts_with(below);
             ++it) {
            note(*it);
        }
        std::ranges::for_each(globs_, note);
    }
    ByHolder by_holder;
    for (const auto& [holder, glob] : shared) {
        by_holder[holder].push_back(glob);
    }
    return holders_line(by_holder, [](std::string_view holder, const auto& held) {
        return std::format(
            "{} {} with {}", globs_line(held), held.size() == 1 ? "stays" : "stay", holder);
    });
}

void Ownership::release(std::string_view agent) {
    std::scoped_lock lock(mu_);
    if (auto it = claims_.find(agent); it != claims_.end()) {
        claims_.erase(it);
        index_locked();
    }
}

std::optional<std::string> Ownership::owner_locked(std::string_view path) const {
    const auto rel = as_name(path);
    const Held* first = nullptr; // the earliest that matches
    (void)any_above(paths_, rel, [&](const Held& held) {
        if (reaches(held, rel) && (first == nullptr || held.seq < first->seq)) {
            first = &held;
        }
        return false;
    });
    for (const auto& held : globs_) { // the earliest first
        if (first != nullptr && first->seq <= held.seq) {
            break;
        }
        if (reaches(held, rel) && glob_match_anchored(held.glob, rel)) {
            first = &held;
        }
    }
    return first == nullptr ? std::optional<std::string>{}
                            : std::optional{std::string(first->holder)};
}

std::optional<std::string> Ownership::owner_of(const std::filesystem::path& path) const {
    auto rel = relative(path);
    std::scoped_lock lock(mu_);
    return owner_locked(rel);
}

std::expected<void, std::string> Ownership::allowed_locked(std::string_view agent,
                                                           std::string_view rel) const {
    auto owner = owner_locked(rel);
    if (owner == agent) {
        return {};
    }
    if (agent == "main" && !owner && !claims_.contains(agent)) {
        return {}; // main, writing a path nobody claimed
    }
    // A subagent writes only inside its own files_owned (docs/idea/05): with none, nowhere. The
    // refusal names the next step: mail to the owner, who makes the change or hands it back.
    return std::unexpected(std::format(
        "{0} is owned by {1}, report the collision instead: send {{\"to\": \"{1}\", \"text\": "
        "\"need {0} changed: <the change>\"}}",
        rel,
        owner.value_or("main")));
}

std::expected<void, std::string> Ownership::check_write(std::string_view agent,
                                                        const std::filesystem::path& path) const {
    const auto rel = relative(path);
    const std::scoped_lock lock(mu_);
    return allowed_locked(agent, rel);
}

std::expected<void, std::string> Ownership::authorize(std::string_view agent,
                                                      const std::filesystem::path& path) {
    auto rel = relative(path);
    const std::scoped_lock lock(mu_);
    auto allowed = allowed_locked(agent, rel);
    if (allowed) {
        writers_.insert_or_assign(std::move(rel),
                                  Write{std::string(agent), ++writes_, std::nullopt});
    }
    return allowed;
}

void Ownership::landed(std::string_view agent,
                       const std::filesystem::path& path,
                       std::uint64_t fingerprint) {
    auto rel = relative(path);
    std::scoped_lock lock(mu_);
    if (auto it = writers_.find(rel); it != writers_.end() && it->second.agent == agent) {
        it->second.landed = fingerprint;
    }
}

std::optional<Ownership::LastWrite> Ownership::last_write(const std::filesystem::path& path,
                                                          std::uint64_t since) const {
    auto rel = relative(path);
    std::scoped_lock lock(mu_);
    if (auto it = writers_.find(rel); it != writers_.end() && it->second.seq > since) {
        return LastWrite{.agent = it->second.agent, .landed = it->second.landed};
    }
    return std::nullopt;
}

std::map<std::string, std::uint64_t> Ownership::left_by_others(std::string_view agent,
                                                               std::uint64_t since) const {
    const std::scoped_lock lock(mu_);
    std::map<std::string, std::uint64_t> out;
    for (const auto& [rel, write] : writers_) {
        if (write.seq > since && write.agent != agent && write.landed) {
            out.emplace(rel, *write.landed);
        }
    }
    return out;
}

std::uint64_t Ownership::writes() const {
    std::scoped_lock lock(mu_);
    return writes_;
}

std::string Ownership::roster(std::string_view except) const {
    const std::scoped_lock lock(mu_);
    ByHolder holders;
    for (const auto& [holder, claim] : claims_) {
        if (holder != except) {
            for (const auto& g : claim.globs) {
                holders[holder].emplace_back(g.text);
            }
        }
    }
    const auto out = holders_line(holders, [](std::string_view holder, const auto& globs) {
        return std::format("{}: {}", holder, globs_line(globs));
    });
    return out.empty() ? "none" : out;
}

} // namespace lol::agent
