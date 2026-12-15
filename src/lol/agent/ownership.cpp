#include "lol/agent/ownership.hpp"

#include "lol/agent/glob.hpp"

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

// Conservative overlap test: either glob matches the other's literal prefix, or one prefix
// contains the other. False positives only cost a re-slice; false negatives cost a collision.
bool overlaps(std::string_view a, std::string_view b) {
    auto pa = literal_prefix(a);
    auto pb = literal_prefix(b);
    auto under = [](std::string_view outer, std::string_view inner) {
        return outer.empty() || inner == outer ||
               (inner.starts_with(outer) && inner.size() > outer.size() &&
                inner[outer.size()] == '/');
    };
    if (pa == a && pb == b) {
        return under(pa, pb) || under(pb, pa); // two literal paths or dirs
    }
    return under(pa, pb) || under(pb, pa) || glob_match_anchored(a, pb) ||
           glob_match_anchored(b, pa);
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
    return out;
}

} // namespace

std::string Ownership::relative(const std::filesystem::path& path) const {
    auto abs = path.is_absolute() ? path.lexically_normal() : (root_ / path).lexically_normal();
    return abs.lexically_relative(root_).generic_string();
}

std::expected<void, std::string> Ownership::claim(std::string agent,
                                                  std::vector<std::string> globs) {
    // One spelling per set: `./src/`, `src/` and `src` are compared and stored as `src`.
    for (auto& g : globs) {
        g = normalize_claim(g);
    }
    std::scoped_lock lock(mu_);
    for (const auto& [holder, held] : claims_) {
        if (holder == agent) {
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

std::optional<std::string> Ownership::owner_of(const std::filesystem::path& path) const {
    auto rel = relative(path);
    std::scoped_lock lock(mu_);
    for (const auto& [holder, held] : claims_) {
        for (const auto& g : held) {
            if (glob_match_anchored(g, rel)) {
                return holder;
            }
        }
    }
    return std::nullopt;
}

std::expected<void, std::string> Ownership::check_write(std::string_view agent,
                                                        const std::filesystem::path& path) const {
    auto rel = relative(path);
    bool has_claim = false;
    {
        std::scoped_lock lock(mu_);
        if (auto it = claims_.find(agent); it != claims_.end()) {
            has_claim = true;
            for (const auto& g : it->second) {
                if (glob_match_anchored(g, rel)) {
                    return {};
                }
            }
        }
    }
    auto owner = owner_of(path);
    if (agent == "main" && !has_claim && !owner) {
        return {}; // main, writing a path nobody claimed
    }
    // A subagent writes only inside its own files_owned (docs/idea/05): with none, nowhere.
    return std::unexpected(std::format(
        "{} is owned by {}, report the collision instead", rel, owner.value_or("main")));
}

std::string Ownership::roster(std::string_view except) const {
    std::scoped_lock lock(mu_);
    std::string out;
    for (const auto& [holder, held] : claims_) {
        if (holder == except) {
            continue;
        }
        std::string globs;
        for (const auto& g : held) {
            globs += globs.empty() ? g : ", " + g;
        }
        out += std::format("{}{}: {}", out.empty() ? "" : "; ", holder, globs);
    }
    return out.empty() ? "none" : out;
}

} // namespace lol::agent
