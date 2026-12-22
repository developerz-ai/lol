#pragma once

#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace lol::guards {

// What `find <args>`, run in `dir`, may print, told from its words and from what is there now.
// Tests that are not read (`-newer`, `-size`, brackets, …) only take away from it: in doubt a
// path is printed.
class FindNames {
public:
    struct Start {
        std::string as{};            // as find prints it
        std::filesystem::path top{}; // where that is; only a last link is not followed
    };

    FindNames(std::span<const std::string> args, const std::filesystem::path& dir);

    // False: only the shell knows where it starts.
    [[nodiscard]] bool known() const { return known_; }

    [[nodiscard]] const std::vector<Start>& starts() const { return starts_; }

    // -L: a path may lead through any link.
    [[nodiscard]] bool follows() const { return follows_; }

    [[nodiscard]] int deepest() const { return deepest_; }

    // Has it a -delete that takes files, not empty directories alone?
    [[nodiscard]] bool deletes() const { return deletes_; }

    // Is all it prints a path a line (or a NUL), as it found them?
    [[nodiscard]] bool prints_paths() const { return prints_paths_; }

    // May this path be printed, spelled as find does it: `./a/b` from `.`? With `spelled` false
    // only its last name is known to be right.
    [[nodiscard]] bool may_print(const std::filesystem::path& path, bool spelled = true) const;

    // May it print `file`, or a directory that one is in? Both are absolute and without links;
    // nothing above `root` counts when any link may lead to the file.
    [[nodiscard]] bool may_take(const std::filesystem::path& file,
                                const std::filesystem::path& root) const;

private:
    struct Name {
        bool whole = false; // -path: held against the path, not its last name
        std::string pattern{};
    };

    void start(const std::string& word, const std::filesystem::path& dir);
    void read(std::span<const std::string> args);

    std::vector<Start> starts_;
    bool known_ = true;
    bool enters_ = false; // -H: a start that is a link
    bool follows_ = false;
    bool deletes_ = false;
    bool prints_paths_ = true;
    int deepest_ = std::numeric_limits<int>::max();
    std::vector<std::vector<Name>> either_{{}}; // one of these, each with all of its names
};

} // namespace lol::guards
