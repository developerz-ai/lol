#include "lol/app/tree_change.hpp"

#include "lol/app/lines.hpp"
#include "lol/app/log.hpp"

#include <algorithm>
#include <ranges>
#include <string_view>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

// What `git diff <from> [<to>]` changes; without `to`, up to the working tree.
asio::awaitable<std::optional<TreeChange>>
diff(ProcessShell& shell, fs::path cwd, std::string from, std::string to) {
    std::vector<std::string> argv{
        "git", "diff", "-U0", "--no-color", "--no-ext-diff", "--no-renames", std::move(from)};
    if (!to.empty()) {
        argv.push_back(std::move(to));
    }
    DiffScanner checks;
    guards::HostScanner hosts;
    Lines lines([&hosts](std::string_view line) { hosts.line(line); });
    const auto ran = co_await shell.stream(
        std::move(argv), std::move(cwd), [&checks, &lines](std::string_view chunk) {
            checks.feed(chunk);
            lines.feed(chunk);
        });
    if (!ran) {
        log::warn("the change: git diff: {}", ran.error());
        co_return std::nullopt;
    }
    TreeChange out{.loosened = checks.finish(), .hosts = hosts.finish()};
    out.floors = checks.floors();
    co_return out;
}

} // namespace

asio::awaitable<std::optional<TreeChange>>
tree_change(ProcessShell& shell, fs::path cwd, std::string commit) {
    if (commit.empty()) {
        co_return TreeChange{};
    }
    auto out = co_await diff(shell, cwd, std::move(commit), {});
    if (!out) {
        co_return std::nullopt;
    }
    const auto fresh = co_await shell.run("cd \"$(git rev-parse --show-toplevel)\" && pwd && "
                                          "git ls-files -z --others --exclude-standard",
                                          std::move(cwd));
    if (!fresh || fresh->exit_code != 0) {
        log::warn("the change: git: {}", fresh ? fresh->output : fresh.error());
        co_return std::nullopt;
    }
    out->every_fresh = !fresh->truncated;
    // The checkout's root on a line, then the names, each ended by a NUL: past the cap the last one
    // may be cut, and has none.
    std::string_view listing = fresh->output;
    const auto eol = std::min(listing.find('\n'), listing.size());
    out->top = listing.substr(0, eol);
    listing.remove_prefix(std::min(eol + 1, listing.size()));
    for (auto end = listing.find('\0'); end != listing.npos; end = listing.find('\0')) {
        out->fresh.emplace_back(listing.substr(0, end));
        listing.remove_prefix(end + 1);
    }
    co_return out;
}

asio::awaitable<RunChange> run_change(ProcessShell& shell, fs::path cwd, RunStart start) {
    RunChange out{.since = start.commit};
    if (out.since.empty()) {
        co_return out;
    }
    out.baseline = co_await gate_baseline(shell, cwd, std::move(start));
    if (!out.baseline) { // measured from the start, others' merged work would stand here as the
                         // run's
        log::warn("the change: baseline: {}", out.baseline.error());
        co_return out;
    }
    out.now = co_await tree_change(shell, cwd, out.baseline->tree);
    if (out.now && out.baseline->commits) {
        if (auto committed = co_await diff(shell, std::move(cwd), out.baseline->tree, "HEAD")) {
            out.committed = std::move(*committed);
        } else {
            out.now.reset();
        }
    }
    co_return out;
}

} // namespace lol::app
