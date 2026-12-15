#pragma once

// The tool trait, the per-call context and the registry. Every built-in and MCP tool is a Tool;
// the agent reaches them only through an Executor (executor.hpp).

#include "lol/tools/result.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

struct Services;
struct AgentState;
class StepBudget;

using Args = boost::json::object;

// Everything one tool call may touch. Built by the agent per call; references outlive the call.
struct Ctx {
    std::filesystem::path cwd{};         // the session cwd; bash moves it when a command cd's
    std::filesystem::path repo_root{};   // git root, empty outside a repo
    std::filesystem::path scratch_dir{}; // tmp/lol (config::project decides where)
    std::string session_id{};
    std::string call_id{};
    Services& services;         // process-wide: tasks, path locks, heavy, web, forge, skills
    AgentState& agent;          // this agent run: file state, todo, done-when, reminders
    StepBudget* step = nullptr; // the model step this call belongs to (60 KB shared cap)
    // files_owned enforcement for subagents: empty = may write anywhere.
    std::function<std::expected<void, std::string>(const std::filesystem::path&)> may_write{};

    // A tool path argument resolved against the session cwd, lexically normalised.
    [[nodiscard]] std::filesystem::path resolve(std::string_view path) const;
};

using RunFn = std::function<boost::asio::awaitable<ToolResult>(const Args&, Ctx&)>;

struct Tool {
    std::string name{};
    std::string description{};
    boost::json::object schema{}; // JSON Schema of the arguments ({"type":"object",...})
    RunFn run{};
};

// Tools in registration order (the order is part of the cached prompt prefix: keep it stable).
class Registry {
public:
    // A second tool with the same name replaces nothing: it is an error the caller must handle.
    [[nodiscard]] std::expected<void, std::string> add(Tool tool);
    // Drops every tool whose name starts with prefix (an MCP server going away).
    void remove_prefix(std::string_view prefix);

    [[nodiscard]] const Tool* find(std::string_view name) const;

    [[nodiscard]] std::span<const Tool> all() const { return tools_; }

    [[nodiscard]] std::vector<std::string> names() const;
    // [{name, description, input_schema}] in registration order, for the provider request.
    [[nodiscard]] boost::json::array definitions() const;

private:
    std::vector<Tool> tools_;
};

// Tool-call repair (contracts § 3): the tool name by alias, then case-, then separator-insensitive;
// arguments coerced to the schema (stringified JSON, "20" → 20, "true" → true, null → omitted).
struct Repaired {
    const Tool* tool = nullptr;
    Args args{};
};

// Parses a JSON Schema literal written in a tool's source; a typo is a programming error caught by
// the registry test, so this aborts with the message instead of returning.
[[nodiscard]] boost::json::object schema(std::string_view json_text);

[[nodiscard]] std::expected<Repaired, std::string>
repair(const Registry& registry, std::string_view name, const boost::json::value& raw_args);

// Validates already-repaired args against a schema; the error names the field and the schema.
[[nodiscard]] std::expected<void, std::string> validate(const boost::json::object& schema,
                                                        const Args& args);

} // namespace lol::tools
