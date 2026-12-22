#include "lol/app/loosened.hpp"

#include "lol/app/log.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

// The same for the files git does not track yet, which `git diff` leaves out: each as a diff that
// adds it, one at a time. `listing`: the checkout's root on a line, then their names, each ended
// by a NUL.
std::vector<guards::Loosening> loosened_in_new_files(std::string_view listing) {
    constexpr std::size_t kLargest = std::size_t{1} << 20U; // of a source file; data is skipped
    std::vector<guards::Loosening> out;
    const auto eol = listing.find('\n');
    if (eol == std::string_view::npos) {
        return out;
    }
    const fs::path root{listing.substr(0, eol)};
    for (const auto part : std::views::split(listing.substr(eol + 1), '\0')) {
        const std::string_view name{part};
        std::error_code ec;
        if (name.empty() || !fs::is_regular_file(fs::symlink_status(root / name, ec))) {
            continue;
        }
        const auto text = tools::read_file(root / name, kLargest);
        if (!text || text->empty() || text->contains('\0')) {
            continue;
        }
        std::string_view body = *text;
        if (body.ends_with('\n')) {
            body.remove_suffix(1);
        }
        auto diff =
            std::format("diff --git a/{0} b/{0}\n--- /dev/null\n+++ b/{0}\n@@ -0,0 +1,{1} @@\n",
                        name,
                        std::ranges::count(body, '\n') + 1);
        for (const auto line : std::views::split(body, '\n')) {
            diff += std::format("+{}\n", std::string_view{line});
        }
        std::ranges::move(guards::loosened(diff), std::back_inserter(out));
    }
    return out;
}

// Stands for the new files a listing past its cap left out: reported, never silently skipped.
guards::Loosening unscanned_new_files() {
    return {.file = "new files",
            .line = 0,
            .what =
                std::format("not all scanned: git's list of them passed {} MiB", kOutputCap >> 20U),
            .text = {}};
}

// `rows` without those `known` holds too, matched by file, kind and text, since a line may have
// moved.
std::vector<guards::Loosening> beyond(const std::vector<guards::Loosening>& known,
                                      std::vector<guards::Loosening> rows) {
    const auto key = [](const guards::Loosening& l) {
        return l.file + '\0' + l.what + '\0' + l.text;
    };
    std::unordered_map<std::string, int> seen; // how often each is known
    seen.reserve(known.size());
    for (const auto& l : known) {
        ++seen[key(l)];
    }
    std::erase_if(rows, [&](const guards::Loosening& l) {
        const auto it = seen.find(key(l));
        return it != seen.end() && it->second-- > 0;
    });
    return rows;
}

// A row for each, but one for the assertions of a file, `2 existing assertions changed or removed`,
// where the first of them stood.
std::string shown(std::vector<guards::Loosening> rows, std::string_view record, std::size_t most) {
    constexpr std::string_view kAssertion = "existing assertion";
    std::unordered_map<std::string, std::size_t> assertions; // by file and kind
    for (const auto& l : rows) {
        ++assertions[l.file + '\0' + l.what];
    }
    std::erase_if(rows, [&](guards::Loosening& l) {
        if (!l.what.starts_with(kAssertion)) {
            return false;
        }
        const auto count = std::exchange(assertions[l.file + '\0' + l.what], 0);
        l.what = std::format("{} {}{}{}",
                             count,
                             kAssertion,
                             count == 1 ? "" : "s",
                             std::string_view(l.what).substr(kAssertion.size()));
        return count == 0;
    });
    std::string out;
    for (const auto& l : rows | std::views::take(most)) {
        out += l.line == 0 ? std::format("- {}: {}\n", l.file, l.what)
                           : std::format("- {}:{} {}\n", l.file, l.line, l.what);
    }
    if (rows.size() > most) {
        out += std::format("- … and {} more: `git diff -U0 {}` and the untracked files show "
                           "every one\n",
                           rows.size() - most,
                           record.substr(0, 12));
    }
    if (!out.empty()) {
        out.pop_back(); // the last line's end
    }
    return out;
}

} // namespace

asio::awaitable<std::optional<std::vector<guards::Loosening>>>
loosened_since(ProcessShell& shell, fs::path cwd, std::string commit) {
    if (commit.empty()) {
        co_return std::vector<guards::Loosening>{};
    }
    auto out = co_await shell.loosened(commit, cwd);
    if (!out) {
        log::warn("gate check: git diff: {}", out.error());
        co_return std::nullopt;
    }
    const auto fresh = co_await shell.run("cd \"$(git rev-parse --show-toplevel)\" && pwd && "
                                          "git ls-files -z --others --exclude-standard",
                                          cwd);
    if (!fresh || fresh->exit_code != 0) {
        log::warn("gate check: git: {}", fresh ? fresh->output : fresh.error());
        co_return std::nullopt;
    }
    std::string_view listing = fresh->output;
    if (fresh->truncated) {
        // The last name may be cut: only whole ones are read, and the report says the rest.
        listing = listing.substr(0, listing.rfind('\0') + 1);
        out->push_back(unscanned_new_files());
    }
    std::ranges::move(loosened_in_new_files(listing), std::back_inserter(*out));
    co_return std::move(*out);
}

asio::awaitable<std::string> loosened_rows(ProcessShell& shell,
                                           fs::path cwd,
                                           RunStart start,
                                           std::optional<std::vector<guards::Loosening>> before,
                                           std::size_t most) {
    if (!before || start.commit.empty()) {
        co_return std::string{};
    }
    const auto since = start.commit.substr(0, 12);
    const auto baseline = co_await gate_baseline(shell, cwd, std::move(start));
    if (!baseline) { // measured from the start, others' merged work would stand here as the run's
        log::warn("gate check: baseline: {}", baseline.error());
        co_return std::format(
            "Cannot tell what this run changed in the tests since {}: {}", since, baseline.error());
    }
    auto now = co_await loosened_since(shell, cwd, baseline->tree);
    if (!now) {
        co_return std::string{};
    }
    if (baseline->commits) { // what a commit holds and the tree does not is what a PR would say
        auto committed = co_await shell.loosened(baseline->tree, std::move(cwd), "HEAD");
        if (!committed) {
            log::warn("gate check: git diff: {}", committed.error());
            co_return std::string{};
        }
        for (auto& l : beyond(*now, beyond(*before, std::move(*committed)))) {
            l.what += " (in a commit; put back in the working tree only)";
            now->push_back(std::move(l));
        }
    }
    std::erase_if(*now, [&baseline](const guards::Loosening& l) {
        return baseline->unknown.contains(l.file);
    });
    co_return shown(beyond(*before, std::move(*now)), baseline->tree, most);
}

} // namespace lol::app
