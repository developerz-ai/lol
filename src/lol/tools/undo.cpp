// undo (contracts § 3, § 12): restores files to before the last steps that edited them, from the
// copies edit and write keep.

#include "lol/tools/undo.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <charconv>
#include <format>
#include <limits>
#include <set>
#include <system_error>
#include <utility>

namespace lol::tools {

namespace fs = std::filesystem;

namespace {

std::string text_at(const boost::json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr && v->is_string() ? std::string(v->get_string()) : std::string{};
}

boost::asio::awaitable<ToolResult> run_undo(const Args& args, Ctx& ctx) {
    const std::int64_t steps = args.contains("steps") ? args.at("steps").as_int64() : 1;
    if (steps < 1 || steps > std::numeric_limits<int>::max()) {
        co_return fail(
            std::format("undo: steps must be between 1 and {}", std::numeric_limits<int>::max()));
    }
    auto* snapshots = ctx.services.snapshots;
    if (snapshots == nullptr) {
        co_return fail("undo is not available: this session keeps no snapshots");
    }
    auto restored = snapshots->restore(static_cast<int>(steps), ctx.agent.name);
    if (!restored) {
        co_return fail(std::format("undo failed: {}", restored.error()));
    }
    if (restored->empty()) {
        co_return ok("restored 0 files: you have no edit to undo");
    }
    std::string out = std::format("restored {} files:", restored->size());
    for (const auto& p : *restored) {
        out += std::format("\n- {}", p.string());
        ctx.agent.files.forget(p); // changed under the agent: it must read again before editing
    }
    co_return ok(std::move(out));
}

} // namespace

FileSnapshots::FileSnapshots(fs::path dir, PathLocks& locks) : dir_(std::move(dir)), locks_(locks) {
    std::error_code ec;
    for (const auto& file : fs::directory_iterator(dir_, ec)) {
        if (file.path().extension() != ".json") {
            continue;
        }
        Entry e;
        const auto stem = file.path().stem().string();
        const auto [end, bad] = std::from_chars(stem.data(), stem.data() + stem.size(), e.id);
        const auto text = read_file(file.path(), kMaxEditableBytes);
        if (bad != std::errc{} || end != stem.data() + stem.size() || !text) {
            continue; // not ours, or unreadable: that one step cannot be undone
        }
        boost::system::error_code parse_error;
        const auto json = boost::json::parse(*text, parse_error);
        const auto* o = parse_error ? nullptr : json.if_object();
        if (o == nullptr || text_at(*o, "path").empty()) {
            continue; // cut by a crash
        }
        e.agent = text_at(*o, "agent");
        e.step = text_at(*o, "step");
        e.path = text_at(*o, "path");
        if (const auto* mode = o->if_contains("mode"); mode != nullptr && mode->is_int64()) {
            e.existed = true;
            e.mode = static_cast<unsigned>(mode->get_int64());
        }
        next_ = std::max(next_, e.id + 1);
        entries_.push_back(std::move(e));
    }
    std::ranges::sort(entries_, {}, &Entry::id);
    first_ = next_;
}

fs::path FileSnapshots::bytes_of(const Entry& e) const {
    return dir_ / std::to_string(e.id);
}

fs::path FileSnapshots::record_of(const Entry& e) const {
    return dir_ / std::format("{}.json", e.id);
}

std::expected<void, std::string> FileSnapshots::before_write(std::string_view agent,
                                                             std::uint64_t step,
                                                             const fs::path& path,
                                                             std::optional<std::string_view> old) {
    const std::scoped_lock lock(mutex_);
    Entry e{.id = next_,
            .agent = std::string(agent),
            .step = std::format("{}.{}", first_, step),
            .path = path,
            .existed = old.has_value(),
            .mode = 0};
    const bool kept = std::ranges::any_of(entries_, [&](const Entry& other) {
        return other.agent == e.agent && other.step == e.step && other.path == e.path;
    });
    if (kept) {
        return {};
    }
    std::error_code ec;
    if (!fs::exists(dir_, ec)) {
        fs::create_directories(dir_, ec);
        if (!ec) { // file contents: for this user only
            fs::permissions(dir_, fs::perms::owner_all, ec);
        }
        if (ec) {
            return std::unexpected(std::format("{}: {}", dir_.string(), ec.message()));
        }
    }
    boost::json::object record{{"agent", e.agent}, {"step", e.step}, {"path", e.path.string()}};
    if (old) {
        const auto status = fs::status(path, ec);
        if (ec) {
            return std::unexpected(std::format("{}: {}", path.string(), ec.message()));
        }
        e.mode = static_cast<unsigned>(status.permissions());
        record["mode"] = static_cast<std::int64_t>(e.mode);
        if (auto ok = write_atomic(bytes_of(e), *old); !ok) {
            return ok;
        }
    }
    // Last: a crash in between leaves bytes nothing names, never a record without its bytes.
    if (auto ok = write_atomic(record_of(e), boost::json::serialize(record)); !ok) {
        return ok;
    }
    ++next_;
    entries_.push_back(std::move(e));
    return {};
}

std::expected<void, std::string> FileSnapshots::put_back(const Entry& e) const {
    const auto guard = locks_.lock(e.path);
    std::error_code ec;
    if (!e.existed) {
        fs::remove(e.path, ec);
        return ec ? std::unexpected(std::format("{}: {}", e.path.string(), ec.message()))
                  : std::expected<void, std::string>{};
    }
    auto bytes = read_file(bytes_of(e));
    if (!bytes) {
        return std::unexpected(std::move(bytes.error()));
    }
    fs::create_directories(e.path.parent_path(), ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", e.path.string(), ec.message()));
    }
    if (auto ok = write_atomic(e.path, *bytes); !ok) {
        return ok;
    }
    fs::permissions(e.path, static_cast<fs::perms>(e.mode), ec);
    return ec ? std::unexpected(std::format("{}: {}", e.path.string(), ec.message()))
              : std::expected<void, std::string>{};
}

std::expected<std::vector<fs::path>, std::string> FileSnapshots::restore(int steps,
                                                                         std::string_view agent) {
    const std::scoped_lock lock(mutex_);
    std::set<std::pair<std::string, std::string>> undone; // (agent, step)
    std::set<fs::path> restored;
    for (auto i = entries_.size(); i-- > 0;) { // newest first: the oldest state wins
        const Entry e = entries_[i];
        if (!agent.empty() && e.agent != agent) {
            continue;
        }
        const std::pair step{e.agent, e.step};
        if (!undone.contains(step)) {
            if (undone.size() == static_cast<std::size_t>(steps)) {
                break;
            }
            undone.insert(step);
        }
        if (auto ok = put_back(e); !ok) {
            return std::unexpected(
                std::format("{} ({} files were restored before it)", ok.error(), restored.size()));
        }
        restored.insert(e.path);
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
        std::error_code ec; // a record left behind would only undo the same step again
        fs::remove(record_of(e), ec);
        fs::remove(bytes_of(e), ec);
    }
    return std::vector<fs::path>(restored.begin(), restored.end());
}

std::expected<void, std::string>
keep_for_undo(Ctx& ctx, const fs::path& path, std::optional<std::string_view> old) {
    if (ctx.services.snapshots == nullptr) {
        return {};
    }
    auto kept = ctx.services.snapshots->before_write(ctx.agent.name, ctx.agent.step, path, old);
    if (!kept) {
        return std::unexpected(
            std::format("note: undo cannot take this edit back ({})", kept.error()));
    }
    return {};
}

Tool undo_tool() {
    return Tool{
        .name = "undo",
        .description =
            "Undo your own last edit(s), instead of git checkout in bash: restore files to how "
            "they were before the last step(s) that edited them, from lol's "
            "private snapshots (the repo's git is untouched). Re-read restored files before "
            "editing.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "steps": {"type": "integer", "description": "how many edit steps to undo (default 1)"}
            }
        })json"),
        .run = run_undo,
    };
}

} // namespace lol::tools
