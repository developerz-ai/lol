#include "lol/agent/open_work.hpp"

#include "lol/agent/command_log.hpp"
#include "lol/agent/commands.hpp"
#include "lol/agent/files.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <system_error>
#include <utility>

namespace lol::agent {

namespace fs = std::filesystem;

namespace {

// Into `out` the blob id of each path (root-relative, under `top`), by `git hash-object` through
// the shell: the content is read on its pool, never on the agent's strand.
boost::asio::awaitable<void> add_blobs(Shell& shell,
                                       std::span<const std::string_view> paths,
                                       fs::path top,
                                       const LookBudget& budget,
                                       OpenWork& out) {
    for (const auto& batch : hash_object_batches(paths)) {
        if (budget.late()) {
            out.whole = false;
            co_return;
        }
        auto blobs = co_await shell.run(batch.command, top);
        if (blobs && blobs->exit_code == 0 && !blobs->truncated) {
            out.hash = fnv1a(blobs->output, out.hash);
            continue;
        }
        // One path git cannot hash (it went, or is no file) stops its batch: only that batch's
        // paths go one by one, so an edit to the others still counts. What git says about a
        // failure is hashed too.
        for (const auto path : batch.paths) {
            const std::array one{path};
            for (const auto& single : hash_object_batches(one)) {
                if (budget.late()) {
                    out.whole = false;
                    co_return;
                }
                auto blob = co_await shell.run(single.command, top);
                out.hash = fnv1a(blob ? blob->output : blob.error(), fnv1a(path, out.hash));
            }
        }
    }
}

// SubmoduleWork::open.
std::string named(std::span<const Uncommitted> files) {
    constexpr std::size_t kNamed = 8;
    std::string out;
    for (const auto& file : files.first(std::min(files.size(), kNamed))) {
        const bool fresh = file.open == '?' || file.staged == 'A';
        const bool gone = file.open == 'D' || file.staged == 'D';
        out += std::format("{}{}{}",
                           out.empty() ? "" : ", ",
                           fresh  ? "new file "
                           : gone ? "deleted "
                                  : "",
                           one_line(file.path));
    }
    if (files.size() > kNamed) {
        out += std::format(" and {} more", files.size() - kNamed);
    }
    return out;
}

} // namespace

std::vector<Uncommitted> uncommitted_in(std::string_view status) {
    std::vector<Uncommitted> out;
    for (auto end = status.find('\0'); end != std::string_view::npos; end = status.find('\0')) {
        const auto record = status.substr(0, end);
        status.remove_prefix(end + 1);
        if (record.size() < 4) {
            continue;
        }
        out.push_back({.staged = record[0], .open = record[1], .path = record.substr(3)});
        const auto moved = [](char c) { return c == 'R' || c == 'C'; };
        if (moved(record[0]) || moved(record[1])) { // `XY to\0from\0`
            status.remove_prefix(std::min(status.size(), status.find('\0') + 1));
        }
    }
    return out;
}

boost::asio::awaitable<OpenWork>
open_work(Shell& shell, std::vector<Uncommitted> open, fs::path top, LookBudget& budget) {
    OpenWork out{.hash = fnv1a("open")};
    std::vector<std::string_view> files;
    for (const auto& file : open) {
        out.hash = fnv1a(file.path, out.hash);
        const auto path = top / file.path;
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (fs::is_symlink(status)) {
            const auto target = fs::read_symlink(path, ec);
            out.hash = fnv1a(ec ? ec.message() : target.native(), out.hash);
        } else if (fs::is_regular_file(status)) {
            const auto runs = status.permissions() & fs::perms::owner_exec;
            out.hash = mix(static_cast<std::uint64_t>(runs), out.hash);
            const auto size = fs::file_size(path, ec);
            if (!ec && size > budget.bytes) {
                out.whole = false;
                co_return out;
            }
            budget.bytes -= ec ? 0 : size;
            files.push_back(file.path);
        } else if (fs::is_directory(status) && file.open != '?') {
            auto below = co_await submodule_work(shell, path, budget);
            below.path = file.path;
            out.hash = mix(below.hash, out.hash);
            out.whole = out.whole && below.whole;
            out.submodules.push_back(std::move(below));
        }
    }
    co_await add_blobs(shell, files, std::move(top), budget, out);
    co_return out;
}

boost::asio::awaitable<SubmoduleWork>
submodule_work(Shell& shell, fs::path top, LookBudget& budget) {
    SubmoduleWork out;
    if (budget.late()) {
        out.whole = false;
        co_return out;
    }
    // A prefix: no checkout begins here, and git answers for the one around it.
    const auto staged =
        co_await shell.run("test -z \"$(git rev-parse --show-prefix)\" && git rev-parse HEAD && "
                           "git diff --cached --raw -z --no-renames --no-abbrev HEAD",
                           top);
    out.hash = fnv1a(staged ? staged->output : staged.error());
    if (!staged || staged->exit_code != 0) {
        co_return out;
    }
    if (budget.late()) {
        out.whole = false;
        co_return out;
    }
    const auto status = co_await shell.run(std::string(kGitStatus), top);
    if (!status || status->exit_code != 0) {
        out.hash = fnv1a(status ? status->output : status.error(), out.hash);
        co_return out;
    }
    out.commit = staged->output.substr(0, 12);
    auto open = uncommitted_in(status->output);
    out.open = named(open);
    std::erase_if(open, [](const Uncommitted& file) { return file.open == ' '; });
    const auto work = co_await open_work(shell, std::move(open), std::move(top), budget);
    out.hash = mix(work.hash, out.hash);
    out.whole = work.whole && !staged->truncated && !status->truncated;
    co_return out;
}

std::vector<HashBatch> hash_object_batches(std::span<const std::string_view> paths) {
    constexpr std::string_view kHead = "printf '%s\\n'";
    constexpr std::string_view kTail = " | git hash-object --stdin-paths";
    std::vector<HashBatch> out;
    std::string batch;
    std::size_t first = 0; // of the open batch
    const auto close = [&](std::size_t end) {
        if (!batch.empty()) {
            out.push_back(
                {std::move(batch) + std::string(kTail), paths.subspan(first, end - first)});
            batch.clear();
        }
    };
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const auto path = paths[i];
        // --stdin-paths reads lines, drops a carriage return at the end of one, and takes a quote
        // in front for git's own quoting: such a path goes alone.
        if (path.contains('\n') || path.ends_with('\r') || path.starts_with('"')) {
            close(i);
            out.push_back({"git hash-object -- " + shell_quote(path), paths.subspan(i, 1)});
            continue;
        }
        if (!batch.empty() && batch.size() + path.size() + 4 + kTail.size() > kHashBatch) {
            close(i);
        }
        if (batch.empty()) {
            batch = kHead;
            first = i;
        }
        batch += ' ' + shell_quote(path);
    }
    close(paths.size());
    return out;
}

} // namespace lol::agent
