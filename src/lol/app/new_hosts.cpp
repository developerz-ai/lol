#include "lol/app/new_hosts.hpp"

#include "lol/app/lines.hpp"
#include "lol/app/log.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <ranges>
#include <set>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

constexpr std::size_t kNamed = 5;                       // in the line
constexpr std::size_t kLargest = std::size_t{1} << 20U; // of a new file

struct NewFiles {
    std::vector<guards::HostUse> uses{};
    bool whole = true; // every one was read
};

// Those of the files git does not track yet, which its diff leaves out.
NewFiles in_new_files(const TreeChange& change, agent::UserWorkLimits limits) {
    const auto until = std::chrono::steady_clock::now() + limits.time;
    NewFiles out{.whole = change.every_fresh};
    const auto& root = change.top;
    for (const auto& name : change.fresh) {
        std::error_code ec;
        if (!guards::may_call_hosts(name) ||
            !fs::is_regular_file(fs::symlink_status(root / name, ec))) {
            continue;
        }
        const auto size = std::min<std::uint64_t>(fs::file_size(root / name, ec), kLargest);
        if (limits.files == 0 || size > limits.hashed || std::chrono::steady_clock::now() > until) {
            out.whole = false;
            break;
        }
        --limits.files;
        limits.hashed -= size;
        const auto text = tools::read_file(root / name, kLargest);
        if (!text || text->contains('\0')) {
            continue;
        }
        std::uint64_t at = 0;
        for (const auto line : std::views::split(*text, '\n')) {
            ++at;
            for (auto& host : guards::hosts_in(name, std::string_view(line))) {
                out.uses.push_back({.host = std::move(host), .file = name, .line = at});
            }
        }
    }
    return out;
}

// Finds whole host names, in any case, in a text that comes in pieces.
class Finder {
public:
    explicit Finder(const std::vector<std::string>& hosts) : hosts_(hosts.begin(), hosts.end()) {}

    void feed(std::string_view chunk) {
        for (const char c : chunk) {
            const char low = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            const bool of_a_name = plain(low) || low == '.' || low == '-' || low == '_' ||
                                   static_cast<unsigned char>(low) >= 0x80;
            if (!of_a_name) {
                look_up();
            } else if (name_.size() <= kLongest) { // a longer one is no host
                name_ += low;
            }
        }
    }

    [[nodiscard]] std::set<std::string, std::less<>> found() && { return std::move(found_); }

private:
    static constexpr std::size_t kLongest = 253;

    static bool plain(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

    void look_up() {
        // Without what the sentence put around it.
        while (!name_.empty() && !plain(name_.back())) {
            name_.pop_back();
        }
        name_.erase(name_.begin(), std::ranges::find_if(name_, plain));
        if (!name_.empty() && hosts_.contains(name_)) {
            found_.insert(name_);
        }
        name_.clear();
    }

    std::unordered_set<std::string_view> hosts_;
    std::string name_;
    std::set<std::string, std::less<>> found_;
};

// Those of `hosts` that a file of `tree` holds, a README or a test too: the repository knew them.
asio::awaitable<std::set<std::string, std::less<>>> known_in(
    ProcessShell& shell, fs::path cwd, std::string tree, const std::vector<std::string>& hosts) {
    std::vector<std::string> argv{
        "sh",
        "-c",
        "cd \"$(git rev-parse --show-toplevel)\" && { git grep --no-color "
        "-hiIF \"$@\"; [ $? -le 1 ]; }", // 1: in no file
        "sh"};
    for (const auto& host : hosts) {
        argv.insert(argv.end(), {"-e", host});
    }
    argv.push_back(tree);
    Finder finder(hosts);
    const auto ran = co_await shell.stream(
        std::move(argv), cwd, [&finder](std::string_view chunk) { finder.feed(chunk); });
    if (!ran) { // told as new, which a reader can check
        log::warn("new hosts: git grep: {}", ran.error());
    }
    auto known = std::move(finder).found();
    for (const auto& host : hosts) {
        if (host.contains(':')) { // an IPv6 address: no name the finder reads
            const auto held =
                co_await shell.run(std::format("git grep -qiIF -e {} {} -- ':/'", host, tree), cwd);
            if (held && held->exit_code == 0) {
                known.insert(host);
            }
        }
    }
    co_return known;
}

// Those of `hosts` that the code in the working tree still names.
asio::awaitable<std::expected<std::set<std::string, std::less<>>, std::string>>
still_called(ProcessShell& shell, fs::path cwd, const std::vector<std::string>& hosts) {
    std::set<std::string, std::less<>> out;
    Lines lines([&](std::string_view line) { // <file>\0<text>
        const auto name = line.substr(0, line.find('\0'));
        for (auto& host :
             guards::hosts_in(name, line.substr(std::min(name.size() + 1, line.size())))) {
            if (std::ranges::contains(hosts, host)) {
                out.insert(std::move(host));
            }
        }
    });
    std::vector<std::string> argv{
        "sh",
        "-c",
        "cd \"$(git rev-parse --show-toplevel)\" && { git grep --no-color --no-line-number "
        "--untracked -ziIF \"$@\"; [ $? -le 1 ]; }", // 1: in no file
        "sh"};
    for (const auto& host : hosts) {
        argv.insert(argv.end(), {"-e", host});
    }
    const auto ran = co_await shell.stream(
        std::move(argv), std::move(cwd), [&lines](std::string_view chunk) { lines.feed(chunk); });
    if (!ran) {
        co_return std::unexpected(ran.error());
    }
    co_return out;
}

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const auto& name : names | std::views::take(kNamed)) {
        out += (out.empty() ? "" : ", ") + name;
    }
    return names.size() <= kNamed ? out : std::format("{} and {} more", out, names.size() - kNamed);
}

asio::awaitable<std::expected<std::string, std::string>> told(ProcessShell& shell,
                                                              fs::path cwd,
                                                              const RunChange& change,
                                                              const Hosts& before,
                                                              agent::UserWorkLimits limits) {
    const auto& baseline = *change.baseline;
    auto added = change.now->hosts.added;
    std::ranges::move(in_new_files(*change.now, limits).uses, std::back_inserter(added));
    const auto in_tree = added.size();
    std::ranges::copy(change.committed.hosts.added, std::back_inserter(added));

    std::vector<std::string> hosts;
    std::vector<std::string> rows;
    for (std::size_t i = 0; i < added.size(); ++i) {
        const auto& use = added[i];
        if (guards::no_stranger(use.host) ||
            std::ranges::any_of(before,
                                [&use](const guards::HostUse& had) {
                                    return had.host == use.host && had.line != 0;
                                }) ||
            baseline.unknown.contains(use.file) || std::ranges::contains(hosts, use.host)) {
            continue;
        }
        hosts.push_back(use.host);
        rows.push_back(std::format(
            "{} ({}:{}{})", use.host, use.file, use.line, i < in_tree ? "" : ", only in a commit"));
    }
    if (!hosts.empty()) {
        const auto known = co_await known_in(shell, cwd, baseline.tree, hosts);
        for (std::size_t i = hosts.size(); i-- > 0;) {
            if (known.contains(hosts[i])) {
                rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
    }
    std::vector<std::string> removed;
    for (const auto& use : change.now->hosts.removed) {
        if (!baseline.unknown.contains(use.file) &&
            !std::ranges::any_of(before, [&use](const guards::HostUse& had) {
                return had.host == use.host && had.line == 0; // the user took it out
            })) {
            removed.push_back(use.host);
        }
    }
    if (!removed.empty()) {
        const auto still = co_await still_called(shell, std::move(cwd), removed);
        if (!still) {
            co_return std::unexpected(still.error());
        }
        std::erase_if(removed, [&still](const auto& host) { return still->contains(host); });
    }
    if (rows.empty()) {
        co_return removed.empty() ? std::string{} : "No longer in the code: " + joined(removed);
    }
    co_return "New hosts in the code: " + joined(rows) +
        (removed.empty() ? std::string{} : "; removed: " + joined(removed));
}

} // namespace

std::optional<Hosts> hosts_of(const std::optional<TreeChange>& change,
                              agent::UserWorkLimits limits) {
    if (!change) {
        return std::nullopt;
    }
    auto fresh = in_new_files(*change, limits);
    if (!fresh.whole) { // one not read here could pass for the run's later
        return std::nullopt;
    }
    auto out = change->hosts.added;
    std::ranges::move(fresh.uses, std::back_inserter(out));
    std::ranges::copy(change->hosts.removed, std::back_inserter(out));
    return out;
}

asio::awaitable<std::string> new_hosts(ProcessShell& shell,
                                       fs::path cwd,
                                       const RunChange& change,
                                       const std::optional<Hosts>& before,
                                       agent::UserWorkLimits limits) {
    if (!before || change.since.empty() || !change.baseline || !change.now) {
        co_return std::string{};
    }
    auto line = co_await told(shell, std::move(cwd), change, *before, limits);
    if (!line) {
        log::warn("new hosts: git: {}", line.error());
        co_return std::string{};
    }
    co_return std::move(*line);
}

} // namespace lol::app
