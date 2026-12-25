#include "lol/agent/failover.hpp"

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
               OnSwitch on_switch) {
    if (models.empty()) {
        models.push_back(request.model);
    }
    for (std::size_t i = 0;;) {
        request.model = models[i];
        if (answered != nullptr) {
            *answered = request.model;
        }
        auto reply = co_await model.stream(request, sink);
        if (reply || !provider::can_fail_over(reply.error())) {
            co_return reply;
        }
        const auto& why = reply.error();
        const auto failed = std::format("{}/{}", why.provider, why.model);
        const auto last = std::exchange(i, i + 1);
        while (i < models.size() && models[i] == failed) {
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
