#pragma once

// What `undo` restores from (contracts § 12): edit and write keep a file's old bytes before they
// change it. Plain files under ~/.lol/snap/<session>/, so a resumed session can still undo; the
// repo's own .git is never touched.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

struct Ctx;

class Snapshots {
public:
    Snapshots() = default;
    Snapshots(const Snapshots&) = delete;
    Snapshots& operator=(const Snapshots&) = delete;
    Snapshots(Snapshots&&) = delete;
    Snapshots& operator=(Snapshots&&) = delete;
    virtual ~Snapshots() = default;

    // `path` is about to change in `agent`'s step `step`; `old` = its bytes, nullopt when it does
    // not exist yet. The first call for a path in a step is the one that counts.
    [[nodiscard]] virtual std::expected<void, std::string>
    before_write(std::string_view agent,
                 std::uint64_t step,
                 const std::filesystem::path& path,
                 std::optional<std::string_view> old) = 0;

    // Puts back what the last `steps` steps that edited files changed, `agent`'s own ones or, when
    // it is empty, anyone's; a file they created is removed. Returns the restored paths.
    [[nodiscard]] virtual std::expected<std::vector<std::filesystem::path>, std::string>
    restore(int steps, std::string_view agent) = 0;
};

class PathLocks;

class FileSnapshots final : public Snapshots {
public:
    // Reads what an earlier lol kept for this session; `dir` is created on the first write.
    // `locks` = the edit tools' own, so a restore never interleaves with an edit.
    FileSnapshots(std::filesystem::path dir, PathLocks& locks);

    std::expected<void, std::string> before_write(std::string_view agent,
                                                  std::uint64_t step,
                                                  const std::filesystem::path& path,
                                                  std::optional<std::string_view> old) override;
    std::expected<std::vector<std::filesystem::path>, std::string>
    restore(int steps, std::string_view agent) override;

private:
    // One file before one step: `<id>.json` says which, `<id>` holds the old bytes.
    struct Entry {
        std::uint64_t id = 0;
        std::string agent;
        std::string step; // unique across the session's processes
        std::filesystem::path path;
        bool existed = false;
        unsigned mode = 0;
    };

    [[nodiscard]] std::filesystem::path bytes_of(const Entry& e) const;
    [[nodiscard]] std::filesystem::path record_of(const Entry& e) const;
    [[nodiscard]] std::expected<void, std::string> put_back(const Entry& e) const;

    std::filesystem::path dir_;
    PathLocks& locks_;
    std::mutex mutex_;
    std::vector<Entry> entries_; // oldest first
    std::uint64_t next_ = 1;
    std::uint64_t first_ = 1; // next_ when this process opened the session
};

// Called by edit and write right before they change `path`. An error is the line the model reads:
// the edit goes ahead, it just cannot be undone.
[[nodiscard]] std::expected<void, std::string>
keep_for_undo(Ctx& ctx, const std::filesystem::path& path, std::optional<std::string_view> old);

} // namespace lol::tools
