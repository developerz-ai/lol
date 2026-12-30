#pragma once

// The tool trait, the per-call context and the registry. Every built-in and MCP tool is a Tool;
// the agent reaches them only through an Executor (executor.hpp).

#include "lol/tools/result.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools {

struct Services;
struct AgentState;
class StepBudget;

using Args = boost::json::object;

// Which actions an agent may run (contracts § 3c tiers): main gets every action; read_only
// (explore and review subagents) gets read actions only, and write tools are not registered.
enum class Tier : std::uint8_t { main, read_only };

// One action of a multi-action tool (an `action` enum in one flat object, never a union).
struct Action {
    std::string_view name{};
    bool read_only = true;
};

// The actions `tier` may run, in declaration order.
[[nodiscard]] std::vector<std::string_view> allowed_actions(std::span<const Action> actions,
                                                            Tier tier);

// Sets schema.properties.action.enum to `allowed` (the schema's own description stays).
void set_action_enum(boost::json::object& schema, std::span<const std::string_view> allowed);

// The call's action: given → one of `allowed`, else an error that lists them, and for an action the
// tool has but the tier lacks says why and what to do instead; absent → `fallback` (an empty
// fallback means the action is required, and the error says so).
[[nodiscard]] std::expected<std::string, std::string>
resolve_action(const Args& args,
               std::string_view tool,
               std::span<const Action> actions,
               std::span<const std::string_view> allowed,
               std::string_view fallback);

// The lines the user typed that this agent has not read, for a call that would keep it from them
// for long. Both empty: nobody types to it.
struct UserLines {
    std::function<bool()> waiting{}; // asked from any thread
    // `wake` is called at each new one, on whatever thread it came in on, until the hold goes; one
    // call may still be under way then.
    std::function<std::shared_ptr<void>(std::function<void()> wake)> listen{};
};

// Everything one tool call may touch. Built by the agent per call; references outlive the call.
struct Ctx {
    std::filesystem::path cwd{};         // the session cwd; bash moves it when a command cd's
    std::filesystem::path repo_root{};   // git root, empty outside a repo
    std::filesystem::path scratch_dir{}; // tmp/lol (config::project decides where)
    std::filesystem::path scratchpad{};  // the session's, deleted when lol exits (07 § Where)
    std::string session_id{};
    std::string call_id{};
    Services& services;         // process-wide: tasks, path locks, heavy, web, forge, skills
    AgentState& agent;          // this agent run: file state, todo, done-when, reminders
    StepBudget* step = nullptr; // the model step this call belongs to (60 KB shared cap)
    // The model's context window in tokens (0 = unknown): read's page and the step cap scale with
    // it.
    std::size_t context_window = 0;
    // files_owned enforcement for subagents: empty = may write anywhere.
    std::function<std::expected<void, std::string>(const std::filesystem::path&)> may_write{};
    UserLines user{};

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
    std::string note{}; // arguments dropped on purpose (`timeout`), said in the result
};

struct RepairedArgs {
    Args args{};
    std::string note{};
};

// Parses a JSON Schema literal written in a tool's source; a typo is a programming error caught by
// the registry test, so this aborts with the message instead of returning.
[[nodiscard]] boost::json::object schema(std::string_view json_text);

[[nodiscard]] std::expected<Repaired, std::string> repair(const Registry& registry,
                                                          std::string_view name,
                                                          const boost::json::value& raw_args,
                                                          const config::Scrubber* known = nullptr);
// The arguments half of repair(), for a tool outside the registry (the agent's own `task`).
[[nodiscard]] std::expected<RepairedArgs, std::string> repair_args(
    const Tool& tool, const boost::json::value& raw_args, const config::Scrubber* known = nullptr);
// The one of `names` a called name means (alias, case, separators), or why there is none.
[[nodiscard]] std::expected<std::string, std::string> meant_name(std::span<const std::string> names,
                                                                 std::string_view called);
// The tool a called name means (alias, case, separators), or null when none or several.
[[nodiscard]] const Tool* resolve_tool(const Registry& registry, std::string_view name);

// Validates already-repaired args against a schema; the error names the field and the schema.
[[nodiscard]] std::expected<void, std::string> validate(const boost::json::object& schema,
                                                        const Args& args);

} // namespace lol::tools
