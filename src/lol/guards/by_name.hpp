#pragma once

// Commands that a line does not write out: `G="git -C x"; $G checkout .`, `git $c`, and what a
// function is given to run: `run() { echo "+ $*"; "$@"; }; run rm x`. Internal to src/lol/guards.

#include "lol/guards/shell.hpp"
#include "lol/guards/variables.hpp"

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

// Does the shell, or a command it runs, fill in a part of `word`?
[[nodiscard]] bool holds_variable(std::string_view word);

// `$1`, `"$@"`: what a function, or a script, is given.
[[nodiscard]] bool positional(std::string_view word);

struct ByName {
    std::vector<std::string> lines{}; // each as the shell would run it
    bool unseen = false;              // or one that only running the line tells
};

// What `w`, a command from its program on, runs where a variable holds the program, git's
// subcommand, or the whole line of `eval` and `bash -c` (`inner`, as inner_line gives it).
// `in_function`: its arguments are read where it is called (Runners).
[[nodiscard]] ByName by_name(const Words& w,
                             std::string_view inner,
                             bool in_function,
                             const std::function<Variables::Filled(std::string_view)>& filled);

// The functions of a line that run what they are given.
class Runners {
public:
    void learn(const Parsed& parsed);

    // The lines that `w` runs when it calls one.
    [[nodiscard]] std::vector<std::string> called(const Words& w) const;

    [[nodiscard]] bool calls(const Words& w) const {
        return !w.empty() && bodies_.contains(w.front());
    }

private:
    struct Body {
        std::vector<Words> runs{}; // its commands with `$@` or `$1` where the program stands
        bool shifts = false;       // `$1` may be any of the first arguments
    };

    void note(const std::string& function, const Words& command);

    std::map<std::string, Body, std::less<>> bodies_;
};

} // namespace lol::guards
