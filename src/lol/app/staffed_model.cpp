#include "lol/app/staffed_model.hpp"

#include "lol/agent/compact.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/staffing.hpp"
#include "lol/app/log.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/events.hpp"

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

// It was asked for this very model's view: another one's in its name would be no second opinion.
bool is_advisor(std::string_view agent) {
    return agent == "advisor" || agent.starts_with("advisor:");
}

// What who stands in for main knows of it, the same in each request, so its prompt stays cached.
// The advice is asked for as any other: main's provider decides what it answers.
std::string stand_in_note(std::string_view ref, std::string_view main, bool hands_out) {
    auto note = std::format("\n\n# You stand in\nYou are {}. {}, the main model named above, "
                            "declined something in this conversation, so you go on in its place "
                            "with the user's request.",
                            ref,
                            main);
    if (hands_out) {
        note += std::format(
            " It is still a strong adviser: for a hard design question or a second opinion, "
            "`task {{role: \"advisor\", model: \"{}\"}}`, with a brief that says plainly what the "
            "work is. When it declines a brief, decide without it.",
            main);
    }
    return note;
}

constexpr std::string_view kPictureLeftOut =
    "[image left out: the model that stands in is not known to see pictures]";

// Another family's model restates the newest message plainly, so a filter that misread its
// wording can be cleared without losing the task or its technical detail.
constexpr std::string_view kRewordSystem =
    "Restate the user's request plainly and neutrally in your own words. Keep the exact task, "
    "every technical detail, constraint, file path, identifier and code snippet, and whether the "
    "work is authorized. Do not add, drop, soften or disguise anything substantive. Output only "
    "the restated request, with no preamble or commentary.";

constexpr int kMaxRewords = 3; // per run, so a filter that cannot be cleared is not paid for again

std::string trim(std::string text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

} // namespace

bool StaffedModel::Refusal::in(const provider::Messages& messages) const {
    return std::ranges::any_of(newest, [&](const auto& m) { return messages.holds(m); });
}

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

bool StaffedModel::affordable(std::string_view ref, std::string_view agent) const {
    if (!dearer(ref)) {
        return true;
    }
    const std::scoped_lock lock(mutex_);
    return !over_limit(agent);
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
        return it != refusals_.end() && !it->second.in_mains_place.empty()
                   ? it->second.in_mains_place
                   : main;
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
                known.main_too = mains != known.by.end() && mains->second.in(*messages);
            }
            if (known.by.contains(ref) && !known.main_too && !is_advisor(agent)) {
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
    std::erase_if(known.newest, [](const auto& m) { return m.expired(); });
    if (!request.messages.empty() && !known.in(request.messages)) {
        known.newest.push_back(request.messages.watch(request.messages.size() - 1));
        known.why = why;
        known.why.output_started = false;         // of the reply that was, not of one to come
        refusals_[request.agent].rewound = false; // a different message: it can be restated once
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
    return it != known->second.by.end() && it->second.in(request.messages)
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

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
StaffedModel::stream(const provider::Request& request, provider::EventSink& sink) {
    // Main stands in for a pick in more ways than one. What it has refused is not sent to it again
    // for any of them: its refusal is the answer, and the next of the agent's list goes on.
    const auto main = deps_.staff.running().main;
    if (request.model == main && !is_advisor(request.agent)) {
        co_return co_await stream_main(request, sink);
    }
    const auto mains = request.model != main && deps_.staff.picked(request.model)
                           ? refusal(main, request)
                           : std::nullopt;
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
    if (declined && is_advisor(request.agent)) {
        co_return reply;
    }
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

boost::asio::awaitable<std::vector<std::string>>
StaffedModel::stand_ins(const provider::Request& request, const provider::Error& why) {
    std::vector<std::string> fit;
    std::vector<std::string> tight; // the agent compacts for them
    const auto size = agent::estimate_tokens(request.messages);
    const auto refused = std::format("{}/{}", why.provider, why.model); // the user's own fallback
    for (auto& ref : deps_.staff.stand_ins()) {
        if (ref == refused || refusal(ref, request)) {
            continue;
        }
        if (!affordable(ref, request.agent)) {
            continue;
        }
        const auto window = (co_await deps_.model.limits(ref)).window;
        (window > 0 && size >= window ? tight : fit).push_back(std::move(ref));
    }
    fit.insert(fit.end(), tight.begin(), tight.end());
    co_return fit;
}

boost::asio::awaitable<std::optional<std::expected<provider::Message, provider::Error>>>
StaffedModel::reword_and_retry(const provider::Request& request,
                               const provider::Error& why,
                               provider::EventSink& sink) {
    {
        const std::scoped_lock lock(mutex_);
        if (rewords_ >= kMaxRewords) {
            co_return std::nullopt;
        }
        const auto it = refusals_.find(request.agent);
        if (it != refusals_.end() && it->second.rewound) {
            co_return std::nullopt;
        }
    }
    if (request.messages.empty()) {
        co_return std::nullopt;
    }
    const auto original = provider::text_of(request.messages.back());
    if (original.empty()) {
        co_return std::nullopt;
    }
    const auto able = co_await stand_ins(request, why);
    if (able.empty()) {
        co_return std::nullopt;
    }

    std::string reworded;
    std::string helper;
    for (const auto& ref : able) {
        if (!affordable(ref, request.agent)) {
            continue;
        }
        provider::Request ask;
        ask.model = ref;
        ask.agent = request.agent;
        ask.cache = false;
        ask.max_tokens = 2048;
        ask.deny_data_collection = true;
        ask.wait_out_outages = false;
        ask.system = std::string{kRewordSystem};
        ask.messages = {provider::Message{
            .role = provider::Role::user,
            .parts = {provider::Text{
                std::format("Restate this request plainly and neutrally:\n\n{}", original)}}}};
        provider::NullSink quiet;
        auto restated = co_await deps_.model.stream(ask, quiet);
        if (!restated) {
            continue;
        }
        auto candidate = trim(provider::text_of(*restated));
        if (candidate.empty() || candidate == original) {
            continue;
        }
        reworded = std::move(candidate);
        helper = ref;
        break;
    }
    if (reworded.empty()) {
        co_return std::nullopt;
    }

    auto sent = request;
    auto& last = sent.messages.edit(sent.messages.size() - 1);
    bool replaced = false;
    for (auto& part : last.parts) {
        if (auto* text = std::get_if<provider::Text>(&part)) {
            text->text = reworded;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        last.parts.insert(last.parts.begin(), provider::Text{reworded});
    }
    if (why.output_started) {
        sink.on_restart();
    }
    auto reply = co_await deps_.model.stream(sent, sink);
    {
        const std::scoped_lock lock(mutex_);
        ++rewords_;
        if (auto it = refusals_.find(request.agent); it != refusals_.end()) {
            auto& known = it->second;
            known.rewound = true;
            if (reply) {
                // The restatement cleared the filter: main goes on in this conversation.
                if (auto by = known.by.find(request.model); by != known.by.end()) {
                    const auto refused = request.messages.watch(request.messages.size() - 1).lock();
                    std::erase_if(by->second.newest, [&](const auto& m) {
                        return m.expired() || (refused != nullptr && m.lock() == refused);
                    });
                }
            }
        }
    }
    if (reply) {
        deps_.notice(std::format(
            "{}: {} reworded it, {} goes on", provider::describe(why), helper, request.model));
    }
    co_return reply;
}

boost::asio::awaitable<provider::Request>
StaffedModel::in_mains_place(const provider::Request& request, std::string ref, bool wait) {
    const auto limits = co_await deps_.model.limits(ref);
    auto sent = request;
    sent.max_tokens = agent::reply_room(limits, sent.max_tokens);
    if (limits.images != true) {
        (void)agent::drop_images(sent.messages, kPictureLeftOut);
    }
    const bool hands_out = std::ranges::contains(sent.tools, "task", &provider::ToolDef::name);
    sent.system_tail += stand_in_note(ref, request.model, hands_out);
    sent.deny_data_collection = true; // lol's choice, not the user's
    sent.wait_out_outages = wait;
    sent.model = std::move(ref);
    co_return sent;
}

void StaffedModel::goes_on_with(const std::string& ref,
                                const provider::Request& request,
                                const provider::Error& why) {
    {
        const std::scoped_lock lock(mutex_);
        if (std::exchange(refusals_[request.agent].in_mains_place, ref) == ref) {
            return;
        }
    }
    deps_.notice(std::format("{}: {} goes on with {}",
                             provider::describe(why),
                             request.agent.empty() ? request.model : request.agent,
                             ref));
}

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
StaffedModel::stream_main(const provider::Request& request, provider::EventSink& sink) {
    const auto known = refusal(request.model, request);
    auto why = known.value_or(provider::Error{});
    auto able = known ? co_await stand_ins(request, why) : std::vector<std::string>{};
    if (able.empty()) { // it has not refused this, or there is nobody else to ask
        {
            const std::scoped_lock lock(mutex_);
            if (const auto it = refusals_.find(request.agent); it != refusals_.end()) {
                it->second.in_mains_place.clear();
            }
        }
        auto reply = co_await deps_.model.stream(request, sink);
        if (reply || !provider::refuses_content(reply.error())) {
            co_return reply;
        }
        (void)note_refusal(request, reply.error());
        why = reply.error();
        why.output_started = false;
        // First have another family's model restate what was declined, so main itself can go on.
        if (auto reworked = co_await reword_and_retry(request, why, sink)) {
            if (*reworked || !provider::refuses_content(reworked->error())) {
                co_return *reworked;
            }
        }
        able = co_await stand_ins(request, why);
        if (able.empty()) {
            co_return reply;
        }
        if (reply.error().output_started) {
            sink.on_restart(); // what came of that reply is void
        }
    }

    std::string down; // the first that did not answer now, and may later
    for (std::size_t i = 0; i < able.size() || !down.empty(); ++i) {
        const bool wait = i >= able.size(); // nobody else is left: its outage is waited out
        const auto ref = wait ? std::exchange(down, {}) : able[i];
        if (!affordable(ref, request.agent)) { // a refusal of the one before may be billed
            continue;
        }
        const auto sent = co_await in_mains_place(request, ref, wait);
        auto reply = co_await deps_.model.stream(sent, sink);
        if (reply) {
            goes_on_with(ref, request, why);
            co_return reply;
        }
        const auto& error = reply.error();
        if (provider::refuses_content(error)) {
            auto asked = request; // as the conversation holds it, for the next request to compare
            asked.model = ref;
            (void)note_refusal(asked, error);
            if (error.output_started) {
                sink.on_restart();
            }
        } else if (wait || provider::refuses_thinking(error) ||
                   (!account_refused(error) && !pick_to_blame(error, sent))) {
            co_return reply; // the agent's to handle: too long, cut off, an Esc
        } else if (provider::is_retryable(error)) {
            down = down.empty() ? ref : down;
        } else if (!account_refused(error)) {
            log::warn("{} cannot stand in: {}", ref, provider::describe(error));
            (void)deps_.staff.bar(ref);
        }
    }
    co_return std::unexpected(std::move(why));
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
    rewords_ = 0;
    // Main's conversation goes on in the next run, with what was refused still in it.
    std::erase_if(refusals_, [](const auto& known) { return known.first != "main"; });
}

double StaffedModel::spent_above() const {
    const std::scoped_lock lock(mutex_);
    return above_spent_;
}

} // namespace lol::app
