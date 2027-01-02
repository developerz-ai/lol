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
// Several calls in one, for a model that sends one per reply. The agent loop opens it into its
// calls (agent/batch.hpp); called by anything else, it refuses.
inline constexpr std::size_t kBatchMaxCalls = 10;
[[nodiscard]] Tool batch_tool();

namespace forge {
// contracts § 3b: `pr` reads (status, threads, logs, wait), `pr_write` acts (create, reply, merge).
[[nodiscard]] Tool pr_tool();
[[nodiscard]] Tool pr_write_tool();
} // namespace forge

// The standing tool block (contracts § 3c): the registry's definitions() as compact JSON, held
// under these by tests/tools_surface_test.cpp. Tokens ≈ bytes / 4 is an estimate, not a count.
// Measured 2026-12-17: 7,531 bytes for 13 tools (was 10,289 for 16). `batch` took 349 of them and
// the cap from 7,500: on glm-5.1 it raised calls per round trip from 2.3 to 3.3 (decision 009).
// Measured 2026-12-18: 7,948 bytes for 13 tools. grep {def, refs}, read {diff} and
// edit {paths, dry_run, regex} took 428 of them, each replacing several calls (decisions 009, 013).
// 2026-12-20, v1.1: 8,000 → 8,300 for bash {until} (decision 019), web {look} (018) and read's
// offset note: each replaces a poll loop or a second call.
// 2027-01-01, v1.19: 8,300 → 8,400 for `dir` of pr and pr_write: a PR of another repository, which
// the shell merges no more.
// Raise these only in a reviewed diff that says what the bytes buy.
inline constexpr std::size_t kToolBlockBudgetBytes = 8'400;
inline constexpr std::size_t kToolCountBudget = 13;

struct BuiltinOptions {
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
