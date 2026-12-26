#pragma once

// What the words of a line hold, as far as the line itself and the environment say. Internal to
// src/lol/guards.

#include "lol/guards/shell.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace lol::guards {

// `line` with each `$(…)` and backtick pair whose answer is known, or is known to be nothing of the
// user's, as a variable that Variables fills in: `rm -rf "$(git rev-parse --show-toplevel)/.git"`
// names the repository like `rm -rf .git` does. With `all` every other one stands behind a variable
// nobody knows, also where the parser cuts its word off (`rm -rf $(pwd)/$(x)`).
[[nodiscard]] std::string places_named(std::string_view line, bool all);

// What `$(mktemp -d)` stands for: a directory of nobody's yet.
inline constexpr std::string_view kNewPlace = "/LOL_NEW";

// Does what `word` holds hang on where the shell stands: `$PWD`, the top of the checkout there?
[[nodiscard]] bool names_place(std::string_view word);

class Variables {
public:
    // A word with its variables filled in, each text it may be. `cut`: these are only what stands
    // before something that the shell alone knows.
    struct Filled {
        Words values{};
        bool cut = false;
    };

    // Those that `parsed` sets itself, run in `cwd`: `f=out.txt`, `H=$S/home`, `for f in a b`. Set
    // twice: any of them.
    void learn(const Parsed& parsed, const std::filesystem::path& cwd);

    // `word` where the shell stands in `dir`. A number (`$$`, `$RANDOM`) is a glob for one.
    [[nodiscard]] Filled filled(std::string_view word, const std::filesystem::path& dir) const;

    [[nodiscard]] std::size_t size() const { return known_.size(); }

private:
    bool learn_once(const Parsed& parsed, const std::filesystem::path& cwd, bool again);
    bool add(const std::string& name, Filled more);
    [[nodiscard]] Filled value_of(std::string_view name, const std::filesystem::path& dir) const;

    std::map<std::string, Filled, std::less<>> known_;
};

} // namespace lol::guards
