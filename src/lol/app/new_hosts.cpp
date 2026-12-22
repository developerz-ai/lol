#include "lol/app/new_hosts.hpp"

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

using Change = guards::HostScanner::Change;

constexpr std::size_t kNamed = 5;                       // in the line
constexpr std::size_t kLineMax = std::size_t{1} << 20U; // a longer one is data
constexpr std::size_t kLargest = std::size_t{1} << 20U; // of a new file

// Whole lines of what git writes in pieces.
class Lines {
public:
    explicit Lines(std::function<void(std::string_view)> on_line) : on_line_(std::move(on_line)) {}

    void feed(std::string_view chunk) {
        for (auto eol = chunk.find('\n'); eol != chunk.npos; eol = chunk.find('\n')) {
            keep(chunk.substr(0, eol));
            on_line_(partial_);
            partial_.clear();
            chunk.remove_prefix(eol + 1);
        }
        keep(chunk);
    }

private:
    void keep(std::string_view text) {
        partial_ += text.substr(0, kLineMax - std::min(kLineMax, partial_.size()));
    }

    std::function<void(std::string_view)> on_line_;
    std::string partial_;
};

// What `git diff <from> [<to>]` changes; without `to`, up to the working tree.
asio::awaitable<std::expected<Change, std::string>>
changed(ProcessShell& shell, fs::path cwd, std::string from, std::string to) {
    guards::HostScanner scanner;
    Lines lines([&scanner](std::string_view line) { scanner.line(line); });
    std::vector<std::string> argv{
        "git", "diff", "--no-color", "-U0", "--no-ext-diff", "--no-renames", std::move(from)};
    if (!to.empty()) {
        argv.push_back(std::move(to));
    }
    const auto ran = co_await shell.stream(
        std::move(argv), std::move(cwd), [&lines](std::string_view chunk) { lines.feed(chunk); });
    if (!ran) {
        co_return std::unexpected(ran.error());
    }
    co_return scanner.finish();
}

struct NewFiles {
    std::vector<guards::HostUse> uses{};
    bool whole = true; // every one was read
};

// The same for the files git does not track yet, which its diff leaves out.
asio::awaitable<std::expected<NewFiles, std::string>>
in_new_files(ProcessShell& shell, fs::path cwd, agent::UserWorkLimits limits) {
    const auto until = std::chrono::steady_clock::now() + limits.time;
    const auto listed = co_await shell.run("cd \"$(git rev-parse --show-toplevel)\" && pwd && "
                                           "git ls-files -z --others --exclude-standard",
                                           std::move(cwd));
    if (!listed || listed->exit_code != 0) {
        co_return std::unexpected(listed ? listed->output : listed.error());
    }
    NewFiles out{.whole = !listed->truncated};
    const std::string_view all = listed->output;
    const auto eol = std::min(all.find('\n'), all.size());
    const fs::path root{all.substr(0, eol)};
    // Past the cap the last name may be cut: only whole ones are read.
    const auto names = all.substr(eol, all.rfind('\0') - eol);
    for (const auto part : std::views::split(names.substr(names.empty() ? 0 : 1), '\0')) {
        const std::string_view name{part};
        std::error_code ec;
        if (name.empty() || !guards::may_call_hosts(name) ||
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
                out.uses.push_back(
                    {.host = std::move(host), .file = std::string(name), .line = at});
            }
        }
    }
    co_return out;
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
                                                              RunStart start,
                                                              const Hosts& before,
                                                              agent::UserWorkLimits limits) {
    const auto baseline = co_await gate_baseline(shell, cwd, std::move(start));
    if (!baseline) { // measured from the start, merged hosts would stand here as the run's
        co_return std::unexpected(baseline.error());
    }
    auto change = co_await changed(shell, cwd, baseline->tree, {});
    if (!change) {
        co_return std::unexpected(change.error());
    }
    auto fresh = co_await in_new_files(shell, cwd, limits);
    if (!fresh) {
        co_return std::unexpected(fresh.error());
    }
    std::ranges::move(fresh->uses, std::back_inserter(change->added));
    const auto in_tree = change->added.size();
    if (baseline->commits) { // what a commit holds and the tree does not is what a PR would bring
        auto committed = co_await changed(shell, cwd, baseline->tree, "HEAD");
        if (!committed) {
            co_return std::unexpected(committed.error());
        }
        std::ranges::move(committed->added, std::back_inserter(change->added));
    }

    std::vector<std::string> hosts;
    std::vector<std::string> rows;
    for (std::size_t i = 0; i < change->added.size(); ++i) {
        const auto& use = change->added[i];
        if (guards::no_stranger(use.host) ||
            std::ranges::any_of(before,
                                [&use](const guards::HostUse& had) {
                                    return had.host == use.host && had.line != 0;
                                }) ||
            baseline->unknown.contains(use.file) || std::ranges::contains(hosts, use.host)) {
            continue;
        }
        hosts.push_back(use.host);
        rows.push_back(std::format(
            "{} ({}:{}{})", use.host, use.file, use.line, i < in_tree ? "" : ", only in a commit"));
    }
    if (!hosts.empty()) {
        const auto known = co_await known_in(shell, cwd, baseline->tree, hosts);
        for (std::size_t i = hosts.size(); i-- > 0;) {
            if (known.contains(hosts[i])) {
                rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
    }
    std::vector<std::string> removed;
    for (auto& use : change->removed) {
        if (!baseline->unknown.contains(use.file) &&
            !std::ranges::any_of(before, [&use](const guards::HostUse& had) {
                return had.host == use.host && had.line == 0; // the user took it out
            })) {
            removed.push_back(std::move(use.host));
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

asio::awaitable<std::optional<Hosts>>
hosts_since(ProcessShell& shell, fs::path cwd, std::string commit, agent::UserWorkLimits limits) {
    if (commit.empty()) {
        co_return Hosts{};
    }
    auto change = co_await changed(shell, cwd, std::move(commit), {});
    auto fresh = co_await in_new_files(shell, std::move(cwd), limits);
    if (!change || !fresh) {
        log::warn("new hosts: git: {}", change ? fresh.error() : change.error());
        co_return std::nullopt;
    }
    if (!fresh->whole) { // one not read here could pass for the run's later
        co_return std::nullopt;
    }
    std::ranges::move(fresh->uses, std::back_inserter(change->added));
    std::ranges::move(change->removed, std::back_inserter(change->added));
    co_return std::move(change->added);
}

asio::awaitable<std::string> new_hosts(ProcessShell& shell,
                                       fs::path cwd,
                                       RunStart start,
                                       std::optional<Hosts> before,
                                       agent::UserWorkLimits limits) {
    if (!before || start.commit.empty()) {
        co_return std::string{};
    }
    auto line = co_await told(shell, std::move(cwd), std::move(start), *before, limits);
    if (!line) {
        log::warn("new hosts: git: {}", line.error());
        co_return std::string{};
    }
    co_return std::move(*line);
}

} // namespace lol::app
