#include "lol/agent/failover.hpp"

#include <algorithm>
#include <format>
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
    for (std::size_t i = 0;;) {
        request.model = models[i];
        if (answered != nullptr) {
            *answered = request.model;
        }
        auto reply = co_await model.stream(request, sink);
        if (reply || !provider::can_fail_over(reply.error()) ||
            (provider::refuses_content(reply.error()) && i + 1 >= user_chain)) {
            co_return reply;
        }
        const auto& why = reply.error();
        failed.push_back(std::format("{}/{}", why.provider, why.model));
        const auto last = std::exchange(i, i + 1);
        while (i < models.size() && std::ranges::contains(failed, models[i])) {
            ++i;
        }
        if (i == models.size()) {
            co_return reply;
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
