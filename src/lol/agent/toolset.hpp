#pragma once

#include "lol/agent/ports.hpp"

#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent {

// A tool the agent layer itself serves (task, send, done_when, set_models).
struct LocalTool {
    provider::ToolDef def;
    bool parallel_safe = false;
    std::function<boost::asio::awaitable<CallOutcome>(const provider::ToolCall&,
                                                      const CallContext&)>
        run;
};

// One agent's tool surface: the base toolbox (slice 06's registry) plus local tools, narrowed
// to what the role may use. Unknown names go to the base, which owns repair and the
// "unknown tool" answer.
class ToolSet final : public Toolbox {
public:
    ToolSet(Toolbox& base, std::vector<LocalTool> local);

    // Only these names stay visible and callable (a role's narrowing). Empty = everything.
    void allow_only(std::set<std::string, std::less<>> names);
    // These names are hidden and refused (`task` for subagents, edits for read-only roles).
    void deny(std::set<std::string, std::less<>> names);

    [[nodiscard]] std::vector<provider::ToolDef> defs() const override;
    [[nodiscard]] bool parallel_safe(const provider::ToolCall& call) const override;

    void begin_turn(std::string_view agent) override { base_.begin_turn(agent); }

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
    [[nodiscard]] bool visible(std::string_view name) const;

    Toolbox& base_;
    // Taken once: the tool block is part of the cached prefix, so it never changes mid-run.
    std::vector<provider::ToolDef> base_defs_;
    std::vector<LocalTool> local_;
    std::set<std::string, std::less<>> allow_;
    std::set<std::string, std::less<>> deny_;
};

// Tool names that change files; read-only roles never see them.
[[nodiscard]] bool is_edit_tool(std::string_view name);

} // namespace lol::agent
