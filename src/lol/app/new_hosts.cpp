#include "lol/app/new_hosts.hpp"

#include "lol/agent/commands.hpp"
#include "lol/app/log.hpp"
#include "lol/guards/hosts.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <ranges>
#include <string_view>
#include <system_error>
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

// Hands a scanner whole lines of what git writes in pieces.
class Lines {
public:
    void feed(std::string_view chunk) {
        for (auto eol = chunk.find('\n'); eol != chunk.npos; eol = chunk.find('\n')) {
            keep(chunk.substr(0, eol));
            scanner_.line(partial_);
            partial_.clear();
            chunk.remove_prefix(eol + 1);
        }
        keep(chunk);
    }

    [[nodiscard]] Change finish() {
        if (!partial_.empty()) {
            scanner_.line(partial_);
        }
        return scanner_.finish();
    }

private:
    void keep(std::string_view text) {
        partial_ += text.substr(0, kLineMax - std::min(kLineMax, partial_.size()));
    }

    guards::HostScanner scanner_;
    std::string partial_;
};

// What `git diff <from> [<to>]` changes; without `to`, up to the working tree.
asio::awaitable<std::expected<Change, std::string>>
changed(ProcessShell& shell, fs::path cwd, std::string from, std::string to) {
    Lines lines;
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
    co_return lines.finish();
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

// Those of `hosts` that a file of `tree` holds, a README or a test too: the repository knew them.
asio::awaitable<Hosts> known_in(ProcessShell& shell,
                                fs::path cwd,
                                std::string tree,
                                const std::vector<std::string>& hosts) {
    std::string command = "cd \"$(git rev-parse --show-toplevel)\" && for h in";
    for (const auto& host : hosts) {
        command += " " + agent::shell_quote(host);
    }
    command += std::format("; do git grep -qiwIF -e \"$h\" {} && echo \"$h\"; done; true", tree);
    const auto found = co_await shell.run(std::move(command), std::move(cwd));
    if (!found || found->exit_code != 0) { // told as new, which a reader can check
        log::warn("new hosts: git grep: {}", found ? found->output : found.error());
        co_return Hosts{};
    }
    Hosts out;
    for (const auto line : std::views::split(found->output, '\n')) {
        out.emplace(std::string_view(line));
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
        if (guards::no_stranger(use.host) || before.contains(use.host) ||
            baseline->unknown.contains(use.file) || std::ranges::contains(hosts, use.host)) {
            continue;
        }
        hosts.push_back(use.host);
        rows.push_back(std::format(
            "{} ({}:{}{})", use.host, use.file, use.line, i < in_tree ? "" : ", only in a commit"));
    }
    if (hosts.empty()) {
        co_return std::string{};
    }
    const auto known = co_await known_in(shell, std::move(cwd), baseline->tree, hosts);
    for (std::size_t i = hosts.size(); i-- > 0;) {
        if (known.contains(hosts[i])) {
            rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    if (rows.empty()) {
        co_return std::string{};
    }
    co_return "New hosts in the code: " + joined(rows) +
        (change->removed.empty() ? std::string{} : "; removed: " + joined(change->removed));
}

} // namespace

asio::awaitable<std::optional<Hosts>>
hosts_since(ProcessShell& shell, fs::path cwd, std::string commit, agent::UserWorkLimits limits) {
    Hosts out;
    if (commit.empty()) {
        co_return out;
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
    for (const auto* uses : {&change->added, &fresh->uses}) {
        for (const auto& use : *uses) {
            out.insert(use.host);
        }
    }
    co_return out;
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
