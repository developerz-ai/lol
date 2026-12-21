#include "lol/agent/failover.hpp"

#include <format>

namespace lol::agent {

OnSwitch failover_notice(Observer& observer) {
    return [&observer](std::string_view from, std::string_view to, const provider::Error& why) {
        observer.on_notice(std::format("▶ failover: {} → {} ({})",
                                       from,
                                       to,
                                       why.status != 0
                                           ? std::to_string(why.status)
                                           : std::string{provider::to_string(why.kind)}));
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
    for (std::size_t i = 0;; ++i) {
        request.model = models[i];
        if (answered != nullptr) {
            *answered = request.model;
        }
        auto reply = co_await model.stream(request, sink);
        if (reply || i + 1 == models.size() || !provider::can_fail_over(reply.error())) {
            co_return reply;
        }
        if (on_switch) {
            on_switch(models[i], models[i + 1], reply.error());
        }
    }
}

} // namespace lol::agent
