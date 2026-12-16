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
#include <ranges>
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
    if (restored->no_step()) {
        co_return ok("restored 0 files: you have no edit to undo");
    }
    for (const auto* changed : {&restored->files, &restored->removed}) {
        for (const auto& p : *changed) {
            ctx.agent.files.forget(p); // changed under the agent: it must read again before editing
        }
    }
    std::string out;
    for (const auto& line : undo_lines(*restored)) {
        out += (out.empty() ? "" : "\n") + line;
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

std::vector<std::string> undo_lines(const Restored& restored) {
    std::vector<std::string> out;
    const auto add =
        [&out](const std::vector<fs::path>& files, std::string_view did, std::string_view why) {
            for (const auto& file : files) {
                out.push_back(std::format("{} {}{}", did, file.string(), why));
            }
        };
    add(restored.files, "restored", "");
    add(restored.removed, "removed", " (lol had created it)");
    add(restored.gone, "nothing to undo, already gone:", " (lol had created it)");
    add(restored.unchanged, "nothing to undo, already as before lol's edit:", "");
    if (restored.ran_commands) {
        out.emplace_back(kCommandsStay);
    }
    return out;
}

FileSnapshots::FileSnapshots(fs::path dir, PathLocks& locks) : dir_(std::move(dir)), locks_(locks) {
    std::error_code ec;
    for (const auto& file : fs::directory_iterator(dir_, ec)) {
        if (file.path().extension() != ".json") {
            continue;
        }
        const auto stem = file.path().stem().string();
        std::uint64_t id = 0;
        const auto [end, bad] = std::from_chars(stem.data(), stem.data() + stem.size(), id);
        if (bad == std::errc{} && end == stem.data() + stem.size()) {
            earlier_.push_back(id);
            next_ = std::max(next_, id + 1);
        }
    }
    first_ = next_;
}

void FileSnapshots::read_earlier() {
    for (const auto id : std::exchange(earlier_, {})) {
        if (auto e = read_record(id)) {
            if (e->commands) {
                commands_at_ = std::max(commands_at_, id + 1);
            }
            entries_.emplace(id, std::move(*e));
        } else {
            unreadable_.push_back(id);
        }
    }
}

// nullopt: unreadable, so nobody knows which step and file it was.
std::optional<FileSnapshots::Entry> FileSnapshots::read_record(std::uint64_t id) const {
    Entry e;
    e.id = id;
    const auto text = read_file(record_of(e), kMaxEditableBytes);
    if (!text) {
        return std::nullopt;
    }
    boost::system::error_code parse_error;
    const auto json = boost::json::parse(*text, parse_error);
    const auto* o = parse_error ? nullptr : json.if_object();
    if (o == nullptr || text_at(*o, "path").empty()) {
        return std::nullopt;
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
    return e;
}

FileSnapshots::Step& FileSnapshots::current(std::string_view agent, std::uint64_t step) {
    auto& now = steps_[std::string(agent)];
    if (auto name = step_name(step); now.name != name) {
        now = Step{.name = std::move(name), .records = {}};
    }
    return now;
}

void FileSnapshots::forget(std::uint64_t id) {
    const auto it = entries_.find(id);
    if (it == entries_.end()) {
        return;
    }
    const auto& e = it->second;
    if (const auto step = steps_.find(e.agent); step != steps_.end()) {
        auto& records = step->second.records;
        if (const auto at = records.find(e.path); at != records.end() && at->second == id) {
            records.erase(at);
        }
    }
    if (const auto at = newest_.find(e.path); at != newest_.end() && at->second == id) {
        at->second = 0; // nobody's: the next write starts a record
    }
    std::error_code ec; // a record left behind would only undo the same step again
    fs::remove(record_of(e), ec);
    fs::remove(bytes_of(e), ec);
    entries_.erase(it);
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
    auto& now = current(agent, step);
    Entry e{.id = next_,
            .agent = std::string(agent),
            .step = now.name,
            .path = path,
            .existed = old.has_value(),
            .commands = now.commands};
    // A second write in one step goes back to before the first, unless someone else changed the
    // file in between, even back to the same bytes: then it gets a record of its own, so that
    // undo sees the order.
    if (const auto kept = now.records.find(path);
        kept != now.records.end() && old && newest_.at(path) == kept->second &&
        entries_.at(kept->second).after == hash_bytes(*old)) {
        return kept->second;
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
    const auto id = next_++;
    now.records.insert_or_assign(path, id);
    newest_.insert_or_assign(path, id);
    entries_.emplace(id, std::move(e));
    return id;
}

std::expected<void, std::string> FileSnapshots::written(std::uint64_t record,
                                                        std::string_view bytes) {
    const std::scoped_lock lock(mutex_);
    const auto it = entries_.find(record);
    if (it == entries_.end()) {
        return std::unexpected(std::string("its record is gone"));
    }
    auto& e = it->second;
    e.after = hash_bytes(bytes);
    if (auto ok = save(e); !ok) {
        e.after.reset(); // what the disk says: this step cannot be checked
        return ok;
    }
    return {};
}

void FileSnapshots::not_written(std::uint64_t record) {
    const std::scoped_lock lock(mutex_);
    const auto it = entries_.find(record);
    if (it == entries_.end() || it->second.after) {
        return; // an earlier write of this step stands
    }
    // A write can also fail after the file changed (its directory did not sync): that one stays.
    const auto& e = it->second;
    const auto now = content_of(e.path);
    const auto before = e.existed ? content_of(bytes_of(e)) : Content{};
    if (now && before && *now == *before) {
        forget(record);
    }
}

void FileSnapshots::ran_command(std::string_view agent, std::uint64_t step) {
    const std::scoped_lock lock(mutex_);
    current(agent, step).commands = true;
    commands_at_ = next_;
    // The newest record tells a later process about it, for itself and all before it.
    if (!entries_.empty() && !entries_.rbegin()->second.commands) {
        auto& e = entries_.rbegin()->second;
        e.commands = true;
        // Only a hint: when it cannot be saved, a later process does not print it.
        [[maybe_unused]] const auto saved = save(e);
    }
}

bool FileSnapshots::as_before(const Entry& e) const {
    const auto now = content_of(e.path);
    if (!e.existed) {
        return now && !*now;
    }
    std::error_code ec;
    const auto before = content_of(bytes_of(e));
    return now && before && *now && *now == *before &&
           fs::status(e.path, ec).permissions() == static_cast<fs::perms>(e.mode);
}

std::expected<void, std::string> FileSnapshots::put_back(const Entry& e) const {
    if (as_before(e)) {
        return {};
    }
    std::error_code ec;
    if (!e.existed) {
        // What lol made, not a link that now has its name.
        fs::remove(write_target(e.path).value_or(e.path), ec);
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

std::expected<void, std::string>
FileSnapshots::put_back_all(const std::vector<Entry>& entries) const {
    struct Was {
        fs::path file;
        std::optional<std::string> bytes; // nullopt: there was no file
        fs::perms mode{};
    };

    std::vector<Was> was;
    const auto change = [&](const Entry& e) -> std::expected<void, std::string> {
        const auto file = write_target(e.path).value_or(e.path);
        std::error_code ec;
        const auto status = fs::status(file, ec);
        if (status.type() == fs::file_type::not_found) {
            was.push_back({.file = file, .bytes = {}});
        } else {
            auto bytes = read_file(file);
            if (!bytes) {
                return std::unexpected(std::move(bytes.error()));
            }
            was.push_back({.file = file, .bytes = std::move(*bytes), .mode = status.permissions()});
        }
        return put_back(e);
    };
    // As it was before `w`'s change; nothing to do when that change never happened.
    const auto revert = [](const Was& w) -> std::expected<void, std::string> {
        std::error_code ec;
        if (!w.bytes) {
            fs::remove(w.file, ec);
        } else {
            if (const auto now = content_of(w.file); !now || *now != hash_bytes(*w.bytes)) {
                if (auto ok = write_atomic(w.file, *w.bytes); !ok) {
                    return ok;
                }
            }
            fs::permissions(w.file, w.mode, ec);
        }
        return ec ? std::unexpected(std::format("{}: {}", w.file.string(), ec.message()))
                  : std::expected<void, std::string>{};
    };

    std::map<fs::path, std::uint64_t> oldest; // a file goes straight to its oldest state
    for (const auto& e : entries) {
        oldest.insert_or_assign(e.path, e.id);
    }
    for (const auto& e : entries) {
        if (oldest.at(e.path) != e.id) {
            continue;
        }
        if (const auto changed = change(e); !changed) {
            std::string why = std::format("nothing was undone: {}", changed.error());
            for (const auto& w : std::views::reverse(was)) {
                if (const auto back = revert(w); !back) {
                    why += std::format("\nand this file could not be left as it was: {}",
                                       back.error());
                }
            }
            return std::unexpected(std::move(why));
        }
    }
    return {};
}

std::vector<FileSnapshots::Entry> FileSnapshots::last(int steps, std::string_view agent) const {
    // The steps of agents that work at once interleave: first which ones, then all they wrote.
    std::set<std::pair<std::string_view, std::string_view>> chosen; // (agent, step)
    for (const auto& [id, e] : std::views::reverse(entries_)) {
        if (chosen.size() == static_cast<std::size_t>(steps)) {
            break;
        }
        if (agent.empty() || e.agent == agent) {
            chosen.emplace(e.agent, e.step);
        }
    }
    std::vector<Entry> out;
    for (const auto& [id, e] : std::views::reverse(entries_)) {
        if (chosen.contains({e.agent, e.step})) {
            out.push_back(e);
        }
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
        } else if (*at->second != *before && (!e.after || *at->second != e.after)) {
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

Restored FileSnapshots::outcome(const std::vector<Entry>& entries) const {
    Restored out;
    std::map<fs::path, const Entry*> oldest; // what each file goes back to
    for (const auto& e : entries) {
        oldest.insert_or_assign(e.path, &e);
        out.ran_commands = out.ran_commands || e.commands || commands_at_ > e.id;
    }
    for (const auto& [path, e] : oldest) {
        auto& files = e->existed ? (as_before(*e) ? out.unchanged : out.files)
                                 : (as_before(*e) ? out.gone : out.removed);
        files.push_back(path);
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
            read_earlier();
            paths = paths_of(last(steps, agent));
        }
        // The edit tools hold a path's lock when they take mutex_, so it is the same order here.
        const auto held = locks_.lock(paths);
        const std::scoped_lock lock(mutex_);
        const auto entries = last(steps, agent);
        if (paths_of(entries) != paths) {
            continue; // an edit came in between
        }
        for (const auto id : unreadable_) {
            // Among this step's records or right before them: it may be one of them.
            if (!entries.empty() && id + 1 >= entries.back().id) {
                return std::unexpected(std::format(
                    "nothing was undone: the record {} cannot be read, so the step may be missing "
                    "a file. Delete that record to undo the rest",
                    (dir_ / std::format("{}.json", id)).string()));
            }
        }
        if (const auto changed = changed_since(entries); !changed.empty()) {
            return std::unexpected(std::format(
                "nothing was undone: these files are not as lol left them, and undoing would lose "
                "that change:{}{}",
                changed,
                outcome(entries).ran_commands ? std::format("\n{}", kCommandsStay) : ""));
        }
        auto out = outcome(entries);
        if (auto ok = put_back_all(entries); !ok) {
            return std::unexpected(std::move(ok.error()));
        }
        for (const auto& e : entries) {
            forget(e.id);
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

UndoNote::~UndoNote() {
    if (snapshots_ != nullptr && record_) {
        snapshots_->not_written(*record_);
    }
}

std::string UndoNote::written(std::string_view bytes) {
    auto* const snapshots = std::exchange(snapshots_, nullptr);
    if (snapshots == nullptr) {
        return {};
    }
    const auto noted =
        record_.and_then([&](std::uint64_t record) { return snapshots->written(record, bytes); });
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
