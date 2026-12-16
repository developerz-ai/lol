#include "lol/app/toolbox.hpp"

#include <array>
#include <utility>

namespace lol::app {

bool is_read_only_tool(std::string_view name) {
    static constexpr std::array kReadOnly = {std::string_view{"read"},
                                             std::string_view{"grep"},
                                             std::string_view{"glob"},
                                             std::string_view{"web"},
                                             std::string_view{"skill"},
                                             std::string_view{"pr"},
                                             std::string_view{"mcp_list_tools"},
                                             std::string_view{"mcp_describe_tools"},
                                             std::string_view{"mcp_fetch_result"}};
    return std::ranges::find(kReadOnly, name) != kReadOnly.end();
}

RegistryToolbox::RegistryToolbox(const tools::Registry& registry,
                                 tools::Executor& executor,
                                 tools::Services& services,
                                 Where where)
    : registry_(registry), executor_(executor), services_(services), where_(std::move(where)) {
}

std::vector<provider::ToolDef> RegistryToolbox::defs() const {
    std::vector<provider::ToolDef> out;
    out.reserve(registry_.all().size());
    for (const auto& tool : registry_.all()) {
        out.push_back(provider::ToolDef{
            .name = tool.name, .description = tool.description, .schema = tool.schema});
    }
    return out;
}

bool RegistryToolbox::parallel_safe(std::string_view name) const {
    return is_read_only_tool(name);
}

tools::AgentState& RegistryToolbox::state(std::string_view agent) {
    const std::scoped_lock lock(mutex_);
    auto it = states_.find(agent);
    if (it == states_.end()) {
        auto fresh = std::make_unique<tools::AgentState>();
        fresh->name = std::string{agent};
        it = states_.emplace(std::string{agent}, std::move(fresh)).first;
    }
    return *it->second;
}

// On the agent's own strand, before any tool call of the turn: nothing else touches its counter.
void RegistryToolbox::begin_turn(std::string_view agent) {
    ++state(agent).turn;
}

void RegistryToolbox::begin_step(std::string_view agent) {
    ++state(agent).step;
}

// A directory that is gone since (a removed worktree) is no place to run anything in.
std::filesystem::path RegistryToolbox::cwd(std::string_view agent,
                                           const std::filesystem::path& start) {
    const auto& moved = state(agent).cwd;
    std::error_code ec;
    return !moved.empty() && std::filesystem::is_directory(moved, ec) ? moved : start;
}

std::shared_ptr<tools::Reminders> RegistryToolbox::reminders(std::string_view agent) {
    return state(agent).reminders;
}

boost::asio::awaitable<agent::CallOutcome> RegistryToolbox::call(const provider::ToolCall& call,
                                                                 const agent::CallContext& ctx) {
    auto& agent_state = state(ctx.agent);
    const auto dir = cwd(ctx.agent, ctx.cwd);
    tools::Ctx tool_ctx{.cwd = dir,
                        .repo_root = where_.repo_root,
                        .scratch_dir = where_.scratch_dir,
                        .session_id = where_.session_id,
                        .call_id = call.id,
                        .services = services_,
                        .agent = agent_state,
                        .step = nullptr,
                        .may_write = {}};
    // Unparseable streamed args reach the executor as a string: its repair pass owns them.
    const boost::json::value args =
        call.raw_args.empty() ? boost::json::value(call.args) : boost::json::value(call.raw_args);
    const bool known = registry_.find(call.name) != nullptr;
    auto result = co_await executor_.call(call.name, args, tool_ctx);
    if (tool_ctx.cwd != dir) { // only bash moves it, and bash runs alone in its step
        agent_state.cwd = tool_ctx.cwd;
    }
    // Unknown tools and args that fail schema repair count toward the agent's model switch.
    const bool malformed = result.is_error && (!known || !call.raw_args.empty());
    std::optional<provider::Image> image;
    if (result.image) {
        image = provider::Image{.media_type = std::move(result.image->media_type),
                                .base64 = std::move(result.image->base64)};
    }
    co_return agent::CallOutcome{.result =
                                     provider::ToolResult{.call_id = call.id,
                                                          .content = std::move(result.content),
                                                          .is_error = result.is_error},
                                 .malformed = malformed,
                                 .image = std::move(image)};
}

} // namespace lol::app
