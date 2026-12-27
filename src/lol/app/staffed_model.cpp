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

bool StaffedModel::too_dear(std::string_view ref, std::string_view agent) const {
    if (!dearer(ref)) {
        return false;
    }
    const std::scoped_lock lock(mutex_);
    return over_limit(agent);
}

std::string StaffedModel::acting(std::string_view ref, std::string_view agent) {
    return acting_for(ref, agent, nullptr);
}

std::string StaffedModel::acting_for(std::string_view ref,
                                     std::string_view agent,
                                     const provider::Messages* messages) {
    const auto main = deps_.staff.running().main;
    if (ref == main) {
        const std::scoped_lock lock(mutex_);
        const auto it = refusals_.find(agent);
        return it != refusals_.end() && !it->second.stand_in.empty() ? it->second.stand_in : main;
    }
    if (!deps_.staff.picked(ref)) {
        return std::string{ref};
    }
    if (deps_.staff.barred(ref)) {
        return main;
    }
    {
        const std::scoped_lock lock(mutex_);
        if (const auto it = refusals_.find(agent); it != refusals_.end()) {
            auto& known = it->second;
            if (messages != nullptr) {
                const auto mains = known.by.find(main);
                known.main_too = mains != known.by.end() && messages->holds(mains->second.newest);
            }
            if (known.by.contains(ref) && !known.main_too) {
                return main;
            }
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

bool StaffedModel::note_refusal(const provider::Request& request, const provider::Error& why) {
    const std::scoped_lock lock(mutex_);
    const auto [it, first] = refusals_[request.agent].by.try_emplace(request.model);
    auto& known = it->second;
    // One that the conversation still holds outlives that of a summary, whose messages go with it.
    if (known.newest.expired() && !request.messages.empty()) {
        known = {.why = why, .newest = request.messages.watch(request.messages.size() - 1)};
        known.why.output_started = false; // of the reply that was, not of one to come
    }
    return first;
}

std::optional<provider::Error> StaffedModel::refusal(std::string_view ref,
                                                     const provider::Request& request) const {
    const std::scoped_lock lock(mutex_);
    const auto known = refusals_.find(request.agent);
    if (known == refusals_.end()) {
        return std::nullopt;
    }
    const auto it = known->second.by.find(ref);
    return it != known->second.by.end() && request.messages.holds(it->second.newest)
               ? std::optional{it->second.why}
               : std::nullopt;
}

void StaffedModel::give_up(std::string_view ref, std::string_view why) {
    if (!deps_.staff.picked(ref) || !deps_.staff.bar(std::string{ref})) {
        return;
    }
    const auto main = deps_.staff.running().main;
    log::warn("auto staff: {} is out: {}", ref, why);
    deps_.notice(std::format("{} does not work here ({}): {} takes over", ref, why, main));
}

bool StaffedModel::stands_in(const std::string& agent, const std::string& ref) {
    const std::scoped_lock lock(mutex_);
    const auto it = refusals_.find(agent);
    return it != refusals_.end() && std::exchange(it->second.stand_in, ref) != ref;
}

boost::asio::awaitable<StaffedModel::Reply>
StaffedModel::stream_main(const provider::Request& request, provider::EventSink& sink) {
    auto sent = request;
    sent.deny_data_collection = false; // the user's own choice
    sent.wait_out_outages = true;
    const auto others = deps_.staff.stand_ins();
    auto declined = refusal(request.model, request);
    if (!declined || others.empty()) {
        auto reply = co_await deps_.model.stream(sent, sink);
        if (reply || !provider::refuses_content(reply.error())) {
            if (reply) {
                (void)stands_in(request.agent, {});
            }
            co_return reply;
        }
        (void)note_refusal(sent, reply.error());
        declined = std::move(reply.error());
    }
    sent.deny_data_collection = true; // from here on lol's picks
    std::string down;                 // the first that is only not there right now
    for (const auto& ref : others) {
        if (refusal(ref, request) || too_dear(ref, request.agent)) {
            continue;
        }
        sent.model = ref;
        sent.wait_out_outages = false;
        auto reply = co_await ask_stand_in(sent, sink, *declined);
        if (reply) {
            co_return reply;
        }
        const auto& why = reply.error();
        if (provider::refuses_content(why) || account_refused(why)) {
            continue;
        }
        if (provider::is_retryable(why) && !why.output_started) {
            down = down.empty() ? ref : down;
            continue;
        }
        if (provider::refuses_thinking(why) || !pick_to_blame(why, sent)) {
            co_return reply; // Esc, or what the agent cures and asks again: too long, a picture
        }
        log::warn("auto staff: {} is out: {}", ref, provider::describe(why));
        (void)deps_.staff.bar(ref);
    }
    // An outage is a pause for whoever answers for main, too. What the others said may be billed.
    if (!down.empty() && !too_dear(down, request.agent)) {
        sent.model = down;
        sent.wait_out_outages = true;
        auto reply = co_await ask_stand_in(sent, sink, *declined);
        if (reply || !provider::refuses_content(reply.error())) {
            co_return reply;
        }
    }
    co_return std::unexpected(std::move(*declined));
}

boost::asio::awaitable<StaffedModel::Reply> StaffedModel::ask_stand_in(
    const provider::Request& request, provider::EventSink& sink, provider::Error& declined) {
    if (std::exchange(declined.output_started, false)) {
        sink.on_restart(); // what came of the reply before is void
    }
    auto reply = co_await deps_.model.stream(request, sink);
    if (reply) {
        if (stands_in(request.agent, request.model)) {
            const auto main = deps_.staff.running().main;
            deps_.notice(std::format("{}: {} goes on with {} until that has left the conversation",
                                     provider::describe(declined),
                                     request.agent.empty() ? main : request.agent,
                                     request.model));
        }
    } else if (provider::refuses_content(reply.error())) {
        (void)note_refusal(request, reply.error());
        declined.output_started = reply.error().output_started;
    }
    co_return reply;
}

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
StaffedModel::stream(const provider::Request& request, provider::EventSink& sink) {
    // Main stands in for a pick in more ways than one. What it has refused is not sent to it again
    // for any of them: its refusal is the answer, and the next of the agent's list goes on.
    const auto main = deps_.staff.running().main;
    if (request.model == main) {
        co_return co_await stream_main(request, sink);
    }
    const auto mains = deps_.staff.picked(request.model) ? refusal(main, request) : std::nullopt;
    auto sent = request;
    sent.model = acting_for(request.model, request.agent, &request.messages);
    if (mains && (sent.model == main || refusal(request.model, request))) {
        co_return std::unexpected(*mains);
    }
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
        std::string goes_on; // told once main has taken it
        if (declined) {
            if (note_refusal(sent, reply.error())) {
                goes_on = std::format("{}: {} goes on with {}",
                                      provider::describe(reply.error()),
                                      sent.agent.empty() ? sent.model : sent.agent,
                                      deps_.staff.running().main);
            }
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
        if (mains) {
            co_return std::unexpected(*mains);
        }
        sent.model = main;
        sent.deny_data_collection = false; // the user's own choice
        sent.wait_out_outages = true;
        reply = co_await deps_.model.stream(sent, sink);
        if (!goes_on.empty() && (reply || !provider::refuses_content(reply.error()))) {
            deps_.notice(goes_on);
        }
    }
    if (!reply && provider::refuses_content(reply.error())) {
        (void)note_refusal(sent, reply.error());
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
    refusals_.clear();
}

double StaffedModel::spent_above() const {
    const std::scoped_lock lock(mutex_);
    return above_spent_;
}

} // namespace lol::app
