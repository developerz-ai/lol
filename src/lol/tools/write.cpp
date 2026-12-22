// write (contracts § 3): create or replace a whole file, atomically (temp → fsync → rename,
// keeping mode, through symlinks; a hard-linked file is refused). Refuses omission placeholders,
// pasted read prefixes, overwriting a file this agent never read or that changed since, .git/ and
// lockfiles. A scratch-looking file at the repo root goes to tmp/lol/ (hygiene guard).

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/edit_match.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/workers.hpp"

#include <format>
#include <string>
#include <system_error>

namespace lol::tools {

namespace {

// How much of an existing file says its BOM, line endings and whether it carries read prefixes.
constexpr std::size_t kConventionBytes = 64UZ * 1024;

// What a write left, for the strand to record.
struct WriteDone {
    Written written;
    std::size_t lines = 0;
};

// The write under the path's lock, judged on `seen` (the strand's snapshot): for the blocking
// pool, it touches no AgentState.
std::expected<WriteDone, std::string> write_locked(PathLocks& locks,
                                                   const std::filesystem::path& scratch,
                                                   const std::filesystem::path& path,
                                                   const std::filesystem::path& parent,
                                                   std::string content,
                                                   const std::optional<FileState::Seen>& seen,
                                                   const std::stop_token& stop) {
    const auto guard = locks.lock(path);
    // A call cancelled while it waited for the lock (Esc during a codemod) writes nothing.
    if (stop.stop_requested()) {
        return std::unexpected(std::format("cancelled; {} was not written", path.string()));
    }
    std::error_code ec;
    const auto stamp = stamp_of(path); // taken first: a save from here on is noticed
    const bool exists = std::filesystem::exists(path, ec);
    std::string old;
    if (exists) {
        if (!std::filesystem::is_regular_file(path, ec)) {
            return std::unexpected(
                std::format("{} exists and is not a regular file", path.string()));
        }
        if (!seen) {
            return std::unexpected(std::format("{} exists and you have not read it; read it first "
                                               "(a blind write would discard its content), or use "
                                               "edit",
                                               path.string()));
        }
        auto now = digest_file(path);
        if (!now) {
            return std::unexpected(now.error());
        }
        if (auto current = fresh(path, *seen, now->hash); !current) {
            return std::unexpected(current.error());
        }
        if (!seen->whole) {
            return std::unexpected(
                std::format("{}: you have edited it, but never read all of it as "
                            "it is now; read it first (a blind write would "
                            "discard what you have not seen), or use edit",
                            path.string()));
        }
        // Its conventions and its own read prefixes are judged on its head: a big file is never
        // loaded for that.
        auto file = MappedFile::open(path);
        if (!file) {
            return std::unexpected(file.error());
        }
        auto head = head_of(*file, kConventionBytes);
        if (!head) {
            return std::unexpected(head.error());
        }
        old = std::move(*head);
    }
    // Three numbers in a row in a file that has none, or a line of this very file with its number.
    const auto row = edit::pasted_read_prefix(old) == 0 ? edit::pasted_read_prefix(content) : 0;
    if (const auto line = row != 0 ? row : edit::pasted_line_of(content, old); line != 0) {
        return std::unexpected(std::format(
            "{}: lines from {} carry the read tool's `N: ` prefix; strip the line numbers",
            path.string(),
            line));
    }
    if (exists) {
        const auto before = edit::conventions_of(old);
        if (before.crlf && !content.contains('\r')) {
            content = edit::with_endings(content, true);
        }
        if (before.bom && !content.starts_with("\xEF\xBB\xBF")) {
            content.insert(0, "\xEF\xBB\xBF"); // the model never reproduces an invisible BOM
        }
    }
    std::filesystem::create_directories(parent, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", parent.string(), ec.message()));
    }
    auto written =
        replace_one(FileBatch::journals(scratch), path, ByteSource{.bytes = content}, {}, stamp);
    if (!written) {
        return std::unexpected(written.error());
    }
    return WriteDone{.written = std::move(*written), .lines = edit::count_lines(content)};
}

boost::asio::awaitable<ToolResult> run_write(const Args& args, Ctx& ctx) {
    auto path = ctx.resolve(args.at("path").as_string());
    std::string content(args.at("content").as_string());
    std::string note;
    // Asked for a second time, the path is meant: the guard redirects it once.
    auto r = ctx.agent.redirected.contains(path)
                 ? std::nullopt
                 : guards::redirect_write(path, {.repo_root = ctx.repo_root, .cwd = ctx.cwd});
    const auto asked = path;
    if (r) {
        note = std::format(
            "\n{}; if the user wants it there, write it to {} again", r->note, path.string());
        path = std::move(r->path);
    }
    if (auto refused = edit::refuse_path(path)) {
        co_return fail(std::move(*refused));
    }
    // Where the bytes land (through a symlink chain): its parent is the one to create.
    const auto target = write_target(path);
    if (!target) {
        co_return fail(target.error());
    }
    if (ctx.may_write) {
        for (const auto& each : edit::write_targets(path)) {
            if (auto allowed = ctx.may_write(each); !allowed) {
                co_return fail(allowed.error());
            }
        }
    }
    if (const auto line = edit::omission_placeholder(content); line != 0) {
        co_return fail(std::format(
            "{}: line {} is an omission placeholder (\"... rest of code\"); write the complete "
            "content, or use edit to change part of the file",
            path.string(),
            line));
    }

    // The locked part runs on the blocking pool: a path lock may be held there for minutes (a
    // codemod), and the agent's strand must never wait on it.
    auto work = [&locks = ctx.services.locks,
                 scratch = ctx.scratch_dir,
                 path,
                 parent = target->parent_path(),
                 content = std::move(content),
                 seen = ctx.agent.files.seen_as(path)](const std::stop_token& stop) mutable {
        return write_locked(locks, scratch, path, parent, std::move(content), seen, stop);
    };
    auto done = co_await offload(ctx.services.blocking, std::move(work));
    if (!done) {
        co_return fail(done.error());
    }
    record_write(ctx.agent, path, done->written);
    if (r) {
        ctx.agent.redirected.insert(asked); // the note above has said so by now, and only now
    }
    co_return ok(std::format("wrote {} lines to {}{}", done->lines, path.string(), note));
}

} // namespace

Tool write_tool() {
    return Tool{
        .name = "write",
        .description =
            "Create a file, or replace one you have read, with its complete content. For a "
            "partial change use edit.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "content": {"type": "string"}
            },
            "required": ["path", "content"]
        })json"),
        .run = run_write,
    };
}

} // namespace lol::tools
