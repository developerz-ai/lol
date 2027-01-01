#pragma once

#include "lol/agent/ports.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/app/pr_acts.hpp"
#include "lol/app/so_far.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The pull requests of another repo (`-R o/r`, a `dir` of pr_write), and those that shell lines
// opened without saying which: a URL in a variable. GitHub is asked about them once, when the run
// ends. It tells by login and time, so where more PRs fit than there are lines, one is of another
// lol; that, and what GitHub does not tell either, is listed as unknown.
namespace lol::app {

class ShellPrs {
public:
    using Time = std::chrono::system_clock::time_point;

    // One call to GitHub, about one repository.
    struct Question {
        std::string repo{};         // empty: the one of `dir`
        std::string dir{};          // empty: the run's own checkout
        std::vector<int> numbers{}; // of its own PRs

        [[nodiscard]] std::string command() const; // prints the answer on stdout
    };

    void begin(std::vector<OtherPr> others = {}, std::vector<std::string> unknown = {});

    // An act of a call that ran from `from` to `to`. `elsewhere`: the directory of another
    // checkout, absolute or as only the shell knows it; empty: this one. What it returns is the
    // run's own PR, for its ledger; the rest is kept here.
    [[nodiscard]] std::optional<agent::PrEntry>
    note(PrAct act, const std::string& elsewhere, Time from, Time to);

    // A PR of another repo as a call read it now: news of one listed here, and no claim to any.
    void read(OtherPr now);

    // The user may have merged one themselves, which no call tells: GitHub is asked about all that
    // are open.
    void user_merged() { user_merged_ = true; }

    // What to ask, given the run's own PRs; empty when nothing is open.
    [[nodiscard]] std::vector<Question> questions(std::span<const agent::PrEntry> own) const;
    // The run's own PRs that the answer tells of. One that cannot be read changes nothing.
    [[nodiscard]] std::vector<agent::PrEntry> answered(const Question& question,
                                                       std::string_view answer);

    [[nodiscard]] const std::vector<OtherPr>& others() const { return others_; }

    // A row each: `which PR was opened: url=$(gh pr create --fill)`.
    [[nodiscard]] std::vector<std::string> unknown() const;

private:
    struct Open {
        PrAct act;
        std::string dir{};  // as Question has it
        std::string from{}; // as GitHub writes a time; empty once its number is known
        std::string to{};
    };

    [[nodiscard]] bool is_home(std::string_view repo) const;
    [[nodiscard]] std::vector<OtherPr>::iterator find(const OtherPr& pr);
    void keep(OtherPr pr);

    std::string home_; // the checkout's own repo, once a URL or GitHub said it
    std::vector<OtherPr> others_;
    std::vector<Open> open_;
    std::vector<Open> told_;          // whose number is known: no other line's
    std::vector<std::string> before_; // rows from before the run last stopped
    bool user_merged_ = false;        // until GitHub has answered, also over the end of a run
};

} // namespace lol::app
