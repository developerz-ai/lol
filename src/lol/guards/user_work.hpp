#pragma once

// What the user had not committed when the request started (09 § The user's uncommitted work,
// contracts § 4): the judge's evidence sets it apart, and a command that would lose it is refused.

#include "lol/guards/merge_asked.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

struct UserFile {
    // Relative to the root. One that ends in '/' is a whole directory, its files not listed.
    std::string path{};
    // Of its content (agent::entry_fingerprint: 0 = deleted); nullopt: not read.
    std::optional<std::uint64_t> hash{};
    bool untracked = false;

    bool operator==(const UserFile&) const = default;
};

struct UserWork {
    std::filesystem::path root{};  // the checkout's, or where lol runs when there is no git
    std::vector<UserFile> files{}; // sorted by path
    // Why there is no list. Then any file in `root` may be the user's.
    std::string incomplete{};
    // Nanoseconds since the epoch, the last time the run it belongs to was at work. What changed
    // later is the user's too.
    std::int64_t as_of = 0;
    // The parts of the user's own lines that ask for a removal (RemovalAsked::applied_to). The
    // files they name may go; all of it when one names the uncommitted changes or the tree as a
    // whole, every untracked file when one names those. Either way a copy goes to <scratch>/kept/
    // first.
    std::vector<std::string> asked{};
    bool asked_all = false;
    bool asked_untracked = false;
    // The parts of the same lines that say to keep something, or not to remove it ("but keep
    // notes.txt", "don't delete calc.py"): what they name stays, whatever else is asked.
    std::vector<std::string> spared{};

    bool operator==(const UserWork&) const = default;

    // The file itself, or the directory entry it is in; nullptr = not the user's.
    [[nodiscard]] const UserFile* find(std::string_view path) const;
};

// Do the user's own words ask for something to go: a deletion, a clean-up, a reset? Then what they
// name goes. "Write clean code", "a DELETE endpoint" ask for nothing of the user's files.
[[nodiscard]] bool asks_to_remove(std::string_view words);

// Do they ask for the uncommitted changes or the tree as a whole to go ("discard my changes",
// "reset everything", "clean up this repo")? Only then may a bulk command (`git checkout .`,
// `git clean`, `reset --hard`) lose what they name nowhere.
[[nodiscard]] bool asks_to_remove_all(std::string_view words);

// Do they ask for the untracked files as a whole to go ("remove untracked files")? Then those may
// go, and no tracked edit.
[[nodiscard]] bool asks_to_remove_untracked(std::string_view words);

// Do `words` name `file` (its path, its name, or a directory it is in)?
[[nodiscard]] bool names(std::string_view words, std::string_view file);

// The same of a request and of the lines typed while it runs, as long as they are not taken back.
class RemovalAsked {
public:
    // A request starts; the last `unread` lines typed are still to be read in it.
    void begin(std::string_view goal, std::size_t unread);
    void typed(std::string_view line);
    void recalled(); // the last line typed
    [[nodiscard]] bool any() const;

    // `work` with what was asked (UserWork::asked): itself when nothing was.
    [[nodiscard]] std::shared_ptr<const UserWork>
    applied_to(std::shared_ptr<const UserWork> work) const;

    // What those lines let pass for the merge of PR `pr` (merge_asked.hpp); nullopt: nothing.
    [[nodiscard]] std::optional<MergeAsked> merge_past(std::int64_t pr) const;

private:
    struct Asked {
        std::string words{};  // the parts that ask; empty when they ask for nothing
        std::string spared{}; // the parts that keep something
        bool all = false;
        bool untracked = false;
        MergeWords merge{};
    };

    static Asked read(std::string_view words);

    Asked goal_{};
    std::vector<Asked> lines_{}; // in the order typed
};

enum class Glob : std::uint8_t {
    shell,    // `*` stays in one path component
    pathspec, // git's: `*` crosses them
};

// The files of `work` that are lost with `word` (a path as a command names it in `dir`, which may
// hold globs), at most `most`. Only what exists now: a file that was moved away has nothing left to
// lose.
[[nodiscard]] std::vector<std::string> lost_with(const UserWork& work,
                                                 const std::filesystem::path& dir,
                                                 const std::filesystem::path& word,
                                                 Glob glob,
                                                 bool untracked_only = false,
                                                 std::size_t most = 3);

} // namespace lol::guards
