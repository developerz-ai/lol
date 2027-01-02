#include "lol/app/toolbox.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/mailbox.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/workers.hpp"

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <iterator>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

// A command that only looks: one program from a short list, plain words only (no redirect, pipe,
// list, substitution or expansion: any of those may act), and none of the flags that write.
bool looks_only(std::string_view command) {
    if (command.empty() ||
        command.find_first_of(";&|<>$`()\n\\{}*?[]!#=") != std::string_view::npos) {
        return false;
    }
    std::vector<std::string_view> words;
    for (std::size_t at = 0; at < command.size();) {
        const auto start = command.find_first_not_of(" \t", at);
        if (start == std::string_view::npos) {
            break;
        }
        const auto end = std::min(command.find_first_of(" \t", start), command.size());
        words.push_back(command.substr(start, end - start));
        at = end;
    }
    if (words.empty() || std::ranges::any_of(words, [](std::string_view w) {
            return w.starts_with('"') || w.starts_with('\'') || w.starts_with('~') ||
                   w == "-delete" || w == "-exec" || w == "-execdir" || w == "-ok" ||
                   w.starts_with("-fprint") || w == "-fls" || w.starts_with("--output") ||
                   w.starts_with("--pre") || w == "-o";
        })) {
        return false;
    }
    static constexpr std::array kPrograms = {std::string_view{"ls"},
                                             std::string_view{"pwd"},
                                             std::string_view{"cat"},
                                             std::string_view{"head"},
                                             std::string_view{"tail"},
                                             std::string_view{"wc"},
                                             std::string_view{"stat"},
                                             std::string_view{"file"},
                                             std::string_view{"rg"},
                                             std::string_view{"grep"},
                                             std::string_view{"find"},
                                             std::string_view{"which"}};
    // `file -C` compiles a magic file: it writes `<name>.mgc`.
    if (words[0] == "file" && std::ranges::any_of(words, [](std::string_view w) {
            return w == "--compile" ||
                   (w.starts_with('-') && !w.starts_with("--") && w.contains('C'));
        })) {
        return false;
    }
    if (std::ranges::find(kPrograms, words[0]) != kPrograms.end()) {
        return true;
    }
    static constexpr std::array kGit = {std::string_view{"status"},
                                        std::string_view{"log"},
                                        std::string_view{"diff"},
                                        std::string_view{"show"},
                                        std::string_view{"rev-parse"},
                                        std::string_view{"ls-files"},
                                        std::string_view{"blame"}};
    return words[0] == "git" && words.size() > 1 && std::ranges::find(kGit, words[1]) != kGit.end();
}

bool reads(std::string_view name, const provider::ToolCall& call) {
    if (name == "mcp") { // arguments that did not parse may hide a call
        return call.raw_args.empty() && !tools::mcp::is_call(call.args);
    }
    if (name == "bash") {
        const auto* command = call.raw_args.empty() ? call.args.if_contains("command") : nullptr;
        return command != nullptr && command->is_string() && looks_only(command->get_string());
    }
    static constexpr std::array kReadOnly = {std::string_view{"read"},
                                             std::string_view{"grep"},
                                             std::string_view{"glob"},
                                             std::string_view{"web"},
                                             std::string_view{"skill"},
                                             std::string_view{"pr"}};
    return std::ranges::find(kReadOnly, name) != kReadOnly.end();
}

} // namespace

bool only_reads(const provider::ToolCall& call) {
    return reads(call.name, call);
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
        if (!why_not(tool.name).empty()) {
            continue;
        }
        out.push_back(provider::ToolDef{
            .name = tool.name, .description = tool.description, .schema = tool.schema});
    }
    return out;
}

std::string RegistryToolbox::why_not(std::string_view name) const {
    const auto* tool = tools::resolve_tool(registry_, name);
    return tool != nullptr && where_.withheld ? where_.withheld(tool->name) : std::string{};
}

bool RegistryToolbox::parallel_safe(const provider::ToolCall& call) const {
    // By the tool the name means: a `Read` reads as `read` does.
    const auto* tool = tools::resolve_tool(registry_, call.name);
    return reads(tool != nullptr ? std::string_view(tool->name) : std::string_view(call.name),
                 call);
}

bool RegistryToolbox::own_bound(const provider::ToolCall& call) const {
    const auto* tool = tools::resolve_tool(registry_, call.name);
    const std::string_view name = tool != nullptr ? std::string_view(tool->name) : call.name;
    return name == "web" || name == "pr" || name == "mcp";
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

void RegistryToolbox::forget_shown(std::string_view agent, std::span<const std::string> calls) {
    state(agent).files.forget_shown(calls);
}

boost::asio::awaitable<std::string>
RegistryToolbox::files_now(std::string_view agent, std::filesystem::path start, std::string since) {
    if (!where_.files_now) {
        co_return std::string{};
    }
    std::stop_token asked;
    auto look = [&, dir = cwd(agent, start)](const std::stop_token& stop) {
        asked = stop;
        return where_.files_now(dir, since, stop);
    };
    auto files = co_await tools::offload(services_.blocking, std::move(look));
    if (asked.stop_requested()) { // offload has used the stop up: whoever asked would go on
        throw boost::system::system_error(boost::asio::error::operation_aborted);
    }
    co_return files;
}

// The pool's function is over before this frame is, also when the call is cancelled. False then:
// offload has used that stop up, and what comes next would not hear of it.
boost::asio::awaitable<bool> RegistryToolbox::look_around(const provider::ToolCall& call,
                                                          std::string_view agent,
                                                          const std::filesystem::path& cwd,
                                                          const std::string* result) {
    std::stop_token asked;
    if (where_.around && (call.name == "bash" || call.name == "pr" || call.name == "pr_write")) {
        auto look = [&, name = std::string(agent)](const std::stop_token& stop) {
            asked = stop;
            where_.around(name, call.id, cwd, result, stop);
            return true; // offload hands back a value
        };
        co_await tools::offload(services_.blocking, std::move(look));
    }
    co_return !asked.stop_requested();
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
    tools::UserLines user;
    if (ctx.inbox) {
        user = {.waiting = [box = ctx.inbox] { return box->user_waits(); },
                .listen = [box = ctx.inbox](
                              std::function<void()> wake) { return box->listen(std::move(wake)); }};
    }
    tools::Ctx tool_ctx{.cwd = dir,
                        .repo_root = project_root(where_.repo_root, ctx.cwd),
                        .scratch_dir = where_.scratch_dir,
                        .scratchpad = where_.scratchpad,
                        .session_id = where_.session_id,
                        .call_id = call.id,
                        .services = services_,
                        .agent = agent_state,
                        .step = nullptr,
                        .context_window =
                            static_cast<std::size_t>(std::max<std::int64_t>(ctx.window, 0)),
                        .may_write = std::move(may_write),
                        .user = std::move(user)};
    // Unparseable streamed args reach the executor as a string: its repair pass owns them.
    const boost::json::value args =
        call.raw_args.empty() ? boost::json::value(call.args) : boost::json::value(call.raw_args);
    const bool known = tools::resolve_tool(registry_, call.name) != nullptr;
    if (!co_await look_around(call, ctx.agent, dir, nullptr)) {
        throw boost::system::system_error(boost::asio::error::operation_aborted);
    }
    auto ran = co_await executor_.dispatch(call.name, args, tool_ctx);
    auto& result = ran.result;
    (void)co_await look_around(call, ctx.agent, dir, &result.content); // it ran: its result stays
    // What each allowed write left: an audit tells it apart from a later change by a command.
    for (const auto& path : *allowed) {
        ownership_->landed(ctx.agent, path, agent::entry_fingerprint(path));
    }
    if (tool_ctx.cwd != dir) { // only bash moves it, and bash runs alone in its step
        agent_state.cwd = tool_ctx.cwd;
    }
    // Unknown tools and args that fail schema repair count toward the agent's model switch.
    const bool malformed = result.is_error && (!known || !call.raw_args.empty());
    const auto shown = [](tools::Image& image) {
        return provider::Image{.media_type = std::move(image.media_type),
                               .base64 = std::move(image.base64)};
    };
    std::optional<provider::Image> image;
    if (result.image) {
        image = shown(*result.image);
    }
    std::vector<provider::Image> more;
    std::ranges::transform(result.more_images, std::back_inserter(more), shown);
    co_return agent::CallOutcome{.result =
                                     provider::ToolResult{.call_id = call.id,
                                                          .content = std::move(result.content),
                                                          .is_error = result.is_error},
                                 .malformed = malformed,
                                 .image = std::move(image),
                                 .tool = std::move(ran.tool),
                                 .forget_paths = std::move(result.forget_on_spill),
                                 .waited = result.waited,
                                 .let_go = result.let_go,
                                 .more_images = std::move(more)};
}

} // namespace lol::app
