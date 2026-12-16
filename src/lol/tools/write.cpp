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
#include "lol/tools/undo.hpp"

#include <format>
#include <optional>
#include <string>
#include <system_error>

namespace lol::tools {

namespace {

boost::asio::awaitable<ToolResult> run_write(const Args& args, Ctx& ctx) {
    auto path = ctx.resolve(args.at("path").as_string());
    std::string content(args.at("content").as_string());
    if (content.size() > kMaxEditableBytes) {
        co_return fail(std::format("content is {} bytes; write refuses files over {} bytes",
                                   content.size(),
                                   kMaxEditableBytes));
    }
    std::string note;
    if (auto r = guards::redirect_write(path, {.repo_root = ctx.repo_root, .cwd = ctx.cwd})) {
        note = std::format("\n{}", r->note);
        path = r->path;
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

    const auto guard = ctx.services.locks.lock(path);
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    std::string old;
    if (exists) {
        if (!std::filesystem::is_regular_file(path, ec)) {
            co_return fail(std::format("{} exists and is not a regular file", path.string()));
        }
        if (!ctx.agent.files.seen(path)) {
            co_return fail(std::format("{} exists and you have not read it; read it first (a blind "
                                       "write would discard its "
                                       "content), or use edit",
                                       path.string()));
        }
        if (auto fresh = ctx.agent.files.check_fresh(path); !fresh) {
            co_return fail(fresh.error());
        }
        auto current = read_file(path, kMaxReadBytes);
        if (!current) {
            co_return fail(current.error());
        }
        old = std::move(*current);
    }
    if (const auto line = edit::pasted_read_prefix(content);
        line != 0 && edit::pasted_read_prefix(old) == 0) {
        co_return fail(std::format(
            "{}: lines from {} carry the read tool's `N: ` prefix; strip the line numbers",
            path.string(),
            line));
    }
    if (exists) {
        const edit::Normalized before(old);
        if (before.conventions().crlf && !content.contains('\r')) {
            content = edit::with_endings(content, true);
        }
        if (before.conventions().bom && !content.starts_with("\xEF\xBB\xBF")) {
            content.insert(0, "\xEF\xBB\xBF"); // the model never reproduces an invisible BOM
        }
    }
    std::filesystem::create_directories(target->parent_path(), ec);
    if (ec) {
        co_return fail(std::format("{}: {}", target->parent_path().string(), ec.message()));
    }
    const UndoNote undo(ctx, path, exists ? std::optional<std::string_view>{old} : std::nullopt);
    if (auto w = write_atomic(path, content); !w) {
        co_return fail(w.error());
    }
    if (const auto line = undo.written(content); !line.empty()) {
        note += "\n" + line;
    }
    ctx.agent.files.record(path, content, FileOp::write);
    co_return ok(
        std::format("wrote {} lines to {}{}", edit::count_lines(content), path.string(), note));
}

} // namespace

Tool write_tool() {
    return Tool{
        .name = "write",
        .description =
            "Create a file, or replace one completely (read it first). Writes atomically, keeps "
            "the file's mode, BOM and line endings, creates parent directories. Write the whole "
            "content: placeholders like \"// ... rest of code\" are refused. For a partial change "
            "use edit. Scratch files belong in tmp/lol/, not the repo root.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "path": {"type": "string", "description": "file to write, absolute or relative to the cwd"},
                "content": {"type": "string", "description": "the complete file content"}
            },
            "required": ["path", "content"]
        })json"),
        .run = run_write,
    };
}

} // namespace lol::tools
