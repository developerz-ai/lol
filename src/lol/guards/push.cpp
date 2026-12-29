#include "lol/guards/push.hpp"

#include "lol/guards/git.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

constexpr std::string_view kHeads = "refs/heads/";

// What the `*` of `pattern` stands for in `name`, "" where it has none. nullopt: it does not fit.
std::optional<std::string_view> fits(std::string_view pattern, std::string_view name) {
    const auto star = pattern.find('*');
    if (star == std::string_view::npos) {
        return pattern == name ? std::optional(std::string_view()) : std::nullopt;
    }
    const auto behind = pattern.substr(star + 1);
    if (name.size() < star + behind.size() || !name.starts_with(pattern.substr(0, star)) ||
        !name.ends_with(behind)) {
        return std::nullopt;
    }
    return name.substr(star, name.size() - star - behind.size());
}

// Does a push to `to` reach `branch`? `main`, `heads/main` and `refs/heads/main` do, and so does a
// pattern that the last one fits.
bool leads_to(std::string_view to, std::string_view branch) {
    const auto full = std::format("{}{}", kHeads, branch);
    return to == branch || fits(to, full) || std::format("refs/{}", to) == full;
}

// A name that git looks up among the refs of the clone. `HEAD`, `+x` and a pattern go as they are.
bool is_name(std::string_view spec) {
    return spec.find_first_of(":+*^") == std::string_view::npos && spec != "HEAD" && spec != "@" &&
           spec != "tag";
}

// The name of `ref` below `at`; empty: it is not there.
std::string below(std::string_view at, std::string_view ref) {
    return std::string(ref.starts_with(at) ? ref.substr(at.size()) : std::string_view());
}

// The rows of `git config -z`: `key\nvalue`, or a key alone, which is on.
class Rows {
public:
    explicit Rows(std::string_view text) {
        for (const auto part : text | std::views::split('\0')) {
            const std::string_view row(part);
            const auto cut = row.find('\n');
            all_.emplace_back(row.substr(0, cut),
                              cut == std::string_view::npos ? "true" : row.substr(cut + 1));
        }
    }

    [[nodiscard]] Words all(std::string_view key) const {
        Words out;
        for (const auto& [name, value] : all_) {
            if (name == key) {
                out.emplace_back(value);
            }
        }
        return out;
    }

    [[nodiscard]] std::string last(std::string_view key) const {
        auto values = all(key);
        return values.empty() ? std::string() : std::move(values.back());
    }

    [[nodiscard]] std::set<std::string_view> remotes() const {
        constexpr std::string_view kRemote = "remote.";
        std::set<std::string_view> out;
        for (const auto& [name, value] : all_) {
            if (const auto end = name.rfind('.');
                name.starts_with(kRemote) && end >= kRemote.size()) {
                out.insert(name.substr(kRemote.size(), end - kRemote.size()));
            }
        }
        return out;
    }

    // Does a push to `url` go elsewhere, by a `url.<base>.pushInsteadOf`?
    [[nodiscard]] bool moves(std::string_view url) const {
        return std::ranges::any_of(all_, [url](const auto& row) {
            return row.first.starts_with("url.") && row.first.ends_with(".pushinsteadof") &&
                   url.starts_with(row.second);
        });
    }

    // Where a push of `branch` goes that names no remote.
    [[nodiscard]] std::string remote_of(std::string_view branch) const {
        for (const auto& key : {std::format("branch.{}.pushremote", branch),
                                std::string("remote.pushdefault"),
                                std::format("branch.{}.remote", branch)}) {
            if (auto name = last(key); !name.empty()) {
                return name;
            }
        }
        const auto any = remotes();
        return any.size() == 1 ? std::string(*any.begin()) : "origin";
    }

private:
    std::vector<std::pair<std::string_view, std::string_view>> all_;
};

// The revisions that `remote` has, as far as the clone knows. None for a URL or a path: git keeps
// no branches of those. Nor where a push goes elsewhere than a fetch, which is to the first `url`:
// the branches are of what was fetched. A name with a `*` would name other remotes, too.
Words known_there(const Rows& config, std::string_view remote) {
    const auto urls = config.all(std::format("remote.{}.url", remote));
    const auto pushed = config.all(std::format("remote.{}.pushurl", remote));
    if (urls.empty() || (pushed.empty() ? urls : pushed) != Words{urls.front()} ||
        (pushed.empty() && config.moves(urls.front())) ||
        remote.find_first_of("*?[\\") != std::string_view::npos) {
        return {};
    }
    Words out;
    for (const auto& other : config.remotes()) { // `team/private` is another remote than `team`
        if (other.size() > remote.size() && other.starts_with(remote) &&
            other[remote.size()] == '/') {
            out.push_back(std::format("--exclude={}/*", other));
        }
    }
    out.push_back(std::format("--remotes={}", remote));
    return out;
}

// What `row`, a `remote.<name>.push`, makes of `spec`, whose whole name is `full`. Empty: it is not
// about it.
std::string sent_as(std::string_view row, std::string_view spec, std::string_view full) {
    const std::string_view forced = row.starts_with('+') ? "+" : "";
    row.remove_prefix(forced.size());
    const auto colon = row.find(':');
    const auto part = colon == row.npos ? std::nullopt : fits(row.substr(0, colon), full);
    if (!part) {
        return {};
    }
    std::string to(row.substr(colon + 1));
    if (const auto star = to.find('*'); star != to.npos) {
        to.replace(star, 1, *part);
    }
    return std::format("{}{}:{}", forced, spec, to);
}

} // namespace

bool Push::by_name() const {
    return !deletes && (specs.empty() || std::ranges::any_of(specs, is_name));
}

Push read_push(const Words& args) {
    // Those that count here. git takes an option by its first letters (`--del`), where they fit no
    // other one.
    static constexpr std::array<std::string_view, 14> kOptions{"--all",
                                                               "--branches",
                                                               "--delete",
                                                               "--dry-run",
                                                               "--exec",
                                                               "--force",
                                                               "--force-with-lease",
                                                               "--mirror",
                                                               "--prune",
                                                               "--push-option",
                                                               "--receive-pack",
                                                               "--recurse-submodules",
                                                               "--repo",
                                                               "--tags"};
    static constexpr std::array<std::string_view, 5> kWithValue{
        "--exec", "--push-option", "--receive-pack", "--recurse-submodules", "--repo"};
    Push out;
    std::string repo;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (!a.starts_with('-')) {
            if (out.remote.empty()) {
                out.remote = a;
            } else {
                out.specs.emplace_back(a);
            }
            continue;
        }
        if (!a.starts_with("--")) {
            // `-fu`; what stands behind an `o` is that option's value, or the next word is.
            const auto letters = a.substr(1, a.find('o') - 1);
            out.forces = out.forces || letters.contains('f');
            out.deletes = out.deletes || letters.contains('d');
            out.dry = out.dry || letters.contains('n');
            if (letters.size() + 2 == a.size()) {
                ++i;
            }
            continue;
        }
        const auto cut = std::min(a.find('='), a.size());
        const auto* const option =
            std::ranges::find_if(kOptions, [said = a.substr(0, cut)](std::string_view name) {
                return said.size() > 2 && name.starts_with(said);
            });
        const auto name = option == kOptions.end() ? std::string_view() : *option;
        if (std::ranges::contains(kWithValue, name)) {
            const bool next = cut == a.size() && i + 1 < args.size();
            const auto value =
                next ? std::string_view(args[++i]) : a.substr(std::min(cut + 1, a.size()));
            if (name == "--repo") {
                repo = value;
            }
        } else if (name == "--all" || name == "--branches") {
            out.specs.emplace_back("refs/heads/*");
        } else if (name == "--tags") {
            out.specs.emplace_back("refs/tags/*");
        } else if (name == "--mirror") {
            out.specs.emplace_back("refs/*");
        }
        out.forces = out.forces || name.starts_with("--force") || name == "--mirror";
        out.deletes = out.deletes || name == "--delete";
        out.prunes = out.prunes || name == "--prune" || name == "--mirror";
        out.dry = out.dry || name == "--dry-run";
    }
    if (out.remote.empty()) {
        out.remote = std::move(repo);
    }
    return out;
}

Push as_checked_out(Push push,
                    const std::filesystem::path& dir,
                    const std::filesystem::path& otherwise) {
    // HEAD of the checkout the command runs in: a worktree's branch is not the main checkout's.
    const auto here = checkout_of(dir);
    const auto& root = here.empty() ? otherwise : here;
    push.current = read_head_branch(root);
    push.shared = origin_default_branch(root);
    return push;
}

Push as_configured(Push push, std::string_view rows) {
    const Rows config(rows);
    push.current = below(kHeads, config.last("HEAD"));
    const auto remote = push.remote.empty() ? config.remote_of(push.current) : push.remote;
    for (const std::string_view name : {std::string_view("origin"), std::string_view(remote)}) {
        const auto of = std::format("refs/remotes/{}/", name);
        if (auto branch = below(of, config.last(of + "HEAD")); !branch.empty()) {
            push.shared = std::move(branch);
        }
    }
    push.has = known_there(config, remote);
    if (push.deletes) {
        return push; // by the names on the line alone
    }
    const auto sends = config.all(std::format("remote.{}.push", remote));
    const auto how = config.last("push.default");
    // Where `branch` goes by the branch it was made from; empty: by its own name.
    const auto upstream = [&](std::string_view branch) {
        auto merges = config.all(std::format("branch.{}.merge", branch));
        const bool goes = (how == "upstream" || how == "tracking") && merges.size() == 1 &&
                          !config.last(std::format("branch.{}.remote", branch)).empty();
        return goes ? std::move(merges.front()) : std::string();
    };
    if (push.specs.empty()) {
        static constexpr std::array<std::string_view, 5> kOff{"", "false", "no", "off", "0"};
        if (!std::ranges::contains(kOff, config.last(std::format("remote.{}.mirror", remote)))) {
            push.forces = true;
            push.prunes = true;
            push.specs = {"refs/*"};
        } else if (!sends.empty()) {
            push.specs = sends;
        } else if (how == "matching") {
            push.specs = {":"};
        } else if (const auto to = upstream(push.current); !to.empty()) {
            push.specs = {"HEAD:" + to};
        }
        return push;
    }
    for (auto& spec : push.specs) {
        if (!is_name(spec)) {
            continue;
        }
        const auto full = spec.starts_with("refs/")    ? spec
                          : spec.starts_with("heads/") ? "refs/" + spec
                                                       : std::string(kHeads) + spec;
        std::string as; // by the first row that fits
        for (std::size_t k = 0; k < sends.size() && as.empty(); ++k) {
            as = sent_as(sends[k], spec, full);
        }
        if (as.empty() && full.starts_with(kHeads)) {
            const auto to = upstream(std::string_view(full).substr(kHeads.size()));
            as = to.empty() ? std::string() : std::format("{}:{}", spec, to);
        }
        if (!as.empty()) {
            spec = std::move(as);
        }
    }
    return push;
}

Words pushed_revs(const Push& push) {
    if (push.deletes || push.dry) {
        return {};
    }
    Words revs;
    for (std::string_view spec : push.specs) {
        if (spec.starts_with('^')) {
            continue; // leaves out that ref: its commits may go with another one
        }
        spec.remove_prefix(spec.starts_with('+') ? 1 : 0);
        const auto rev = spec.substr(0, spec.find(':'));
        if (spec == ":") {
            revs.emplace_back("--branches");
        } else if (rev.contains('*')) {
            revs.push_back(std::format("--glob={}", rev));
        } else if (!rev.empty() && rev != "tag") { // `:gone` deletes; `tag v1` is one ref
            revs.emplace_back(rev);
        }
    }
    if (std::ranges::all_of(push.specs, [](const auto& spec) { return spec == "refs/tags/*"; })) {
        revs.emplace_back("HEAD"); // it names no branch
    }
    return revs;
}

std::string push_refusal(const Push& push) {
    // The shared branch that a refspec leads to; empty: none.
    const auto shared = [&](std::string_view spec) -> std::string_view {
        auto to = spec == ":" ? std::string_view("refs/heads/*") : spec.substr(spec.find(':') + 1);
        if (to == "HEAD" || to == "@") {
            to = push.current;
        }
        for (const std::string_view branch : {std::string_view(push.shared),
                                              std::string_view("main"),
                                              std::string_view("master")}) {
            if (!branch.empty() && leads_to(to, branch)) {
                return branch;
            }
        }
        return {};
    };
    const Words head{"HEAD"};
    for (std::string_view spec : push.specs.empty() && !push.deletes ? head : push.specs) {
        const bool forces = push.forces || spec.starts_with('+');
        spec.remove_prefix(spec.starts_with('+') ? 1 : 0);
        const auto branch = shared(spec);
        if (branch.empty()) {
            continue;
        }
        const bool every = spec == ":" || spec.contains('*');
        const bool deletes = push.deletes || (spec.starts_with(':') && !every);
        if (forces && !deletes) {
            return std::format(
                "refused: force-push to {} rewrites the shared default branch. Push your work to a "
                "feature branch and open a PR; if history must change, revert with a new commit.",
                branch);
        }
        if (deletes || (push.prunes && every)) {
            return std::format(
                "refused: this push {} {} on the remote, the shared default branch. Delete a "
                "feature branch by name; the default branch stays.",
                deletes ? "deletes" : "may delete",
                branch);
        }
    }
    return {};
}

std::string unseen_refusal(const Push& push, std::string_view filler) {
    const auto any = [&push](char first) {
        return std::ranges::any_of(push.specs, [first](std::string_view spec) {
            // Not `:`, every matching branch, nor parallel's `:::`.
            return spec.starts_with(first) && spec != ":" && !spec.starts_with("::");
        });
    };
    const bool deletes = push.deletes || any(':');
    if (!deletes && !push.forces && !any('+')) {
        return {};
    }
    return std::format(
        "refused: nobody sees here which branches `{}` fills in, and the shared default branch may "
        "be one of them. Push each in a loop, where its own words are read: `for b in $(…); do git "
        "push origin {} \"$b\"; done`.",
        filler,
        deletes ? "--delete" : "-f");
}

} // namespace lol::guards
