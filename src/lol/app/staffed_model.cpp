#include "lol/app/staffed_model.hpp"

#include "lol/agent/staffing.hpp"
#include "lol/app/log.hpp"
#include "lol/provider/error.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace lol::app {

namespace {

// Agents are named by role: "plan", "plan:docs/plans".
bool is_planner(std::string_view agent) {
    return agent == "plan" || agent.starts_with("plan:");
}

// Its key, or what is left on its account: the next call may find it in order again.
bool account_refused(const provider::Error& error) {
    return !error.output_started && (error.status == 401 || provider::out_of_credit(error));
}

// The model, or its place at the provider, and not the request, the account or the user's Esc.
// What is retryable was retried before it got here.
bool pick_to_blame(const provider::Error& error, const provider::Request& request) {
    if (error.output_started || error.kind == provider::ErrorKind::cancelled ||
        error.kind == provider::ErrorKind::store) {
        return false;
    }
    if (error.status == 413 || provider::is_context_overflow(error)) {
        return false; // too long: the agent compacts and asks again
    }
    const bool pictures = std::ranges::any_of(request.messages, [](const auto& m) {
        return std::ranges::any_of(
            m.parts, [](const auto& p) { return std::holds_alternative<provider::Image>(p); });
    });
    return error.status != 400 || !pictures; // the agent takes them out and asks again
}

} // namespace

StaffLimits StaffLimits::under(std::optional<double> max_cost) {
    StaffLimits out;
    if (max_cost) {
        out.plan = std::min(out.plan, *max_cost / 4);
        out.above = std::min(out.above, *max_cost / 2);
    }
    return out;
}

bool StaffedModel::dearer(std::string_view ref) const {
    const auto mine = deps_.price(ref);
    const auto main = deps_.price(deps_.staff.running().main);
    return !mine || !main || agent::price_at_mix(*mine) > agent::price_at_mix(*main);
}

bool StaffedModel::over_limit(std::string_view agent) const {
    return above_spent_ >= limits_.above || (is_planner(agent) && plan_spent_ >= limits_.plan);
}

std::string StaffedModel::acting(std::string_view ref, std::string_view agent) {
    if (!deps_.staff.picked(ref)) {
        return std::string{ref};
    }
    const auto main = deps_.staff.running().main;
    if (deps_.staff.barred(ref)) {
        return main;
    }
    {
        const std::scoped_lock lock(mutex_);
        if (on_main_.contains(agent)) {
            return main;
        }
    }
    if (!dearer(ref)) {
        return std::string{ref};
    }
    bool tell = false;
    double spent = 0;
    {
        const std::scoped_lock lock(mutex_);
        if (!over_limit(agent)) {
            return std::string{ref};
        }
        tell = !std::exchange(told_, true);
        spent = above_spent_;
    }
    if (tell) {
        deps_.notice(std::format(
            "{} goes on with {}: ${:.2f} spent above it in this run", agent, main, spent));
    }
    return main;
}

void StaffedModel::on_usage(const provider::UsageRecord& record) {
    const auto ref = std::format("{}/{}", record.provider, record.model);
    if (!record.ceiling_usd || !deps_.staff.picked(ref) || !dearer(ref)) {
        return;
    }
    const std::scoped_lock lock(mutex_);
    above_spent_ += *record.ceiling_usd;
    if (is_planner(record.agent)) {
        plan_spent_ += *record.ceiling_usd;
    }
}

void StaffedModel::say_who_plans(std::string_view ref) {
    {
        const std::scoped_lock lock(mutex_);
        if (std::exchange(planning_, true)) {
            return;
        }
    }
    deps_.notice(std::format("planning with {} (at most ${:.2f}), coding with {}",
                             ref,
                             limits_.plan,
                             deps_.staff.current().line()));
}

void StaffedModel::say_stands_in(const std::string& ref, const provider::Error& why) {
    {
        const std::scoped_lock lock(mutex_);
        if (!refused_.insert(ref).second) {
            return;
        }
    }
    deps_.notice(std::format("{}: {} answers until that is in order",
                             provider::describe(why),
                             deps_.staff.running().main));
}

void StaffedModel::leave_to_main(const std::string& ref,
                                 const std::string& agent,
                                 const provider::Error& why) {
    {
        const std::scoped_lock lock(mutex_);
        if (!on_main_.insert(agent).second) {
            return;
        }
    }
    deps_.notice(std::format("{}: {} goes on with {}",
                             provider::describe(why),
                             agent.empty() ? ref : agent,
                             deps_.staff.running().main));
}

void StaffedModel::give_up(std::string_view ref, std::string_view why) {
    if (!deps_.staff.picked(ref) || !deps_.staff.bar(std::string{ref})) {
        return;
    }
    const auto main = deps_.staff.running().main;
    log::warn("auto staff: {} is out: {}", ref, why);
    deps_.notice(std::format("{} does not work here ({}): {} takes over", ref, why, main));
}

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
StaffedModel::stream(const provider::Request& request, provider::EventSink& sink) {
    auto sent = request;
    sent.model = acting(request.model, request.agent);
    sent.deny_data_collection = deps_.staff.picked(sent.model);
    // A pick has main to turn to: its provider being down is no reason to wait.
    sent.wait_out_outages =
        !deps_.staff.picked(sent.model) || sent.model == deps_.staff.running().main;
    if (is_planner(request.agent) && deps_.staff.picked(sent.model)) {
        say_who_plans(sent.model);
    }
    auto reply = co_await deps_.model.stream(sent, sink);
    const bool declined = !reply && provider::refuses_content(reply.error());
    const bool refused = !reply && account_refused(reply.error());
    if (!reply && deps_.staff.picked(sent.model) &&
        (declined || refused || pick_to_blame(reply.error(), sent))) {
        // Down for now (a 5xx, a 429, no connection), not paid for, or not willing to read this:
        // main answers this call, the pick stays.
        if (declined) {
            leave_to_main(sent.model, sent.agent, reply.error());
            if (reply.error().output_started) {
                sink.on_restart(); // what came of that reply is void
            }
        } else if (refused) {
            say_stands_in(sent.model, reply.error());
        } else if (!provider::is_retryable(reply.error())) {
            give_up(sent.model,
                    reply.error().status != 0
                        ? std::format("HTTP {}", reply.error().status)
                        : std::string{provider::to_string(reply.error().kind)});
        }
        sent.model = deps_.staff.running().main;
        sent.deny_data_collection = false; // the user's own choice
        sent.wait_out_outages = true;
        reply = co_await deps_.model.stream(sent, sink);
    }
    co_return reply;
}

boost::asio::awaitable<agent::ModelLimits> StaffedModel::limits(std::string ref) {
    if (deps_.staff.picked(ref) && deps_.staff.barred(ref)) {
        ref = deps_.staff.running().main;
    }
    co_return co_await deps_.model.limits(std::move(ref));
}

void StaffedModel::begin_run() {
    const std::scoped_lock lock(mutex_);
    plan_spent_ = 0;
    above_spent_ = 0;
    told_ = false;
    planning_ = false;
    refused_.clear();
    on_main_.clear();
}

double StaffedModel::spent_above() const {
    const std::scoped_lock lock(mutex_);
    return above_spent_;
}

} // namespace lol::app
