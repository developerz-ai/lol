#pragma once

#include "lol/app/worktree.hpp"
#include "lol/tools/fs.hpp"

#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// The trash empties itself (docs/idea/06-worktrees-and-queues.md § Removal). worktree_prune.cpp's
// alone.
namespace lol::app::worktrees {

// Removes files below one directory, each through the directory it sits in, opened from `top`
// without following a link: a path that is swapped meanwhile leads nowhere else.
class Unlinker {
public:
    explicit Unlinker(int top) : top_(top) {}

    // The file or link `rel`, only while it was last written before `moved` (seconds since the
    // epoch).
    void drop_older(const std::filesystem::path& rel, std::int64_t moved);
    // The same, only while its own bytes (a link's: where it points) are the git object `oid`. Its
    // raw bytes: what a filter takes off before git stores a file (a notebook's output, a CR) is in
    // no commit.
    void drop_blob(const std::filesystem::path& rel, std::string_view oid);
    // The directory `rel`, only while it is empty.
    void drop_dir(const std::filesystem::path& rel);

    [[nodiscard]] std::size_t dropped() const { return dropped_; }

    // What the system would not let go: the first one with why, and how many. "" = nothing.
    [[nodiscard]] std::string refused() const;

private:
    struct Found {
        std::string name;
        struct stat st{};
    };

    // `rel` as it is now, its directory open in dir_; nullopt = there is no such file or link.
    [[nodiscard]] std::optional<Found> find(const std::filesystem::path& rel);
    [[nodiscard]] bool open_parent(const std::filesystem::path& rel);
    void unlink(const std::filesystem::path& rel, const std::string& name, int flags);
    void refuse(const std::filesystem::path& rel);

    int top_;
    std::filesystem::path parent_; // what dir_ is open on
    tools::UniqueFd dir_;
    std::size_t dropped_ = 0;
    std::size_t refused_ = 0;
    std::string first_refused_;
};

// Empties the worktree at `path`, directly in the trash, of every file that is no only copy, and
// takes it off git's list when nothing else was in it: what it did, in a few words. Else why it
// stays, with the files that are left named. Its branch stays always.
[[nodiscard]] std::expected<std::string, std::string>
empty_trashed(const std::filesystem::path& root,
              const std::filesystem::path& path,
              const PruneOptions& options,
              const RunCommand& run);

} // namespace lol::app::worktrees
