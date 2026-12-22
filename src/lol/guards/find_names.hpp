#pragma once

#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

// What `find <args>` may print, told from its words. Tests that are not read (`-newer`, `-size`,
// brackets, …) only take away from it: in doubt a path is printed.
class FindNames {
public:
    explicit FindNames(std::span<const std::string> args);

    [[nodiscard]] const std::vector<std::string>& starts() const { return starts_; }

    // -L: a path may lead through any link.
    [[nodiscard]] bool follows() const { return follows_; }

    [[nodiscard]] int deepest() const { return deepest_; }

    // May this path be printed, spelled as find does it: `./a/b` from `.`? With `spelled` false
    // only its last name is known to be right.
    [[nodiscard]] bool may_print(const std::filesystem::path& path, bool spelled = true) const;

    // May find print `file`, or a directory it is in, from `start`? That lies at `top`, without
    // links; where it is not spelled(), `top` is a directory above everything of interest.
    [[nodiscard]] bool may_take(const std::string& start,
                                const std::filesystem::path& top,
                                const std::filesystem::path& file) const;

    // Is what find prints known to begin with this start? Not when the shell makes other words of
    // it, nor behind a link.
    [[nodiscard]] bool spelled(const std::string& start) const {
        return !follows_ && start.find_first_of(kGlob) == std::string::npos;
    }

    static constexpr std::string_view kGlob = "*?[{~";

private:
    struct Name {
        bool whole = false; // -path: held against the path, not its last name
        std::string pattern{};
    };

    std::vector<std::string> starts_;
    bool follows_ = false;
    int deepest_ = std::numeric_limits<int>::max();
    std::vector<std::vector<Name>> either_{{}}; // one of these, each with all of its names
};

} // namespace lol::guards
