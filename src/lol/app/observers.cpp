#include "lol/app/observers.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"

#include <boost/json/value.hpp>

#include <utility>

namespace lol::app {

std::string Fanout::clean(std::string_view text) const {
    return scrubber_ == nullptr ? std::string{text} : scrubber_->scrub(text);
}

void Fanout::send_text(std::string_view agent, std::string_view text) {
    if (text.empty()) {
        return;
    }
    for (auto* s : sinks_) {
        s->on_text(agent, text);
    }
}

void Fanout::flush_text(std::string_view agent) {
    std::string rest;
    {
        const std::scoped_lock lock(mutex_);
        const auto it = held_.find(agent);
        if (it == held_.end()) {
            return;
        }
        rest = it->second.finish();
        held_.erase(it);
    }
    send_text(agent, rest);
}

void Fanout::finish_text() {
    std::vector<std::string> open;
    {
        const std::scoped_lock lock(mutex_);
        for (const auto& [agent, text] : held_) {
            open.push_back(agent);
        }
    }
    for (const auto& agent : open) {
        flush_text(agent);
    }
}

void Fanout::on_text(std::string_view agent, std::string_view delta) {
    if (scrubber_ == nullptr) {
        send_text(agent, delta);
        return;
    }
    std::string ready;
    {
        const std::scoped_lock lock(mutex_);
        auto it = held_.find(agent);
        if (it == held_.end()) {
            it = held_.emplace(std::string{agent}, config::ScrubStream{*scrubber_}).first;
        }
        ready = it->second.push(delta);
    }
    send_text(agent, ready);
}

void Fanout::on_tool(std::string_view agent, const provider::ToolCall& call) {
    flush_text(agent);
    auto shown = call;
    if (scrubber_ != nullptr) {
        shown.args = scrub_json(boost::json::value(call.args), [this](std::string_view s) {
                         return clean(s);
                     }).as_object();
        shown.raw_args = clean(call.raw_args);
    }
    for (auto* s : sinks_) {
        s->on_tool(agent, shown);
    }
}

void Fanout::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    flush_text(agent);
    auto shown = result;
    shown.content = clean(result.content);
    for (auto* s : sinks_) {
        s->on_tool_result(agent, shown);
    }
}

void Fanout::on_agent(std::string_view name,
                      std::string_view role,
                      agent::AgentPhase state,
                      std::string_view model,
                      const std::vector<std::string>& files) {
    for (auto* s : sinks_) {
        s->on_agent(name, role, state, model, files);
    }
}

void Fanout::on_usage(std::string_view agent,
                      std::string_view model,
                      const provider::Usage& usage) {
    flush_text(agent); // the reply is complete
    for (auto* s : sinks_) {
        s->on_usage(agent, model, usage);
    }
}

void Fanout::on_judge(const agent::Verdict& verdict) {
    finish_text();
    auto shown = verdict;
    for (auto& gap : shown.gaps) {
        gap = clean(gap);
    }
    for (auto* s : sinks_) {
        s->on_judge(shown);
    }
}

void Fanout::on_mail(std::string_view from, std::string_view to, std::string_view text) {
    const auto shown = clean(text);
    for (auto* s : sinks_) {
        s->on_mail(from, to, shown);
    }
}

void Fanout::on_compact(std::string_view agent, std::int64_t before, std::int64_t after) {
    for (auto* s : sinks_) {
        s->on_compact(agent, before, after);
    }
}

Ledger::Ledger(std::optional<double> max_cost_usd, OverBudget over_budget, Record record)
    : max_cost_usd_(max_cost_usd)
    , over_budget_(std::move(over_budget))
    , record_(std::move(record)) {
}

void Ledger::on_usage(const provider::UsageRecord& record) {
    std::optional<double> spent;
    {
        const std::scoped_lock lock(mutex_);
        totals_.tokens +=
            record.usage.in + record.usage.out + record.usage.cache_read + record.usage.cache_write;
        if (record.cost_usd) {
            totals_.cost_usd = totals_.cost_usd.value_or(0.0) + *record.cost_usd;
        }
        spent = totals_.cost_usd;
    }
    if (record_) {
        record_(record);
    }
    if (max_cost_usd_ && spent && *spent >= *max_cost_usd_ && !tripped_.exchange(true) &&
        over_budget_) {
        over_budget_(*spent);
    }
}

void Ledger::on_park(provider::SystemTime /*until*/) {
    // The router waits for the reset itself; the status line shows the pause (ui slice).
}

void Ledger::on_failover(const provider::Error& /*error*/, const provider::Target& /*next*/) {
}

Ledger::Totals Ledger::totals() const {
    const std::scoped_lock lock(mutex_);
    return totals_;
}

void JsonObserver::on_text(std::string_view agent, std::string_view delta) {
    const std::scoped_lock lock(mutex_);
    events_.text(agent, delta);
}

void JsonObserver::on_tool(std::string_view agent, const provider::ToolCall& call) {
    const std::scoped_lock lock(mutex_);
    events_.tool(agent, call.id, call.name, boost::json::value(call.args));
}

void JsonObserver::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    const std::scoped_lock lock(mutex_);
    events_.tool_result(agent, result.call_id, !result.is_error, agent::first_line(result.content));
}

void JsonObserver::on_agent(std::string_view name,
                            std::string_view role,
                            agent::AgentPhase state,
                            std::string_view model,
                            const std::vector<std::string>& files) {
    const std::scoped_lock lock(mutex_);
    events_.agent(name, role, state == agent::AgentPhase::done, files, model);
}

void JsonObserver::on_usage(std::string_view agent,
                            std::string_view model,
                            const provider::Usage& usage) {
    const std::scoped_lock lock(mutex_);
    events_.usage(JsonEvents::Usage{.agent = std::string{agent},
                                    .model = std::string{model},
                                    .in = usage.in,
                                    .out = usage.out,
                                    .cache_read = usage.cache_read,
                                    .cost_usd = price_ ? price_(model, usage) : std::nullopt});
}

void JsonObserver::on_judge(const agent::Verdict& verdict) {
    const std::scoped_lock lock(mutex_);
    events_.judge(verdict.met, verdict.gaps);
}

} // namespace lol::app
