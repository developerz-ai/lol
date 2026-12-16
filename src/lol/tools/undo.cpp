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
#include <map>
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
    if (restored->files.empty()) {
        co_return ok("restored 0 files: you have no edit to undo");
    }
    std::string out = std::format("restored {} files:", restored->files.size());
    for (const auto& p : restored->files) {
        out += std::format("\n- {}", p.string());
        ctx.agent.files.forget(p); // changed under the agent: it must read again before editing
    }
    if (restored->ran_commands) {
        out += std::format("\n{}", kCommandsStay);
    }
    co_return ok(std::move(out));
}

// What undo compares: the hash of a file's bytes, nullopt when there is no file.
using Content = std::optional<std::uint64_t>;

std::expected<Content, std::string> content_of(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::status(path, ec);
    if (status.type() == fs::file_type::not_found) {
        return Content{};
    }
    auto bytes = read_file(path);
    if (!bytes) {
        return std::unexpected(std::move(bytes.error()));
    }
    return hash_bytes(*bytes);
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
        if (const auto after = text_at(*o, "after"); !after.empty()) {
            std::uint64_t hash = 0;
            const auto* last = after.data() + after.size();
            if (const auto got = std::from_chars(after.data(), last, hash, 16);
                got.ec == std::errc{} && got.ptr == last) {
                e.after = hash;
            }
        }
        e.commands = o->contains("bash");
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

std::string FileSnapshots::step_name(std::uint64_t step) const {
    return std::format("{}.{}", first_, step);
}

std::expected<void, std::string> FileSnapshots::save(const Entry& e) const {
    boost::json::object record{{"agent", e.agent}, {"step", e.step}, {"path", e.path.string()}};
    if (e.existed) {
        record["mode"] = static_cast<std::int64_t>(e.mode);
    }
    if (e.after) {
        record["after"] = std::format("{:016x}", *e.after);
    }
    if (e.commands) {
        record["bash"] = true;
    }
    return write_atomic(record_of(e), boost::json::serialize(record));
}

std::expected<std::uint64_t, std::string>
FileSnapshots::before_write(std::string_view agent,
                            std::uint64_t step,
                            const fs::path& path,
                            std::optional<std::string_view> old) {
    const std::scoped_lock lock(mutex_);
    Entry e{.id = next_,
            .agent = std::string(agent),
            .step = step_name(step),
            .path = path,
            .existed = old.has_value()};
    // A second write in one step goes back to before the first, unless someone else changed the
    // file in between: that change gets a record of its own, so that undo sees it.
    const auto kept = std::ranges::find_last_if(entries_, [&](const Entry& other) {
        return other.agent == e.agent && other.step == e.step && other.path == e.path;
    });
    if (!kept.empty() && old && kept.front().after == hash_bytes(*old)) {
        return kept.front().id;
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
    if (const auto ran = commands_.find(e.agent); ran != commands_.end()) {
        e.commands = ran->second == e.step;
    }
    if (old) {
        const auto status = fs::status(path, ec);
        if (ec) {
            return std::unexpected(std::format("{}: {}", path.string(), ec.message()));
        }
        e.mode = static_cast<unsigned>(status.permissions());
        if (auto ok = write_atomic(bytes_of(e), *old); !ok) {
            return std::unexpected(std::move(ok.error()));
        }
    }
    // Last: a crash in between leaves bytes nothing names, never a record without its bytes.
    if (auto ok = save(e); !ok) {
        return std::unexpected(std::move(ok.error()));
    }
    ++next_;
    entries_.push_back(std::move(e));
    return entries_.back().id;
}

std::expected<void, std::string> FileSnapshots::written(std::uint64_t record,
                                                        std::string_view bytes) {
    const std::scoped_lock lock(mutex_);
    const auto it = std::ranges::find(entries_, record, &Entry::id);
    if (it == entries_.end()) {
        return std::unexpected(std::string("its record is gone"));
    }
    it->after = hash_bytes(bytes);
    if (auto ok = save(*it); !ok) {
        it->after.reset(); // what the disk says: this step cannot be checked
        return ok;
    }
    return {};
}

void FileSnapshots::ran_command(std::string_view agent, std::uint64_t step) {
    const std::scoped_lock lock(mutex_);
    auto name = step_name(step);
    for (auto& e : entries_) {
        if (e.agent == agent && e.step == name && !e.commands) {
            e.commands = true;
            // Only a hint: when it cannot be saved, a later process does not print it.
            [[maybe_unused]] const auto saved = save(e);
        }
    }
    commands_.insert_or_assign(std::string(agent), std::move(name));
}

std::expected<void, std::string> FileSnapshots::put_back(const Entry& e) const {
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

std::vector<FileSnapshots::Entry> FileSnapshots::last(int steps, std::string_view agent) const {
    std::vector<Entry> out;
    std::set<std::pair<std::string, std::string>> seen; // (agent, step)
    for (auto i = entries_.size(); i-- > 0;) {
        const auto& e = entries_[i];
        if (!agent.empty() && e.agent != agent) {
            continue;
        }
        const std::pair step{e.agent, e.step};
        if (!seen.contains(step)) {
            if (seen.size() == static_cast<std::size_t>(steps)) {
                break;
            }
            seen.insert(step);
        }
        out.push_back(e);
    }
    return out;
}

std::string FileSnapshots::changed_since(const std::vector<Entry>& entries) const {
    std::map<fs::path, std::expected<Content, std::string>> now; // as the newer entries leave it
    std::map<fs::path, std::string> changed;
    for (const auto& e : entries) {
        const auto file = write_target(e.path).value_or(e.path); // two names, one file
        auto at = now.find(file);
        if (at == now.end()) {
            at = now.emplace(file, content_of(file)).first;
        }
        const auto before = e.existed ? content_of(bytes_of(e)) : Content{};
        std::string why;
        if (!at->second) {
            why = at->second.error();
        } else if (!before || (e.existed && !*before)) {
            why = "lol's copy of it is gone";
        } else if (*at->second != *before && *at->second != e.after) {
            // (Already as undo would leave it, there is nothing to lose.)
            why = !*at->second ? "deleted since"
                  : e.after    ? "changed since"
                               : "lol stopped before it noted what it wrote";
        }
        if (!why.empty()) {
            changed.try_emplace(e.path, std::move(why));
        }
        at->second = before;
    }
    std::string out;
    for (const auto& [path, why] : changed) {
        out += std::format("\n- {}: {}", path.string(), why);
    }
    return out;
}

std::expected<Restored, std::string> FileSnapshots::restore(int steps, std::string_view agent) {
    const auto paths_of = [](const std::vector<Entry>& entries) {
        std::set<fs::path> paths;
        for (const auto& e : entries) {
            paths.insert(e.path);
        }
        return std::vector<fs::path>(paths.begin(), paths.end());
    };
    for (;;) {
        std::vector<fs::path> paths;
        {
            const std::scoped_lock lock(mutex_);
            paths = paths_of(last(steps, agent));
        }
        // The edit tools hold a path's lock when they take mutex_, so it is the same order here.
        const auto held = locks_.lock(paths);
        const std::scoped_lock lock(mutex_);
        const auto entries = last(steps, agent);
        if (paths_of(entries) != paths) {
            continue; // an edit came in between
        }
        if (const auto changed = changed_since(entries); !changed.empty()) {
            return std::unexpected(std::format(
                "nothing was undone: these files are not as lol left them, and undoing would lose "
                "that change:{}",
                changed));
        }
        Restored out{.files = std::move(paths)};
        std::size_t done = 0;
        for (const auto& e : entries) { // newest first: the oldest state wins
            if (auto ok = put_back(e); !ok) {
                return std::unexpected(std::format(
                    "{} ({} of {} edits were undone before it)", ok.error(), done, entries.size()));
            }
            ++done;
            out.ran_commands = out.ran_commands || e.commands;
            std::erase_if(entries_, [&](const Entry& other) { return other.id == e.id; });
            std::error_code ec; // a record left behind would only undo the same step again
            fs::remove(record_of(e), ec);
            fs::remove(bytes_of(e), ec);
        }
        return out;
    }
}

UndoNote::UndoNote(Ctx& ctx, const fs::path& path, std::optional<std::string_view> old)
    : snapshots_(ctx.services.snapshots) {
    if (snapshots_ != nullptr) {
        record_ = snapshots_->before_write(ctx.agent.name, ctx.agent.step, path, old);
    }
}

std::string UndoNote::written(std::string_view bytes) const {
    if (snapshots_ == nullptr) {
        return {};
    }
    const auto noted =
        record_.and_then([&](std::uint64_t record) { return snapshots_->written(record, bytes); });
    return noted ? std::string{}
                 : std::format("note: undo cannot take this edit back ({})", noted.error());
}

Tool undo_tool() {
    return Tool{
        .name = "undo",
        .description =
            "Undo your own last edit(s), instead of git checkout in bash: restore files to how "
            "they were before the last step(s) that edited them, from lol's "
            "private snapshots (the repo's git is untouched). Refused when a file changed since. "
            "Re-read restored files before editing.",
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
