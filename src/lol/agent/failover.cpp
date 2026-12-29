#include "lol/agent/failover.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <utility>

namespace lol::agent {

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
    std::vector<std::string> failed; // who answered so, maybe in another's place: not asked again
    std::optional<provider::Error>
        content_refusal;                   // remembered so an outage cannot cross the chain
    std::optional<provider::Error> broken; // the first that breaks on this request alone
    for (std::size_t i = 0;;) {
        request.model = models[i];
        if (answered != nullptr) {
            *answered = request.model;
        }
        auto reply = co_await model.stream(request, sink);
        if (reply) {
            co_return reply;
        }
        const auto& why = reply.error();
        if (!provider::can_fail_over(why)) {
            const bool stands =
                !broken || why.output_started || why.kind == provider::ErrorKind::cancelled;
            co_return stands ? reply : std::unexpected(std::move(*broken));
        }
        if (provider::refuses_content(why)) {
            content_refusal = why;
        }
        if (why.only_this && !broken) {
            broken = why;
        }
        failed.push_back(std::format("{}/{}", why.provider, why.model));
        for (const auto& other : why.no_help) {
            failed.push_back(std::format("{}/{}", other.provider, other.model));
        }
        const auto last = std::exchange(i, i + 1);
        while (i < models.size() && std::ranges::contains(failed, models[i])) {
            ++i;
        }
        // Check the destination after skipping who stood in: an automatic tail is never sent what
        // was refused, even when the refusal came from a stand-in or an outage followed it.
        if (i == models.size() || (content_refusal && i >= user_chain)) {
            if (content_refusal) {
                co_return std::unexpected(std::move(*content_refusal));
            }
            co_return broken ? std::unexpected(std::move(*broken)) : reply;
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
