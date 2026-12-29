#include "lol/agent/toolset.hpp"

#include "lol/agent/history.hpp"
#include "lol/tools/tool.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>

namespace lol::agent {

namespace {

// A name as the executor's repair compares it: case and separators do not count, so `PR_Write`
// and `pr-write` are `pr_write` here too, and a denied tool is denied by any spelling.
std::string fold(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (const char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return out;
}

std::set<std::string, std::less<>> folded(const std::set<std::string, std::less<>>& names) {
    std::set<std::string, std::less<>> out;
    for (const auto& n : names) {
        out.insert(fold(n));
    }
    return out;
}

} // namespace

ToolSet::ToolSet(Toolbox& base, std::vector<LocalTool> local)
    : base_(base), base_defs_(base.defs()), local_(std::move(local)) {
}

void ToolSet::allow_only(std::set<std::string, std::less<>> names) {
    allow_ = folded(names);
}

void ToolSet::deny(std::set<std::string, std::less<>> names) {
    deny_.merge(folded(names));
}

void ToolSet::refuse(std::string name, std::string why) {
    refused_.insert_or_assign(fold(name), std::move(why));
}

void ToolSet::route(std::string name, Toolbox& other) {
    routed_.insert_or_assign(std::move(name), &other);
}

bool ToolSet::visible(std::string_view name) const {
    const auto key = fold(name);
    if (deny_.contains(key) || refused_.contains(key)) {
        return false;
    }
    return allow_.empty() || allow_.contains(key);
}

bool ToolSet::offers(std::string_view name) const {
    const auto is = [name](const provider::ToolDef& def) { return def.name == name; };
    return visible(name) && (std::ranges::any_of(base_defs_, is) ||
                             std::ranges::any_of(local_, is, &LocalTool::def));
}

const LocalTool* ToolSet::local(std::string_view name) const {
    const auto key = fold(name);
    auto it =
        std::ranges::find_if(local_, [&](const LocalTool& t) { return fold(t.def.name) == key; });
    return it == local_.end() ? nullptr : &*it;
}

std::vector<provider::ToolDef> ToolSet::defs() const {
    std::vector<provider::ToolDef> out;
    for (const auto& d : base_defs_) {
        if (visible(d.name) && std::ranges::none_of(local_, [&](const LocalTool& t) {
                return t.def.name == d.name;
            })) {
            out.push_back(d);
        }
    }
    for (const auto& t : local_) {
        if (visible(t.def.name)) {
            out.push_back(t.def);
        }
    }
    return out;
}

bool ToolSet::parallel_safe(const provider::ToolCall& call) const {
    const auto* t = local(call.name);
    return t != nullptr ? t->parallel_safe : base_.parallel_safe(call);
}

bool ToolSet::own_bound(const provider::ToolCall& call) const {
    const auto* t = local(call.name);
    return t != nullptr ? t->own_bound : base_.own_bound(call);
}

// The base's reason when it has one (no forge here), else what the agent does have.
CallOutcome ToolSet::refusal(const provider::ToolCall& call,
                             std::span<const std::string> callable) const {
    auto why = base_.why_not(call.name);
    if (why.empty()) {
        why = std::format("tool {} is not available to this agent; available: {}",
                          call.name,
                          join(callable, ", "));
    }
    return CallOutcome{provider::ToolResult{call.id, std::move(why), true}, true};
}

boost::asio::awaitable<CallOutcome> ToolSet::call(const provider::ToolCall& asked,
                                                  const CallContext& ctx) {
    if (auto why = refused_.find(fold(asked.name)); why != refused_.end()) {
        co_return CallOutcome{provider::ToolResult{asked.id, why->second, true}};
    }
    std::optional<provider::ToolCall> renamed;
    if (!offers(asked.name)) {
        std::vector<std::string> callable;
        for (auto& d : defs()) {
            callable.push_back(std::move(d.name));
        }
        // What the base came to offer since (the first MCP server, added during the run) is called
        // by name at once: the list the model sees stays as it is until the next run.
        for (auto& d : base_.defs()) {
            if (visible(d.name) &&
                !std::ranges::contains(base_defs_, d.name, &provider::ToolDef::name)) {
                callable.push_back(std::move(d.name));
            }
        }
        const auto meant = tools::meant_name(callable, asked.name);
        if (!meant) {
            co_return refusal(asked, callable);
        }
        renamed = asked;
        renamed->name = *meant;
    }
    const auto& call = renamed ? *renamed : asked;
    if (const auto* t = local(call.name); t != nullptr) {
        // The same repair as every registry tool: aliases (`subagent_type` → `role`), coercion,
        // validation with a `Try:` that teaches the fix.
        const tools::Tool shape{
            .name = t->def.name, .description = {}, .schema = t->def.schema, .run = {}};
        const auto raw = call.raw_args.empty() ? boost::json::value(call.args)
                                               : boost::json::value(call.raw_args);
        auto repaired = tools::repair_args(shape, raw);
        if (!repaired) {
            co_return CallOutcome{provider::ToolResult{call.id, std::move(repaired.error()), true},
                                  true};
        }
        auto fixed = call;
        fixed.args = std::move(repaired->args);
        fixed.raw_args.clear();
        auto outcome = co_await t->run(fixed, ctx);
        if (!repaired->note.empty()) {
            outcome.result.content += "\n" + repaired->note;
        }
        co_return outcome;
    }
    if (const auto other = routed_.find(call.name); other != routed_.end()) {
        co_return co_await other->second->call(call, ctx);
    }
    co_return co_await base_.call(call, ctx);
}

bool is_edit_tool(std::string_view name) {
    return name == "edit" || name == "write";
}

} // namespace lol::agent
