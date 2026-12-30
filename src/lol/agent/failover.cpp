#include "lol/agent/failover.hpp"

#include "lol/agent/loop.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <optional>
#include <utility>

namespace lol::agent {

namespace {

struct Failed {
    std::string model; // of the list
    provider::Error error;
};

} // namespace

OnSwitch failover_notice(Observer& observer) {
    return [&observer](std::string_view from, std::string_view to, const provider::Error& why) {
        observer.on_notice(
            std::format("▶ failover: {} → {} ({})", from, to, provider::in_brief(why)));
    };
}

boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
stream_through(Model& model,
               provider::Request& request,
               provider::EventSink& sink,
               std::vector<std::string> models,
               std::string* answered,
               OnSwitch on_switch,
               std::size_t user_chain) {
    if (models.empty()) {
        models.push_back(request.model);
    }
    user_chain = std::min(user_chain, models.size());
    const auto wanted = request.max_tokens;
    std::vector<std::string> failed; // who answered so, maybe in another's place: not asked again
    std::optional<Failed> refused;   // its content: remembered so an outage cannot cross the chain
    std::optional<Failed> broken;    // the first that breaks on this request alone
    std::optional<Failed> away;      // the last that may be back
    std::vector<provider::Error> no_help; // who fails for good, in order
    const auto end_with = [&](Failed& kept) {
        request.model = std::move(kept.model);
        if (answered != nullptr) {
            *answered = request.model;
        }
        return std::unexpected(std::move(kept.error));
    };
    for (std::size_t i = 0;;) {
        request.model = models[i];
        if (answered != nullptr) {
            *answered = request.model;
        }
        // Costs no request: the call reads the same list first, and most are known by now.
        request.max_tokens = reply_room(co_await model.limits(models[i]), wanted);
        auto reply = co_await model.stream(request, sink);
        if (reply) {
            co_return reply;
        }
        const auto& why = reply.error();
        if (!provider::can_fail_over(why)) {
            if (!broken || why.output_started || why.kind == provider::ErrorKind::cancelled) {
                co_return reply;
            }
            co_return end_with(*broken);
        }
        failed.push_back(std::format("{}/{}", why.provider, why.model));
        for (const auto& other : why.no_help) {
            failed.push_back(std::format("{}/{}", other.provider, other.model));
        }
        if (provider::refuses_content(why)) {
            refused = {.model = models[i], .error = why};
        } else if (provider::fails_for_good(why)) {
            no_help.push_back(why);
            auto behind = std::exchange(no_help.back().no_help, {});
            std::ranges::move(behind, std::back_inserter(no_help));
        } else if (!why.only_this) {
            away = {.model = models[i], .error = why};
        } else if (!broken) {
            broken = {.model = models[i], .error = why};
        }
        const auto last = std::exchange(i, i + 1);
        while (i < models.size() && std::ranges::contains(failed, models[i])) {
            ++i;
        }
        // Check the destination after skipping who stood in: an automatic tail is never sent what
        // was refused, even when the refusal came from a stand-in or an outage followed it.
        if (i == models.size() || (refused && i >= user_chain)) {
            if (refused) {
                co_return end_with(*refused);
            }
            auto& kept = broken ? broken : away;
            if (!kept) { // nobody can come back
                kept = {.model = models.front(), .error = std::move(no_help.front())};
                no_help.erase(no_help.begin());
            }
            std::ranges::move(no_help, std::back_inserter(kept->error.no_help));
            co_return end_with(*kept);
        }
        if (why.output_started) {
            sink.on_restart(); // what came of that reply is void
        }
        if (on_switch) {
            on_switch(models[last], models[i], why);
        }
    }
}

} // namespace lol::agent
