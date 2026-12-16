#pragma once

// What `undo` restores from (contracts § 12): edit and write keep a file's old bytes before they
// change it. Plain files under ~/.lol/snap/<session>/, so a resumed session can still undo; the
// repo's own .git is never touched.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

struct Ctx;

struct Restored {
    std::vector<std::filesystem::path> files; // written back
    // What lol had created and undo took away.
    std::vector<std::filesystem::path> removed{};
    // Nothing to do, as a command or the user was there first: no longer there (lol had created
    // it), or already as it was before lol's edit.
    std::vector<std::filesystem::path> gone{};
    std::vector<std::filesystem::path> unchanged{};
    bool ran_commands = false; // bash ran in such a step or since: what that changed stays

    [[nodiscard]] bool no_step() const {
        return files.empty() && removed.empty() && gone.empty() && unchanged.empty();
    }
};

// The line to show under what was undone, or not, when commands ran.
inline constexpr std::string_view kCommandsStay =
    "commands (bash) ran in that step or since: what they changed or deleted is not undone";

// What undo did to each file, a line each, and kCommandsStay when it applies. Empty without a step.
[[nodiscard]] std::vector<std::string> undo_lines(const Restored& restored);

class Snapshots {
public:
    Snapshots() = default;
    Snapshots(const Snapshots&) = delete;
    Snapshots& operator=(const Snapshots&) = delete;
    Snapshots(Snapshots&&) = delete;
    Snapshots& operator=(Snapshots&&) = delete;
    virtual ~Snapshots() = default;

    // `path` is about to change in `agent`'s step `step`; `old` = its bytes, nullopt when it does
    // not exist yet. The answer names the record for written().
    [[nodiscard]] virtual std::expected<std::uint64_t, std::string>
    before_write(std::string_view agent,
                 std::uint64_t step,
                 const std::filesystem::path& path,
                 std::optional<std::string_view> old) = 0;
    // The file now holds `bytes`: undo only touches it while it still does.
    [[nodiscard]] virtual std::expected<void, std::string> written(std::uint64_t record,
                                                                   std::string_view bytes) = 0;
    // The write did not happen: forgets the record, unless it is also an earlier write's.
    virtual void not_written(std::uint64_t record) = 0;
    // `agent`'s step runs a command, whose changes are not kept: undoing it, or a step before it,
    // says so.
    virtual void ran_command(std::string_view agent, std::uint64_t step) = 0;

    // Puts back what the last `steps` steps that edited files changed, `agent`'s own ones or, when
    // it is empty, anyone's; a file they created is removed. All or nothing: when a file is not as
    // lol left it, nothing changes and the error names it.
    [[nodiscard]] virtual std::expected<Restored, std::string> restore(int steps,
                                                                       std::string_view agent) = 0;
};

class PathLocks;

class FileSnapshots final : public Snapshots {
public:
    // What an earlier lol kept for this session is only listed here, and read by the first
    // restore(): a resume must not wait for it. `dir` is created on the first write.
    // `locks` = the edit tools' own, so a restore never interleaves with an edit.
    FileSnapshots(std::filesystem::path dir, PathLocks& locks);

    std::expected<std::uint64_t, std::string>
    before_write(std::string_view agent,
                 std::uint64_t step,
                 const std::filesystem::path& path,
                 std::optional<std::string_view> old) override;
    std::expected<void, std::string> written(std::uint64_t record, std::string_view bytes) override;
    void not_written(std::uint64_t record) override;
    void ran_command(std::string_view agent, std::uint64_t step) override;
    std::expected<Restored, std::string> restore(int steps, std::string_view agent) override;

private:
    // One file before one step: `<id>.json` says which, `<id>` holds the old bytes.
    struct Entry {
        std::uint64_t id = 0;
        std::string agent;
        std::string step; // unique across the session's processes
        std::filesystem::path path;
        bool existed = false;
        unsigned mode = 0;
        std::optional<std::uint64_t> after{}; // hash of what lol wrote; none = it never said
        bool commands = false;                // bash ran in the step or after this write
    };

    // The step an agent is in, so that an edit never searches the steps before it.
    struct Step {
        std::string name;
        std::map<std::filesystem::path, std::uint64_t> records; // the last one of each file
        bool commands = false;
    };

    [[nodiscard]] Step& current(std::string_view agent, std::uint64_t step);
    void read_earlier();
    [[nodiscard]] std::optional<Entry> read_record(std::uint64_t id) const;
    void forget(std::uint64_t id);
    [[nodiscard]] std::filesystem::path bytes_of(const Entry& e) const;
    [[nodiscard]] std::filesystem::path record_of(const Entry& e) const;
    [[nodiscard]] std::string step_name(std::uint64_t step) const;
    [[nodiscard]] std::expected<void, std::string> save(const Entry& e) const;
    // The file is as it was before `e`'s write: nothing to put back.
    [[nodiscard]] bool as_before(const Entry& e) const;
    [[nodiscard]] std::expected<void, std::string> put_back(const Entry& e) const;
    // Which file undoing `entries` will change, and how; `ran_commands` is set too.
    [[nodiscard]] Restored outcome(const std::vector<Entry>& entries) const;
    // put_back() for every file of `entries`, newest first. All or nothing.
    [[nodiscard]] std::expected<void, std::string>
    put_back_all(const std::vector<Entry>& entries) const;
    // Every entry of the last `steps` steps, newest first.
    [[nodiscard]] std::vector<Entry> last(int steps, std::string_view agent) const;
    // The files undoing `entries` would lose a change of, a line each; empty = none.
    [[nodiscard]] std::string changed_since(const std::vector<Entry>& entries) const;

    std::filesystem::path dir_;
    PathLocks& locks_;
    std::mutex mutex_; // after a path's lock, never before it
    std::map<std::uint64_t, Entry> entries_;
    std::vector<std::uint64_t> earlier_;                    // an earlier lol's, not read yet
    std::vector<std::uint64_t> unreadable_;                 // records of it that could not be read
    std::map<std::filesystem::path, std::uint64_t> newest_; // file → its last record, any agent's
    std::map<std::string, Step, std::less<>> steps_;        // agent → its step
    std::uint64_t next_ = 1;
    std::uint64_t commands_at_ = 0; // next_ when bash last ran
    std::uint64_t first_ = 1;       // next_ when this process opened the session
};

// Around one write of `path` by edit or write, under its lock. The edit goes ahead whatever
// happens here; it just cannot be undone then, and the model is told. Destroyed without written(),
// the write failed and leaves no step behind.
class UndoNote {
public:
    UndoNote(Ctx& ctx, const std::filesystem::path& path, std::optional<std::string_view> old);
    ~UndoNote();
    UndoNote(const UndoNote&) = delete;
    UndoNote& operator=(const UndoNote&) = delete;
    UndoNote(UndoNote&&) = delete;
    UndoNote& operator=(UndoNote&&) = delete;

    // After the write: the line for the model, empty when undo can take the edit back.
    [[nodiscard]] std::string written(std::string_view bytes);

private:
    Snapshots* snapshots_; // null when the session keeps none, and after written()
    std::expected<std::uint64_t, std::string> record_ = 0;
};

} // namespace lol::tools
