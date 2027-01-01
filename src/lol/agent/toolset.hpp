#pragma once

#include "lol/agent/ports.hpp"

#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent {

// A tool the agent layer itself serves (task, send, done_when, set_models).
struct LocalTool {
    provider::ToolDef def;
    bool parallel_safe = false;
    bool own_bound = false; // Toolbox::own_bound
    std::function<boost::asio::awaitable<CallOutcome>(const provider::ToolCall&,
                                                      const CallContext&)>
        run;
};

// One agent's tool surface: the base toolbox (slice 06's registry) plus local tools, narrowed
// to what the role may use. defs() is the one list: what is not in it is refused, by any name the
// executor's repair would take for it, unless the base has come to offer it since.
class ToolSet final : public Toolbox {
public:
    ToolSet(Toolbox& base, std::vector<LocalTool> local);

    // Only these names stay visible and callable (a role's narrowing). Empty = everything.
    void allow_only(std::set<std::string, std::less<>> names);
    // These names are hidden and refused (`task` for subagents, edits for read-only roles).
    void deny(std::set<std::string, std::less<>> names);
    // Hidden like a denied one; a call still made gets `why`, the next step, as its error.
    void refuse(std::string name, std::string why);
    // Calls of this tool of the base run in `other`, which has one of the same name: one tool of
    // another tier (`mcp`, whose `call` a read-only agent may not use for all it could do).
    void route(std::string name, Toolbox& other);

    [[nodiscard]] std::vector<provider::ToolDef> defs() const override;
    [[nodiscard]] bool parallel_safe(const provider::ToolCall& call) const override;
    [[nodiscard]] bool own_bound(const provider::ToolCall& call) const override;

    void begin_turn(std::string_view agent) override {
        base_.begin_turn(agent);
        for (const auto& [name, other] : routed_) {
            other->begin_turn(agent);
        }
    }

    boost::asio::awaitable<void> begin_step(std::string_view agent) override {
        co_await base_.begin_step(agent);
    }

    void forget_reads(std::string_view agent,
                      std::span<const std::filesystem::path> paths) override {
        base_.forget_reads(agent, paths);
    }

    void forget_shown(std::string_view agent, std::span<const std::string> calls) override {
        base_.forget_shown(agent, calls);
    }

    boost::asio::awaitable<std::string>
    files_now(std::string_view agent, std::filesystem::path start, std::string since) override {
        co_return co_await base_.files_now(agent, std::move(start), std::move(since));
    }

    [[nodiscard]] std::filesystem::path cwd(std::string_view agent,
                                            const std::filesystem::path& start) override {
        return base_.cwd(agent, start);
    }

    [[nodiscard]] std::shared_ptr<tools::Reminders> reminders(std::string_view agent) override {
        return base_.reminders(agent);
    }

    boost::asio::awaitable<CallOutcome> call(const provider::ToolCall& call,
                                             const CallContext& ctx) override;

private:
    // Both take a tool's own name, in any case and with any separators.
    [[nodiscard]] bool visible(std::string_view name) const;
    // Is it in defs(), by just this name? What nearly every call is, and needs no list of them all.
    [[nodiscard]] bool offers(std::string_view name) const;
    [[nodiscard]] const LocalTool* local(std::string_view name) const;
    [[nodiscard]] CallOutcome refusal(const provider::ToolCall& call,
                                      std::span<const std::string> callable) const;

    Toolbox& base_;
    // Taken once: the tool block is part of the cached prefix, so it never changes mid-run.
    std::vector<provider::ToolDef> base_defs_;
    std::vector<LocalTool> local_;
    // Kept folded (lower case, no separators), as `visible` compares them.
    std::set<std::string, std::less<>> allow_;
    std::set<std::string, std::less<>> deny_;
    std::map<std::string, std::string, std::less<>> refused_; // name → why
    std::map<std::string, Toolbox*, std::less<>> routed_;     // by the name in defs()
};

// Tool names that change files; read-only roles never see them.
[[nodiscard]] bool is_edit_tool(std::string_view name);

} // namespace lol::agent
