#pragma once

#include "lol/provider/message.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// What a finished tool call did to pull requests, or may have done, read from the call and its
// result text alone. What the line hides is told as such, never left out: who has a forge to ask
// settles it (shell_prs), and else the report says that nobody knows.
namespace lol::app {

struct PrAct {
    enum class Did : std::uint8_t {
        opened,
        merged,
        asked, // `gh pr merge` in bash: GitHub may queue it, so its exit code is no merge
    };

    Did did = Did::opened;
    int number = 0;        // 0: neither the line nor what it printed says which
    std::string repo{};    // `o/r` (`host/o/r` off github.com), as the line or a URL has it
    bool named = false;    // the line names the repo itself: it may be any
    std::string dir{};     // where its command ran, seen from the one the line begins in (empty)
    bool sure = true;      // false: the line hides whether it worked
    std::string command{}; // as written, with what hides it, for who says that nobody knows
    std::string url{};
    std::string base{};     // of one that pr_write opened
    std::string head_sha{}; // of one that pr_write merged

    bool operator==(const PrAct&) const = default;
};

[[nodiscard]] std::vector<PrAct> pr_acts(const provider::ToolCall& call,
                                         const provider::ToolResult& result);

// `https://github.com/o/r/pull/7` and what may follow the number; number 0 for any other text.
struct PullUrl {
    std::string repo{};
    int number = 0;
};

[[nodiscard]] PullUrl pull_url(std::string_view text);

} // namespace lol::app
