#pragma once

#include "lol/agent/ownership.hpp"
#include "lol/agent/ports.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// What changed in a checkout while an agent ran, and whose change it was: `bash` can write
// anywhere, so the tree is compared after the fact and reported, not blocked (05 § Limits).
namespace lol::agent {

// The checkout: its root, HEAD, and every dirty or untracked path (root-relative, git status -z)
// → content hash (0 = gone). A file lol itself prints into (`lol -p … > out.txt`) is left out.
// `staged`: the index entry of those whose staged version is not the one in the tree.
struct TreeState {
    std::filesystem::path top;
    std::string head;
    std::map<std::string, std::uint64_t, std::less<>> files;
    std::map<std::string, std::string, std::less<>> staged; // where the index has its own version
    std::set<std::string, std::less<>> unstaged;            // changed, and not in the index
};

[[nodiscard]] boost::asio::awaitable<TreeState> tree_state(Shell& shell, std::filesystem::path cwd);

struct Changes {
    // One no other agent's edit tool made: a command's, or this agent's.
    struct Outside {
        std::string path;                 // root-relative
        std::optional<std::string> owner; // another agent that holds it now, or whose edit is gone
    };

    std::vector<std::string> inside; // in the agent's claim
    std::vector<Outside> outside;
};

// What changed between two states (commits too) while `agent` ran. `claims`: it holds a claim.
// `since`: Ownership::writes() as it began.
[[nodiscard]] boost::asio::awaitable<Changes> changes_between(Shell& shell,
                                                              const Ownership& ownership,
                                                              std::string agent,
                                                              bool claims,
                                                              const TreeState& before,
                                                              const TreeState& after,
                                                              std::uint64_t since);

} // namespace lol::agent
