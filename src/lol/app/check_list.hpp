#pragma once

#include "lol/app/tool_facts.hpp"
#include "lol/tools/services.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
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

    // False when what is known of the same check is of newer files: that stands. One whose end
    // nobody knows takes the older result away.
    [[nodiscard]] bool
    ran(const CheckFact& check, std::uint64_t started, std::chrono::milliseconds took);

    // In the order they ran.
    [[nodiscard]] std::vector<Check> checks() const;

private:
    struct Entry {
        std::string command;
        int exit = 0;
        std::uint64_t started = 0; // changes() then
        std::chrono::milliseconds took{};
    };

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
