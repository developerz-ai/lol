#include "lol/agent/ownership.hpp"

#include "lol/agent/glob.hpp"

#include <algorithm>
#include <format>

namespace lol::agent {

namespace {

// The literal directory prefix of a glob: `src/net/**` → `src/net`.
std::string_view literal_prefix(std::string_view glob) {
    auto wild = glob.find_first_of("*?[{");
    auto head = glob.substr(0, wild);
    if (wild != std::string_view::npos) {
        auto slash = head.rfind('/');
        head = slash == std::string_view::npos ? std::string_view{} : head.substr(0, slash);
    }
    while (head.ends_with('/')) {
        head.remove_suffix(1);
    }
    return head;
}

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

std::string Ownership::resolve_claim(std::string_view glob) const {
    // The literal directory part goes through relative() too; the wildcard rest stays as is.
    auto prefix = literal_prefix(glob);
    if (prefix.empty()) {
        return std::string(glob);
    }
    auto rest = glob.substr(prefix.size());
    auto real = relative(std::filesystem::path(std::string(prefix)));
    if (real.empty() || real == "." || real.starts_with("..")) {
        return std::string(glob); // outside the root: kept literal, and so matches nothing there
    }
    return real + std::string(rest);
}

bool Ownership::overlaps(std::string_view a, std::string_view b) {
    constexpr std::string_view kWild = "*?[{";
    if (a.find_first_of(kWild) == std::string_view::npos &&
        b.find_first_of(kWild) == std::string_view::npos) {
        return under(a, b) || under(b, a); // two paths: one holds the other, or they differ
    }
    // Every path a glob matches starts with its literal directories: two globs under unrelated
    // directories never meet, and most pairs end here, without an automaton.
    const auto da = literal_prefix(a);
    const auto db = literal_prefix(b);
    if (!under(da, db) && !under(db, da)) {
        return false;
    }
    // claim() let in only globs that expand: the answer is exact.
    return globs_overlap(a, b).value_or(true);
}

std::expected<void, std::string> Ownership::claim(std::string agent,
                                                  std::vector<std::string> globs) {
    // One spelling per set: `./src/`, `src/` and `src` are compared and stored as `src`.
    for (auto& g : globs) {
        if (g.find_first_not_of(" \t") == std::string::npos) {
            return std::unexpected(std::string(
                "files_owned has an empty entry: name a path or a glob, `.` for the whole tree"));
        }
        g = resolve_claim(normalize_claim(g));
        // Decided by the glob alone, never by a walk of the tree under the lock.
        if (!globs_overlap(g, g)) {
            return std::unexpected(std::format(
                "files_owned {} has more than {} {{a,b}} alternatives: split the braces into "
                "several globs",
                g,
                kOverlapAlternatives));
        }
    }
    std::scoped_lock lock(mu_);
    for (const auto& [holder, held] : claims_) {
        if (holder == agent) { // a follow-up claims its set again
            continue;
        }
        for (const auto& g : globs) {
            for (const auto& h : held) {
                if (overlaps(g, h)) {
                    return std::unexpected(std::format(
                        "files_owned {} overlaps {} held by {}; two agents never write one file",
                        g,
                        h,
                        holder));
                }
            }
        }
    }
    claims_[std::move(agent)] = std::move(globs);
    return {};
}

void Ownership::release(std::string_view agent) {
    std::scoped_lock lock(mu_);
    if (auto it = claims_.find(agent); it != claims_.end()) {
        claims_.erase(it);
    }
}

std::optional<std::string> Ownership::owner_locked(std::string_view rel) const {
    // Claims never overlap: the first that matches is the only one.
    for (const auto& [holder, held] : claims_) {
        if (std::ranges::any_of(
                held, [&](const std::string& g) { return glob_match_anchored(g, rel); })) {
            return holder;
        }
    }
    return std::nullopt;
}

std::optional<std::string> Ownership::owner_of(const std::filesystem::path& path) const {
    auto rel = relative(path);
    std::scoped_lock lock(mu_);
    return owner_locked(rel);
}

std::expected<void, std::string> Ownership::check_write(std::string_view agent,
                                                        const std::filesystem::path& path) const {
    auto rel = relative(path);
    std::scoped_lock lock(mu_);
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

std::expected<void, std::string> Ownership::authorize(std::string_view agent,
                                                      const std::filesystem::path& path) {
    auto allowed = check_write(agent, path);
    if (allowed) {
        auto rel = relative(path);
        std::scoped_lock lock(mu_);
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

std::optional<std::string> Ownership::last_writer(const std::filesystem::path& path,
                                                  std::uint64_t since) const {
    auto w = last_write(path, since);
    return w ? std::optional<std::string>(std::move(w->agent)) : std::nullopt;
}

std::uint64_t Ownership::writes() const {
    std::scoped_lock lock(mu_);
    return writes_;
}

namespace {

// One holder's globs for the roster: as they are, or past kRosterGlobs summed up by their first
// two directories (`src/net/ (412 paths)`), so an agent's thousands of paths stay one short line.
std::string roster_globs(const std::vector<std::string>& globs) {
    std::string out;
    if (globs.size() <= kRosterGlobs) {
        for (const auto& g : globs) {
            out += out.empty() ? g : ", " + g;
        }
        return out;
    }
    std::map<std::string, std::vector<std::string_view>, std::less<>> by_dir;
    for (const auto& g : globs) {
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

} // namespace

std::string Ownership::roster(std::string_view except) const {
    std::scoped_lock lock(mu_);
    std::string out;
    std::size_t left = 0;
    for (const auto& [holder, held] : claims_) {
        if (holder == except) {
            continue;
        }
        auto line = std::format("{}{}: {}", out.empty() ? "" : "; ", holder, roster_globs(held));
        if (left > 0 || (!out.empty() && out.size() + line.size() > kRosterBytes)) {
            ++left;
            continue;
        }
        out += line;
    }
    if (left > 0) {
        out += std::format("; and {} more agents", left);
    }
    return out.empty() ? "none" : out;
}

} // namespace lol::agent
