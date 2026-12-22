#pragma once

#include "lol/app/tool_facts.hpp"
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

    // The files changed. A check that started before saw other ones, also when it ends later.
    void changed() { ++changes_; }

    // How often they have: what a call remembers when it starts.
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
    [[nodiscard]] bool ran(const CheckFact& check, Start start, std::chrono::milliseconds took);

    // In the order they ran, without those whose end nobody knows.
    [[nodiscard]] std::vector<Check> checks() const;

private:
    struct Entry {
        std::string command;
        std::optional<int> exit{};
        std::vector<std::string> checks{}; // in `command`: `make a && make b` is of two
        Start start{};
        std::chrono::milliseconds took{};
    };

    [[nodiscard]] static bool overrules(const Entry& newer, const Entry& older);

    std::vector<Entry> entries_;
    std::uint64_t changes_ = 0;
};

// `checks` as a public page may show them (contracts § 3b, the receipt): the repo's gate first,
// then the newest first; `scrub` takes the keys out, and `home` is written `~`.
[[nodiscard]] std::vector<tools::CheckRecord>
receipts(std::span<const CheckList::Check> checks,
         std::span<const std::string> gates,
         std::string_view home,
         const std::function<std::string(std::string_view)>& scrub);

} // namespace lol::app
