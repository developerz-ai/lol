#include "lol/app/toolbox.hpp"

#include "lol/agent/files.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/workers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <stop_token>
#include <string>
#include <utility>

namespace lol::app {

bool only_reads(const provider::ToolCall& call) {
    if (call.name == "mcp") { // arguments that did not parse may hide a call
        return call.raw_args.empty() && !tools::mcp::is_call(call.args);
    }
    static constexpr std::array kReadOnly = {std::string_view{"read"},
                                             std::string_view{"grep"},
                                             std::string_view{"glob"},
                                             std::string_view{"web"},
                                             std::string_view{"skill"},
                                             std::string_view{"pr"}};
    return std::ranges::find(kReadOnly, call.name) != kReadOnly.end();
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
        if (where_.offered && !where_.offered(tool.name)) {
            continue;
        }
        out.push_back(provider::ToolDef{
            .name = tool.name, .description = tool.description, .schema = tool.schema});
    }
    return out;
}

bool RegistryToolbox::parallel_safe(const provider::ToolCall& call) const {
    return only_reads(call);
}

tools::AgentState& RegistryToolbox::state(std::string_view agent) {
    const std::scoped_lock lock(mutex_);
    auto it = states_.find(agent);
    if (it == states_.end()) {
        auto fresh = std::make_unique<tools::AgentState>();
        fresh->name = std::string{agent}; // disk-change reminders say whose edit it was
        it = states_.emplace(std::string{agent}, std::move(fresh)).first;
    }
    return *it->second;
}

// On the agent's own strand, before any tool call of the turn: nothing else touches its counter.
void RegistryToolbox::begin_turn(std::string_view agent) {
    ++state(agent).turn;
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

std::filesystem::path project_root(const std::filesystem::path& repo_root,
                                   const std::filesystem::path& cwd) {
    if (repo_root.empty()) {
        return repo_root;
    }
    const auto rel = cwd.lexically_normal().lexically_relative(
        (repo_root / ".claude" / "worktrees").lexically_normal());
    if (rel.empty() || rel == "." || rel.native().starts_with("..") ||
        rel.begin()->native().starts_with(".")) { // outside, the trash, or the dir itself
        return repo_root;
    }
    return repo_root / ".claude" / "worktrees" / *rel.begin();
}

boost::asio::awaitable<void> RegistryToolbox::begin_step(std::string_view agent) {
    if (where_.at_step) {
        auto look = [hook = where_.at_step, name = std::string(agent)](const std::stop_token&) {
            hook(name);
            return true; // offload hands back a value
        };
        co_await tools::offload(services_.blocking, std::move(look));
    }
    co_await tools::note_disk_changes(state(agent), services_.blocking);
}

void RegistryToolbox::forget_reads(std::string_view agent,
                                   std::span<const std::filesystem::path> paths) {
    auto& files = state(agent).files;
    for (const auto& p : paths) {
        files.forget(p);
    }
}

boost::asio::awaitable<agent::CallOutcome> RegistryToolbox::call(const provider::ToolCall& call,
                                                                 const agent::CallContext& ctx) {
    auto& agent_state = state(ctx.agent);
    const auto dir = cwd(ctx.agent, ctx.cwd);
    // Checked where the bytes land, after the executor repaired the call: a write tool by any
    // name, and `edit {file_path}`, meet the same file set.
    std::function<std::expected<void, std::string>(const std::filesystem::path&)> may_write;
    auto allowed = std::make_shared<std::vector<std::filesystem::path>>();
    if (ownership_ != nullptr) {
        may_write = [ownership = ownership_, agent = std::string(ctx.agent), allowed](
                        const std::filesystem::path& path) {
            auto ok = ownership->authorize(agent, path);
            if (ok) {
                allowed->push_back(path);
            }
            return ok;
        };
    }
    tools::Ctx tool_ctx{.cwd = dir,
                        .repo_root = project_root(where_.repo_root, ctx.cwd),
                        .scratch_dir = where_.scratch_dir,
                        .session_id = where_.session_id,
                        .call_id = call.id,
                        .services = services_,
                        .agent = agent_state,
                        .step = nullptr,
                        .context_window =
                            static_cast<std::size_t>(std::max<std::int64_t>(ctx.window, 0)),
                        .may_write = std::move(may_write)};
    // Unparseable streamed args reach the executor as a string: its repair pass owns them.
    const boost::json::value args =
        call.raw_args.empty() ? boost::json::value(call.args) : boost::json::value(call.raw_args);
    const bool known = registry_.find(call.name) != nullptr;
    auto ran = co_await executor_.dispatch(call.name, args, tool_ctx);
    auto& result = ran.result;
    // What each allowed write left: an audit tells it apart from a later change by a command.
    for (const auto& path : *allowed) {
        ownership_->landed(ctx.agent, path, agent::entry_fingerprint(path));
    }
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
                                 .image = std::move(image),
                                 .tool = std::move(ran.tool),
                                 .forget_paths = std::move(result.forget_on_spill)};
}

} // namespace lol::app
