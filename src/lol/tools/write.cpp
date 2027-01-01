// write (contracts § 3): create or replace a whole file, atomically (temp → fsync → rename,
// keeping mode, through symlinks; a hard-linked file is refused). Refuses omission placeholders,
// pasted read prefixes, .git/ and lockfiles. A file of which this agent has not read every line as
// it is now is replaced only when git has its very bytes at HEAD; else the refusal carries what the
// agent has not seen, and the next try goes through once that was all. A scratch-looking file at
// the repo root goes to tmp/lol/ (hygiene guard).

#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"
#include "lol/guards/shell.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/edit_match.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/keys.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools {

namespace {

// How much of an existing file says its BOM, line endings and whether it carries read prefixes.
constexpr std::size_t kConventionBytes = 64UZ * 1024;

// A larger file is never looked up at HEAD: it is read before it is replaced.
constexpr std::size_t kMostAtHead = 16UZ * 1024 * 1024;
constexpr std::chrono::milliseconds kGitDeadline{30'000};

// What a write left, for the strand to record.
struct WriteDone {
    Written written{};
    std::size_t lines = 0;
    // Nothing was written, since the agent has not read the file as it is: why, and from which line
    // on it has not.
    std::string unread{};
    std::int64_t unread_from = 1;
};

struct AtHead {
    std::uint64_t hash = 0;
    std::size_t lines = 0;
};

// The bytes `git checkout HEAD -- <path>` would write. Compared with the file, they say more than
// `git status`, which goes by the index: a changed file can be marked as unchanged there, and a
// filter can drop what it holds. nullopt: HEAD has no such file, or git cannot say.
boost::asio::awaitable<std::optional<AtHead>> at_head(std::filesystem::path path, const Ctx& ctx) {
    if (search::enclosing_repo(path.parent_path()).empty()) {
        co_return std::nullopt;
    }
    // A file kept in LFS stays its pointer: nothing is downloaded for this.
    auto env = child_environment({.strip = ctx.services.secret_env,
                                  .set = {"GIT_LFS_SKIP_SMUDGE=1", "GIT_OPTIONAL_LOCKS=0"}});
    std::vector<std::string> argv{
        "git", "cat-file", "--filters", "HEAD:./" + path.filename().string()};
    SpawnSpec spec{.argv = std::move(argv),
                   .cwd = path.parent_path(),
                   .env = std::move(env),
                   .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}};
    const auto run =
        co_await run_command(std::move(spec), ctx.services.known(), kMostAtHead, kGitDeadline);
    if (!run || run->exit_code != 0 || run->truncated) {
        co_return std::nullopt;
    }
    co_return AtHead{.hash = hash_bytes(run->out), .lines = edit::count_lines(run->out)};
}

// The command that brings back what `path` had at HEAD, for a shell in `cwd`. No `git checkout
// HEAD`, which also takes what is staged of it, and that may be nowhere else.
std::string brings_back(const std::filesystem::path& path, const std::filesystem::path& cwd) {
    // To git a name is a pattern: of a file called `*.txt` it would bring back every other one.
    const auto named = [](std::string name) {
        const bool is_pattern = name.find_first_of("*?[\\") != std::string::npos || name[0] == ':';
        return guards::shell_word(is_pattern ? ":(literal)" + name : name);
    };
    if (search::enclosing_repo(cwd) == search::enclosing_repo(path.parent_path())) {
        return std::format("git restore -s HEAD -- {}", named(search::display_path(path, cwd)));
    }
    return std::format("git -C {} restore -s HEAD -- {}",
                       guards::shell_word(path.parent_path().string()),
                       named(path.filename().string()));
}

// The refusal of a write over what the agent has not read, from line `from` on. The text comes with
// it and counts as read, as if it had asked: the next try is then the write, not a read.
boost::asio::awaitable<ToolResult>
unread(std::string why, std::int64_t from, const std::filesystem::path& path, Ctx& ctx) {
    const Args args{{"path", path.string()}, {"offset", from}};
    auto page = co_await read_tool().run(args, ctx);
    const auto seen = ctx.agent.files.seen_as(path);
    // no text of it was shown
    if (page.is_error || page.image || page.forget_on_spill.empty() || !seen) {
        co_return fail(std::format(
            "{}; read it first (a blind write would discard its content), or use edit", why));
    }
    if (seen->whole) {
        ctx.agent.files.outlive_once(path);
    }
    const std::string_view what = from == 1 ? "Its text" : "The rest of it";
    const auto next =
        seen->whole ? std::format("{} is below and counts as read: write again, or use edit", what)
        : seen->cut != 0 // reading on would end here again
            ? std::format("Line {} is longer than read shows: change the file with edit, or move "
                          "it to tmp/lol/kept/ first if all of it is to go",
                          seen->cut)
            : std::format("A part of {} is below: read the rest first, from offset={} on, or use "
                          "edit",
                          from == 1 ? "its text" : "the rest",
                          seen->unseen);
    page.is_error = true;
    page.content =
        std::format("{}. Nothing was written, since that would discard what you have not "
                    "seen. {}.\n{}",
                    why,
                    next,
                    page.content);
    co_return page;
}

// An error where `content` would lose a key of the file it replaces that the model does not know:
// `read` shows none that goes over a line break, and in a history restored from lol.db a mark of
// the scrubber stands for each, so with a mark in the text all of them have to be in it. The file
// is asked, and no note of what was read: that is gone with a page that was spilled. `kept`: git
// has the file as it is, so nothing is lost but to a mark.
std::expected<void, std::string> keeps_keys(const MappedFile& file,
                                            std::string_view content,
                                            const config::Scrubber* known,
                                            bool kept) {
    constexpr std::size_t kAhead = 4UZ * 1024 * 1024;
    const auto mark = config::mark_in(content);
    if (mark.empty() && kept) {
        return {};
    }
    const auto lost = [&file, mark] {
        return std::unexpected(
            mark.empty()
                ? std::format("{}: it has a key over several lines, which read does not show and "
                              "your text does not have, or not as often; nothing was written: "
                              "change the other lines with edit (if the key is to go, delete the "
                              "file first)",
                              file.path().string())
                : std::format("{}: {} in your text stands for a key, and this write would put it "
                              "in the key's place; nothing was written: change the other lines "
                              "with edit (if the key is to go, delete the file first)",
                              file.path().string(),
                              mark));
    };
    Keys keys(file, known, kAhead);
    // What it may hold of keys is what the text has room for, and a little for those that share
    // letters in it.
    constexpr std::size_t kShared = 64UZ * 1024;
    std::string text; // `content` with `\n` for each line end, as the keys below
    std::map<std::string, std::size_t> needed; // the keys it must have, and how often
    std::size_t bytes = 0;                     // in them
    for (std::uint64_t from = 0;;) {
        const auto found = keys.next(from, Keys::kEnd);
        if (!found) {
            return std::unexpected(found.error());
        }
        const auto& key = *found;
        if (!key) {
            break;
        }
        from = key->end;
        if (mark.empty() && !key->broken) {
            continue;
        }
        const auto as_it_is = file.copy(key->begin, key->end - key->begin);
        if (!as_it_is) {
            return std::unexpected(as_it_is.error());
        }
        if (needed.empty()) {
            text = edit::with_endings(content, false);
        }
        const auto [one, is_new] = needed.try_emplace(edit::with_endings(*as_it_is, false));
        ++one->second;
        if (is_new) {
            bytes += one->first.size();
            // The first one is looked for at once: where the text has none, as with a mark in its
            // place, the rest of the file need not be searched.
            if (bytes > text.size() + kShared ||
                (needed.size() == 1 && !config::holds_each(text, needed))) {
                return lost();
            }
        }
    }
    if (!config::holds_each(text, needed)) {
        return lost();
    }
    return {};
}

// The write under the path's lock, judged on `seen` (the strand's snapshot): for the blocking
// pool, it touches no AgentState.
std::expected<WriteDone, std::string> write_locked(PathLocks& locks,
                                                   const std::filesystem::path& scratch,
                                                   const std::filesystem::path& path,
                                                   const std::filesystem::path& parent,
                                                   std::string content,
                                                   const std::optional<FileState::Seen>& seen,
                                                   const std::optional<AtHead>& at_head,
                                                   const config::Scrubber* known,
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
        const auto file = MappedFile::open(path);
        if (!file) {
            return std::unexpected(file.error());
        }
        auto now = digest_file(path);
        if (!now) {
            return std::unexpected(now.error());
        }
        // Looked up only where not all of the file was read.
        const bool committed = at_head && at_head->hash == now->hash;
        if (auto safe = keeps_keys(*file, content, known, committed); !safe) {
            return std::unexpected(std::move(safe.error()));
        }
        if (!seen && !committed) {
            return WriteDone{.unread =
                                 std::format("{} exists and you have not read it", path.string())};
        }
        if (seen && !committed) {
            if (auto current = fresh(path, *seen, now->hash); !current) {
                auto why = std::move(current.error());
                why.resize(std::min(why.size(), why.rfind("; read it again")));
                return WriteDone{.unread = std::move(why)};
            }
            if (!seen->whole) {
                return WriteDone{
                    .unread = std::format("{}: you do not have all of it as it is now in view",
                                          path.string()),
                    .unread_from = seen->unseen};
            }
        }
        // Its conventions and its own read prefixes are judged on its head: a big file is never
        // loaded for that.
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

    const auto seen = ctx.agent.files.seen_as(path);
    std::optional<AtHead> committed;
    std::error_code ec;
    if (!(seen && seen->whole) && std::filesystem::is_regular_file(*target, ec)) {
        committed = co_await at_head(*target, ctx);
    }

    // The locked part runs on the blocking pool: a path lock may be held there for minutes (a
    // codemod), and the agent's strand must never wait on it.
    auto work = [&locks = ctx.services.locks,
                 scratch = ctx.scratch_dir,
                 path,
                 parent = target->parent_path(),
                 content = std::move(content),
                 seen,
                 committed,
                 known = ctx.services.known()](const std::stop_token& stop) mutable {
        return write_locked(
            locks, scratch, path, parent, std::move(content), seen, committed, known, stop);
    };
    auto done = co_await offload(ctx.services.blocking, std::move(work));
    if (!done) {
        co_return fail(done.error());
    }
    if (!done->unread.empty()) {
        co_return co_await unread(std::move(done->unread), done->unread_from, path, ctx);
    }
    record_write(ctx.agent, path, done->written, ctx.call_id);
    if (committed) {
        note += std::format("\n[you had not read {}: {} lines are gone, just as git has them; `{}` "
                            "brings them back]",
                            seen ? "all of it" : "it",
                            committed->lines,
                            brings_back(*target, ctx.cwd));
    }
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
