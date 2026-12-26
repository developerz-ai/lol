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

constexpr std::size_t kLargest = std::size_t{1} << 20U; // of a source file; data is skipped

// What the file `name` holds, scanned as a diff that adds it; nothing for data.
ProcessShell::Scan scan_as_new(const fs::path& top, std::string_view name) {
    std::error_code ec;
    if (name.empty() || !fs::is_regular_file(fs::symlink_status(top / name, ec))) {
        return {};
    }
    const auto text = tools::read_file(top / name, kLargest);
    if (!text || text->empty() || text->contains('\0')) {
        return {};
    }
    std::string_view body = *text;
    if (body.ends_with('\n')) {
        body.remove_suffix(1);
    }
    auto diff = std::format("diff --git a/{0} b/{0}\n--- /dev/null\n+++ b/{0}\n@@ -0,0 +1,{1} @@\n",
                            name,
                            std::ranges::count(body, '\n') + 1);
    for (const auto line : std::views::split(body, '\n')) {
        diff += std::format("+{}\n", std::string_view{line});
    }
    guards::LooseningScanner scanner;
    scanner.feed(diff);
    ProcessShell::Scan out{.rows = scanner.finish()};
    out.floors = scanner.floors();
    return out;
}

// The coverage floors the user had set without committing them, as the run left them: against the
// commit, a floor of theirs that it lowered can read as raised, or as not touched at all.
void tell_floors(const std::vector<guards::FloorMove>& before,
                 const fs::path& top,
                 std::vector<guards::Loosening>& rows) {
    for (const auto& had : before) {
        if (!had.now) {
            continue; // they took it out
        }
        const auto theirs = *had.now;
        const auto left = scan_as_new(top, had.file).floors;
        const guards::FloorMove* now = nullptr; // the nearest one under that key
        const auto off = [&had](const guards::FloorMove& f) {
            return f.line > had.line ? f.line - had.line : had.line - f.line;
        };
        for (const auto& floor : left) {
            if (floor.key == had.key && (now == nullptr || off(floor) < off(*now))) {
                now = &floor;
            }
        }
        std::erase_if(rows, [&](const guards::Loosening& l) { // told against the commit
            return l.file == had.file && l.what.starts_with("coverage floor") &&
                   l.what.contains("(" + had.key + " ") && (now == nullptr || l.line == now->line);
        });
        const auto is = now == nullptr ? std::nullopt : now->now;
        if (!is) {
            rows.push_back({.file = had.file,
                            .line = had.line,
                            .what = std::format("coverage floor removed ({} {})", had.key, theirs),
                            .text = {}});
        } else if (*is < theirs) {
            rows.push_back(
                {.file = had.file,
                 .line = now->line,
                 .what = std::format("coverage floor lowered ({} {} → {})", had.key, theirs, *is),
                 .text = {}});
        }
    }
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

asio::awaitable<std::optional<Loosened>>
loosened_since(ProcessShell& shell, fs::path cwd, std::string commit) {
    if (commit.empty()) {
        co_return Loosened{};
    }
    auto tracked = co_await shell.loosened(commit, cwd);
    if (!tracked) {
        log::warn("gate check: git diff: {}", tracked.error());
        co_return std::nullopt;
    }
    Loosened out{.rows = std::move(tracked->rows), .floors = std::move(tracked->floors)};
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
        out.rows.push_back(unscanned_new_files());
    }
    // The checkout's root on a line, then the names of the new files, each ended by a NUL.
    const auto eol = std::min(listing.find('\n'), listing.size());
    out.top = listing.substr(0, eol);
    listing.remove_prefix(std::min(eol + 1, listing.size()));
    for (const auto name : std::views::split(listing, '\0')) {
        auto added = scan_as_new(out.top, std::string_view{name});
        std::ranges::move(added.rows, std::back_inserter(out.rows));
        std::ranges::move(added.floors, std::back_inserter(out.floors));
    }
    co_return out;
}

asio::awaitable<std::string> loosened_rows(ProcessShell& shell,
                                           fs::path cwd,
                                           RunStart start,
                                           std::optional<Loosened> before,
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
        for (auto& l : beyond(now->rows, beyond(before->rows, std::move(committed->rows)))) {
            l.what += " (in a commit; put back in the working tree only)";
            now->rows.push_back(std::move(l));
        }
    }
    auto rows = beyond(before->rows, std::move(now->rows));
    tell_floors(before->floors, now->top, rows);
    std::erase_if(rows, [&baseline](const guards::Loosening& l) {
        return baseline->unknown.contains(l.file);
    });
    co_return shown(std::move(rows), baseline->tree, most);
}

namespace {

// How much a row says that something is not checked any more, the most first.
int rank(std::string_view what) {
    if (what.ends_with(guards::kInNewTest)) {
        return 4; // nothing that was checked before is off
    }
    for (const std::string_view off : {"test skipped", "test ignored", "test marked", "tests "}) {
        if (what.starts_with(off)) {
            return 0;
        }
    }
    return what.contains("existing assertion") ? 3 : what.starts_with("existing test") ? 2 : 1;
}

} // namespace

std::string by_file(std::string_view rows, std::size_t most) {
    struct Kind {
        std::string_view what;
        std::string_view line; // `:5`, of the first; empty for a whole file
        std::size_t places = 1;
    };

    struct File {
        std::string_view name;
        std::vector<Kind> kinds{};
    };

    std::vector<File> files;
    std::unordered_map<std::string_view, std::size_t> at; // in `files`
    std::string rest; // how many more there are, or why nobody knows
    for (const auto part : std::views::split(rows, '\n')) {
        const std::string_view row(part);
        // `- file:12 what`: up to the last colon with a number and a blank behind it, as a name may
        // hold both; `- new files: what` has none: up to the first with a blank.
        auto colon = row.npos;
        auto blank = row.npos;
        for (auto next = row.find(':'); next != row.npos; next = row.find(':', next + 1)) {
            const auto end = row.find_first_not_of("0123456789", next + 1);
            const bool number = end != next + 1;
            if (end != row.npos && row[end] == ' ' && (number || colon == row.npos)) {
                colon = next;
                blank = end;
            }
        }
        if (!row.starts_with("- ") || row.starts_with("- …") || colon == row.npos) {
            rest += (rest.empty() ? "" : "\n") + std::string(row);
            continue;
        }
        const auto [found, fresh] = at.try_emplace(row.substr(2, colon - 2), files.size());
        if (fresh) {
            files.push_back({.name = found->first});
        }
        auto& kinds = files[found->second].kinds;
        const auto what = row.substr(blank + 1);
        if (const auto same = std::ranges::find(kinds, what, &Kind::what); same != kinds.end()) {
            ++same->places;
        } else {
            const auto line = row.substr(colon, blank - colon);
            kinds.push_back({.what = what, .line = line.size() > 1 ? line : ""});
        }
    }
    const auto worst = [](const Kind& kind) { return rank(kind.what); };
    for (auto& file : files) {
        std::ranges::stable_sort(file.kinds, {}, worst);
    }
    std::ranges::stable_sort(files, {}, [&](const File& f) { return worst(f.kinds.front()); });
    if (files.size() > most) {
        rest = std::format("- … and {} more file{}{}{}",
                           files.size() - most,
                           files.size() - most == 1 ? "" : "s",
                           rest.empty() ? "" : "\n",
                           rest);
        files.resize(most);
    }
    std::string out;
    for (const auto& file : files) {
        const auto line = file.kinds.front().line;
        out +=
            std::format("{}- {}{}", out.empty() ? "" : "\n", file.name, line.empty() ? ":" : line);
        for (std::size_t i = 0; i < file.kinds.size(); ++i) {
            const auto& [what, _, places] = file.kinds[i];
            out += std::format("{}{}{}",
                               i == 0 ? " " : "; ",
                               what,
                               places == 1 ? "" : std::format(", {} places", places));
        }
    }
    return out + (out.empty() || rest.empty() ? "" : "\n") + rest;
}

} // namespace lol::app
