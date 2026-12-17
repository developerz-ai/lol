#pragma once

// The built-in tools (contracts § 3, § 3a, § 3b). Each factory returns a Tool whose schema is the
// contract's argument list as JSON Schema; tests/tools_registry_test.cpp compares them with the
// doc.

#include "lol/tools/tool.hpp"

#include <cstddef>
#include <expected>
#include <string>
#include <vector>

namespace lol::tools {

struct Services;

[[nodiscard]] Tool bash_tool();
[[nodiscard]] Tool read_tool();
[[nodiscard]] Tool edit_tool();
[[nodiscard]] Tool write_tool();
[[nodiscard]] Tool grep_tool();
[[nodiscard]] Tool glob_tool();
[[nodiscard]] Tool todo_tool();
[[nodiscard]] Tool web_tool(); // read-only: fetch or search (contracts § 3a)
[[nodiscard]] Tool skill_tool();
[[nodiscard]] Tool done_when_tool();

namespace forge {
// contracts § 3b: `pr` reads (status, threads, logs, wait), `pr_write` acts (create, reply, merge).
[[nodiscard]] Tool pr_tool();
[[nodiscard]] Tool pr_write_tool();
} // namespace forge

// The standing tool block (contracts § 3c): the registry's definitions() as compact JSON, held
// under these by tests/tools_surface_test.cpp. Tokens ≈ bytes / 4 is an estimate, not a count.
// Measured 2026-12-17: 7,358 bytes for 13 tools (was 10,289 for 16). Raise these only in a reviewed
// diff that says what the bytes buy.
inline constexpr std::size_t kToolBlockBudgetBytes = 7'500;
inline constexpr std::size_t kToolCountBudget = 13;

struct BuiltinOptions {
    bool done_when = false; // /feature and -p only
    bool forge = false;     // the repo has a GitHub remote and gh is logged in to github.com
    Tier tier = Tier::main; // read_only: read tools and read actions only
};

// Registers the built-ins in their fixed order (part of the cached prompt prefix).
[[nodiscard]] std::expected<void, std::string> register_builtins(Registry& registry,
                                                                 BuiltinOptions options);

// "<tool> needs <service>" for every registered tool whose collaborator is missing. A null service
// makes the tool answer "not available" for ever, so a session with one refuses to start.
[[nodiscard]] std::vector<std::string> unmet_needs(const Registry& registry,
                                                   const Services& services);

} // namespace lol::tools
