#include "lol/agent/tree_audit.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/user_work.hpp"

#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace lol::agent {

namespace asio = boost::asio;
namespace fs = std::filesystem;

namespace {

constexpr std::string_view kEnd = " \r\n"; // of a one-line command output

// Splits NUL-terminated fields (git -z output).
std::vector<std::string_view> nul_fields(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        auto field = text.substr(0, text.find('\0'));
        text.remove_prefix(std::min(text.size(), field.size() + 1));
        out.push_back(field);
    }
    return out;
}

// Paths committed between two HEADs (git diff --name-only -z).
asio::awaitable<std::vector<std::string>>
committed_between(Shell& shell, const TreeState& before, const TreeState& after) {
    std::vector<std::string> out;
    if (after.head.empty() || before.head == after.head) {
        co_return out;
    }
    auto from = before.head;
    if (from.empty()) {
        // The worker made the repo's first commit: everything in it is new. The empty tree's id
        // depends on the object format, so git names it.
        auto empty = co_await shell.run("git hash-object -t tree /dev/null", after.top);
        if (!empty || empty->exit_code != 0) {
            co_return out;
        }
        from = std::string(trim_chars(empty->output, kEnd));
    }
    // --no-renames: a rename out of an unowned path shows both its sides.
    auto r = co_await shell.run(
        std::format("git diff --no-renames --name-only -z {} {}", from, after.head), after.top);
    if (r && r->exit_code == 0) {
        for (auto f : nul_fields(r->output)) {
            if (!f.empty()) {
                out.emplace_back(f);
            }
        }
    }
    co_return out;
}

} // namespace

asio::awaitable<TreeState> tree_state(Shell& shell, fs::path cwd) {
    TreeState out;
    // Porcelain paths are relative to the checkout's root, wherever the member runs from.
    auto top = co_await shell.run("git rev-parse --show-toplevel", cwd);
    if (top && top->output.ends_with('\n')) {
        top->output.pop_back(); // git's own; a name may end in a blank
    }
    out.top = top && top->exit_code == 0 ? fs::path(top->output) : cwd;
    auto head = co_await shell.run("git rev-parse --verify -q HEAD", out.top);
    out.head =
        head && head->exit_code == 0 ? std::string(trim_chars(head->output, kEnd)) : std::string{};
    // -z: raw pathnames (no quoting of tabs or non-ASCII); a rename or copy, flagged in either
    // column, is `XY to\0from\0`, and both sides count.
    auto r = co_await shell.run("git status --porcelain -z --untracked-files=all", out.top);
    if (!r || r->exit_code != 0) {
        co_return out;
    }
    const OwnOutput own; // it grows as lol prints: nobody's change
    const auto fields = nul_fields(r->output);
    std::set<std::string_view> apart; // the staged version is not the one in the tree
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto record = fields[i];
        if (record.size() < 4) {
            continue;
        }
        std::vector<std::string_view> paths{record.substr(3)};
        if (!std::string_view(" ?!").contains(record[0]) && record[1] != ' ') {
            apart.insert(paths.front());
        }
        if (std::string_view(" ?").contains(record[0])) {
            out.unstaged.emplace(paths.front());
        }
        const bool moved =
            record[0] == 'R' || record[0] == 'C' || record[1] == 'R' || record[1] == 'C';
        if (moved && i + 1 < fields.size()) {
            paths.push_back(fields[++i]);
        }
        for (auto path : paths) {
            if (!own.holds(out.top / path)) {
                out.files.emplace(path, entry_fingerprint(out.top / path));
            }
        }
    }
    if (!apart.empty()) {
        const auto index =
            co_await shell.run("git diff --cached --raw --no-abbrev --no-renames -z", out.top);
        const auto entries = nul_fields(index ? index->output : std::string_view{});
        for (std::size_t n = 1; n < entries.size(); n += 2) { // what is staged, then the path
            if (apart.contains(entries[n])) {
                out.staged.emplace(entries[n], entries[n - 1]);
            }
        }
    }
    co_return out;
}

asio::awaitable<Changes> changes_between(Shell& shell,
                                         const Ownership& ownership,
                                         std::string agent,
                                         bool claims,
                                         const TreeState& before,
                                         const TreeState& after,
                                         std::uint64_t since) {
    // A path dirty before counts when its content changed; one that became clean counts too, and so
    // do commits. One that still holds the same bytes changed nothing: main committed it (it owns
    // git), whatever HEAD did meanwhile.
    const auto same_bytes = [&](std::string_view p) {
        const auto was = before.files.find(p);
        return was != before.files.end() &&
               was->second == entry_fingerprint(after.top / std::string(p));
    };
    std::set<std::string, std::less<>> changed;
    for (const auto& [p, hash] : after.files) {
        const auto was = before.files.find(p);
        if (was == before.files.end() || was->second != hash) {
            changed.insert(p);
        }
    }
    for (const auto& [p, entry] : after.staged) { // `git apply --cached` leaves the tree alone
        const auto was = before.staged.find(p);
        if (was == before.staged.end() || was->second != entry) {
            changed.insert(p);
        }
    }
    for (const auto& [p, hash] : before.files) {
        if (!after.files.contains(p) && !same_bytes(p)) {
            changed.insert(p);
        }
    }
    const auto committed = co_await committed_between(shell, before, after);
    for (const auto& p : committed) {
        if (!same_bytes(p)) {
            changed.insert(p);
        }
    }
    for (const auto& [p, entry] : before.staged) { // unstaged, and nobody committed it
        if (!after.staged.contains(p) && (!after.files.contains(p) || after.unstaged.contains(p)) &&
            !std::ranges::contains(committed, p)) {
            changed.insert(p);
        }
    }
    // What another agent's edit left and is there no more, also where git has nothing to list:
    // after `git checkout` the file is as it was committed.
    const auto root = fs::weakly_canonical(ownership.root());
    const auto top = fs::weakly_canonical(after.top);
    for (const auto& [rel, left] : ownership.left_by_others(agent, since)) {
        const auto p = (root / rel).lexically_relative(top).generic_string();
        const bool elsewhere = p.starts_with("..") || p.starts_with(".claude/worktrees/");
        if (!elsewhere && !changed.contains(p) && !std::ranges::contains(committed, p) &&
            left != entry_fingerprint(top / p)) {
            changed.insert(p);
        }
    }
    Changes out;
    for (const auto& p : changed) {
        const auto abs = after.top / p;
        // Another agent's edit tool was the last to write it during this run. While it holds the
        // bytes that edit left it is theirs, also when they have ended since and the path is this
        // one's now. Changed since (a formatter, `git checkout`): whoever ran that, this one, and
        // never as its own work, or nobody hears that the edit is gone.
        const auto w = ownership.last_write(abs, since);
        const bool theirs = w && w->agent != agent;
        if (theirs && w->landed == entry_fingerprint(abs)) {
            continue;
        }
        // The live claim decides, as it did for each write: aliases resolve the same way.
        if (!theirs && claims && ownership.check_write(agent, abs)) {
            out.inside.push_back(p);
        } else {
            auto owner = ownership.owner_of(abs);
            if (!owner || *owner == agent) { // nobody else holds it: whose edit it was, but main's,
                owner.reset();               // which reads the report anyway
                if (theirs && w->agent != "main") {
                    owner = w->agent;
                }
            }
            out.outside.push_back({.path = p, .owner = std::move(owner)});
        }
    }
    co_return out;
}

} // namespace lol::agent
