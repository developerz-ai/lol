#pragma once

#include "lol/app/tool_facts.hpp"
#include "lol/tools/services.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// The checks a run made (a test, a build, the repo's gate), the newest result of each command, and
// whether they still hold for the files as they are now. One record for all who tell of it: the
// done report's `verified`, the gate of a PR, the receipt in its body. Not thread-safe.
class CheckList {
public:
    struct Check {
        std::string command;
        int exit = 0;
        std::chrono::milliseconds took{};
        bool stale = false; // a file changed after it started
    };

    // The files of `tree` changed. A check of it that started before saw other ones, also when it
    // ends later; one of another tree did not.
    void changed(const std::string& tree) { last_[tree] = ++changes_; }

    [[nodiscard]] bool changed_since(const std::string& tree, std::uint64_t changes) const {
        const auto it = last_.find(tree);
        return it != last_.end() && it->second > changes;
    }

    // How often any did: what a call remembers when it starts.
    [[nodiscard]] std::uint64_t changes() const { return changes_; }

    struct Start {
        std::uint64_t changes = 0; // changes() then
        std::chrono::steady_clock::time_point at{};

        auto operator<=>(const Start&) const = default;
    };

    // The line that started later stands, whichever ends last: over the same line, when it passed
    // over one whose checks are all in it, and when it did not over a pass of any of them. A red
    // `make a && make b` stays when only `make b` passes later, and a red `make b` when `make a`
    // of that line fails before it. False when `check` is overruled.
    // `tree`: the checkout it ran in, which its name tells, too, when it is not the run's own.
    [[nodiscard]] bool
    ran(const CheckFact& check, std::string tree, Start start, std::chrono::milliseconds took);

    // In the order they ran, without those whose end nobody knows.
    [[nodiscard]] std::vector<Check> checks() const;

private:
    struct Entry {
        std::string command;
        std::string tree{};
        std::optional<int> exit{};
        std::vector<std::string> checks{}; // in `command`: `make a && make b` is of two
        Start start{};
        std::chrono::milliseconds took{};
    };

    [[nodiscard]] static bool overrules(const Entry& newer, const Entry& older);

    std::vector<Entry> entries_;
    std::uint64_t changes_ = 0;
    std::map<std::string, std::uint64_t> last_; // changes_ at the last one of each tree
};

// `checks` as a public page may show them (contracts § 3b, the receipt): the repo's gate first,
// then the newest first; `scrub` takes the keys out, and `home` is written `~`.
[[nodiscard]] std::vector<tools::CheckRecord>
receipts(std::span<const CheckList::Check> checks,
         std::span<const std::string> gates,
         std::string_view home,
         const std::function<std::string(std::string_view)>& scrub);

} // namespace lol::app
