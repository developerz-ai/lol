#pragma once

#include "lol/agent/ports.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// A role's list, one call at a time (docs/idea/04 § Dynamic, decision 016).
namespace lol::agent {

// Who stood in: the model that failed, the one asked next, and why.
using OnSwitch =
    std::function<void(std::string_view from, std::string_view to, const provider::Error& why)>;

// The notice every role's failover shows on `observer`: `▶ failover: a → b (429)`.
[[nodiscard]] OnSwitch failover_notice(Observer& observer);

// Sends `request` to each of `models` in turn (none: to request.model alone) and returns the first
// answer. The next model is asked only when the last failed the way a ref's fallback chain moves
// on for: before any output a 429, 5xx, no connection, 401/403/404, a key that cannot be read or no
// credit (provider::can_fail_over). Refused content stops an automatic list: only the `user_chain`
// leading entries of `models` (a chain the user named) go on to their next model for that. Any
// other error ends the call. Never one that has just failed at it, standing in for the model before
// it. When nobody answers, the error is that of who may still, as in a ref's own chain
// (docs/idea/15 § 2): the first that broke on this very request (provider::Error::only_this: the
// caller can change it, or ask on), else the last that may be back. Those that fail for good
// (provider::fails_for_good: a key, no credit) are behind it, in Error::no_help; when all do, the
// first one's error comes first. The same request goes to each, never copied: only its `model` and
// `max_tokens` change. The model is left on the one that answered or whose error it is, as is
// `answered`, when given. `max_tokens` is what the caller wants of a reply: each model is asked for
// as much of it as it can give (reply_room), which is left there; to call again, set it again. The
// caller keeps `request` alive until this is done.
[[nodiscard]] boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
stream_through(Model& model,
               provider::Request& request,
               provider::EventSink& sink,
               std::vector<std::string> models,
               std::string* answered = nullptr,
               OnSwitch on_switch = {},
               std::size_t user_chain = 0);

} // namespace lol::agent
