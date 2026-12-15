#pragma once

// The built-in tools (contracts § 3, § 3a, § 3b). Each factory returns a Tool whose schema is the
// contract's argument list as JSON Schema; tests/tools_registry_test.cpp compares them with the
// doc.

#include "lol/tools/tool.hpp"

#include <expected>
#include <string>

namespace lol::tools {

struct Services;

[[nodiscard]] Tool bash_tool();
[[nodiscard]] Tool read_tool();
[[nodiscard]] Tool edit_tool();
[[nodiscard]] Tool write_tool();
[[nodiscard]] Tool grep_tool();
[[nodiscard]] Tool glob_tool();
[[nodiscard]] Tool todo_tool();
[[nodiscard]] Tool fetch_tool();
[[nodiscard]] Tool web_search_tool();
[[nodiscard]] Tool skill_tool();
[[nodiscard]] Tool done_when_tool();
[[nodiscard]] Tool undo_tool();

namespace forge {
[[nodiscard]] Tool pr_status_tool();
[[nodiscard]] Tool pr_wait_tool();
[[nodiscard]] Tool ci_logs_tool();
[[nodiscard]] Tool pr_threads_tool();
[[nodiscard]] Tool pr_reply_tool();
[[nodiscard]] Tool pr_merge_tool();
[[nodiscard]] Tool pr_create_tool();
} // namespace forge

struct BuiltinOptions {
    bool done_when = false; // /feature and -p only
    bool forge = false;     // the repo has a GitHub remote and `gh auth status` passed
};

// Registers the built-ins in their fixed order (part of the cached prompt prefix).
[[nodiscard]] std::expected<void, std::string> register_builtins(Registry& registry,
                                                                 BuiltinOptions options);

} // namespace lol::tools
