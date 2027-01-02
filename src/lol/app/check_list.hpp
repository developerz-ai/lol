#pragma once

#include "lol/agent/command_log.hpp"
#include "lol/agent/evidence.hpp"
#include "lol/app/so_far.hpp"
#include "lol/app/tool_facts.hpp"
#include "lol/app/tree_print.hpp"
#include "lol/tools/services.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

using tools::Still;

struct Standing {
    Still still = Still::unknown;
    Files files{};     // changed since the check; when unknown: while it ran
    Files committed{}; // those of them HEAD has: the names of others are nobody else's to read
    std::string why{}; // unknown, and not for the files
    bool broken_here = false;    // when red: agent::CheckFact::broken
    std::filesystem::path top{}; // agent::CheckFact::top
};

// `src/a.cpp, src/b.cpp, src/c.cpp and 2 more`
[[nodiscard]] std::string named(const Files& files);
// `, before the last change: src/a.cpp`, `, not known whether it still holds: …`; empty: it holds.
[[nodiscard]] std::string standing_text(const Standing& standing);

// The checks a run made (a test, a build, the repo's gate), the newest result of each command, and
// how each stands to the files. One record for all who tell of it: the done report's `verified`,
// the gate of a PR, the receipt in its body, the judge. Not thread-safe.
class CheckList {
public:
    struct Check {
        std::string command; // cut to a name for a row
        std::string whole{}; // and as it was run
        std::string line{};  // the bash call it was on, whole
        int exit = 0;
        bool suite = false;  // CheckFact::suite
        bool absent = false; // CheckFact::absent
        std::chrono::milliseconds took{};
        Standing standing{};
        std::uint64_t as_of = 0; // Ran::as_of, or that of a later look
        agent::CallRef call{};
    };

    // The files of one checkout the check ran in, as it began and when it had ended.
    struct Look {
        std::optional<TreePrint> before{};
        std::optional<TreePrint> after{};
        Files during{};    // what is not the same in the two
        std::string why{}; // there is no such look
    };

    // What is not now as it was in each.
    struct Since {
        Files before{};
        Files after{};
    };

    struct Ran {
        std::string line{};
        std::uint64_t started = 0; // in the order the calls did
        std::chrono::milliseconds took{};
        std::vector<Look> looks{};
        bool beside = false;     // somebody else was at work in a checkout of it
        std::uint64_t as_of = 0; // how many calls that may write had begun when it ended
        agent::CallRef call{};
    };

    struct Entry {
        CheckFact check;
        Ran ran{};
        std::vector<std::string> checks{}; // in the command: `make a && make b` is of two
        // When it is red: what the first of its red runs in a row ran on; empty: not known.
        std::vector<TreePrint> red_on{};
        Standing standing{};
    };

    // The line that started later stands, whichever ends last: over the same line, when it passed
    // over one whose checks are all in it, and when it did not over a pass of any of them. A red
    // `make a && make b` stays when only `make b` passes later, and a red `make b` when `make a`
    // of that line fails before it. False when `check` is overruled.
    [[nodiscard]] bool ran(const CheckFact& check, Ran ran);

    [[nodiscard]] const std::vector<Entry>& entries() const { return entries_; }

    // How the check that began as `entry` did stands; nothing when a newer one took its place.
    void stands(const Entry& entry, Standing standing, std::uint64_t as_of);

    // other_run() of a call that began as the `started`th.
    void other(const CheckFact& run, std::uint64_t started);

    // In the order they ran, without those whose end nobody knows.
    [[nodiscard]] std::vector<Check> checks() const;
    // Those: whole suites and gates on the files as they are now. A single test, or an older one,
    // only when nothing else was checked, the last of them. Behind them a red other() when no check
    // began after it, with its exit code and no `hidden_by`.
    [[nodiscard]] std::vector<PastCheck> hidden() const;

private:
    [[nodiscard]] static bool overrules(const Entry& newer, const Entry& older);

    struct Other {
        PastCheck run;
        std::uint64_t started = 0;
    };

    std::vector<Entry> entries_;
    std::optional<Other> other_{}; // the newest
};

// `since`: one for each look, or why there is none.
[[nodiscard]] Standing standing_of(const CheckFact& check,
                                   const CheckList::Ran& ran,
                                   std::span<const Told<CheckList::Since>> since);

// A check that a stop ended, `after` it began: neither green nor red, and no result was hidden.
[[nodiscard]] PastCheck cut_off(std::string_view command, std::chrono::milliseconds after);
[[nodiscard]] bool was_cut_off(const PastCheck& check);

// The checks as the closing report tells them, the newest last and only the last few of each, but
// every one that is red and not known to hold. What is not known of a suite is no news once the
// same one, however loud (`-v`, `-x`), is green.
struct CheckRows {
    std::vector<std::string> failed;   // red on the files as they are: `make lint (exit 2)`
    std::vector<std::string> verified; // green on them: `make test`
    // Nobody can tell, and why. Several with one reason are one row, a line for each under it.
    std::vector<std::string> unknown;
};

// `earlier`: from before the run last stopped.
[[nodiscard]] CheckRows rows_of(std::span<const CheckList::Check> checks,
                                std::span<const PastCheck> hidden,
                                std::span<const PastCheck> earlier);

// The same for main after a compaction (agent::Pins::checks): `red: make lint (exit 2)`, the red
// ones first. What they said went with the conversation.
[[nodiscard]] std::vector<std::string> as_pins(const CheckRows& rows);

// For the judge: each call with a check, by its whole line; of several checks in it the worst. The
// same line of two calls is two: each ran on its own files, maybe in another worktree.
[[nodiscard]] std::vector<agent::CheckFact> for_judge(std::span<const CheckList::Check> checks);

// `checks` as a public page may show them (contracts § 3b, the receipt): the repo's gate first,
// then the newest first; `scrub` takes the keys out, and `home` is written `~`.
[[nodiscard]] std::vector<tools::CheckRecord>
receipts(std::span<const CheckList::Check> checks,
         std::span<const std::string> gates,
         std::string_view home,
         const std::function<std::string(std::string_view)>& scrub);

} // namespace lol::app
