#pragma once

// What the user had not committed when the request started (09 § The user's uncommitted work,
// contracts § 4): the judge's evidence sets it apart, and a command that would lose it is refused.

#include <cstddef>
#include <cstdint>
#include <filesystem>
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

    bool operator==(const UserWork&) const = default;

    // The file itself, or the directory entry it is in; nullptr = not the user's.
    [[nodiscard]] const UserFile* find(std::string_view path) const;
};

// Do the user's own words ask for something to go: a deletion, a clean-up, a reset? Then it goes,
// and nothing is refused for their uncommitted work.
[[nodiscard]] bool asks_to_remove(std::string_view words);

// The same of a request and of the lines typed while it runs, as long as they are not taken back.
class RemovalAsked {
public:
    // A request starts; the last `unread` lines typed are still to be read in it.
    void begin(std::string_view goal, std::size_t unread);
    void typed(std::string_view line);
    void recalled(); // the last line typed
    [[nodiscard]] bool any() const;

private:
    bool goal_ = false;
    std::vector<bool> lines_{}; // in the order typed
};

enum class Glob : std::uint8_t {
    shell,    // `*` stays in one path component
    pathspec, // git's: `*` crosses them
};

// The files of `work` that are lost with `word` (a path as a command names it in `dir`, which may
// hold globs), at most three. Only what exists now: a file that was moved away has nothing left to
// lose.
[[nodiscard]] std::vector<std::string> lost_with(const UserWork& work,
                                                 const std::filesystem::path& dir,
                                                 const std::filesystem::path& word,
                                                 Glob glob,
                                                 bool untracked_only = false);

// `find`'s -name or -path pattern: does it match the file, or a directory it is in?
[[nodiscard]] bool named_by(const UserFile& file, std::string_view pattern);

} // namespace lol::guards
