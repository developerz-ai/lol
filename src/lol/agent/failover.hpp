#pragma once

#include "lol/agent/ports.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

// A role's list, one call at a time (docs/idea/04 § Dynamic, decision 016).
namespace lol::agent {

// Who stood in: the model that failed, the one asked next, and why.
using OnSwitch =
    std::function<void(std::string_view from, std::string_view to, const provider::Error& why)>;

// Sends `request` to each of `models` in turn (none: to request.model alone) and returns the first
// answer. The next model is asked only when the last failed the way a ref's fallback chain moves
// on for: before any output, a 429, 5xx, no connection, 401/403/404 or no credit
// (provider::can_fail_over). Else, or after the last, its error. `answered`, when given, is set
// to the model whose reply or error came back.
[[nodiscard]] boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
stream_through(Model& model,
               provider::Request request,
               provider::EventSink& sink,
               std::vector<std::string> models,
               std::string* answered = nullptr,
               OnSwitch on_switch = {});

} // namespace lol::agent
