#pragma once

#include <ctime>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_set>

// Deletes the files of a worktree, and only those: each one git or a build can give back, proven at
// the moment it goes, whoever runs beside lol (06-worktrees-and-queues.md § Worktrees).
namespace lol::app::worktrees {

// The clock files are stamped by: what is written from here on has a change time not before it.
[[nodiscard]] timespec file_clock();

struct Removal {
    std::filesystem::path tree;
    // What git holds byte for byte: its paths (relative to `tree`), checked at or after `checked`.
    std::unordered_set<std::string> held_by_git;
    timespec checked{};
    // Is the file (relative to `tree`) one a build or a run makes again?
    std::function<bool(const std::string&)> made_again;
};

struct NotRemoved {
    std::string why;
    bool begun = false; // some files are gone already: git has them, the caller puts them back
};

// Removes every file and directory of `removal.tree` but its top `.git` and the tree itself. No
// scan of other processes: the kernel proves each step, for every user's.
//  - A file goes only under a read lease on it (F_SETLEASE), which the kernel refuses while anyone
//    has it open, or mapped, for writing; one git holds, only when it has not changed since
//    `checked`. A file neither git nor a build gives back is never deleted: found before the
//    first deletion, it stops all of it.
//  - A directory goes by rmdir, which refuses one where something new appeared.
// What stays open is an instant: a process working inside that opens a file for writing between the
// last look at its lease and its unlink writes to a file that is gone.
[[nodiscard]] std::expected<void, NotRemoved> remove_files(const Removal& removal);

} // namespace lol::app::worktrees
