#pragma once

#include "lol/provider/message.hpp"

#include <boost/json/value.hpp>

#include <functional>
#include <string>
#include <string_view>

namespace lol::agent {

// Takes the keys out of one text.
using Scrub = std::function<std::string(std::string_view)>;

// Scrubs every string and whole number inside a JSON value, object keys included (tool args can
// carry a pasted key anywhere, e.g. {"sk-…": true}, and a key may be digits alone). Two keys that
// scrub to the same text both survive: the later one gets a `#2`, `#3`, … suffix, so no value is
// dropped.
[[nodiscard]] boost::json::value scrub_json(const boost::json::value& v, const Scrub& scrub);

// A call's arguments, parsed and raw, without keys.
void scrub_args(provider::ToolCall& call, const Scrub& scrub);

// A message with no key in any text, tool argument or tool result, and still a valid one. A
// thinking part that held a key is dropped, as for another provider (contracts § 1): its signature
// would not match the changed text.
[[nodiscard]] provider::Message scrub_message(provider::Message message, const Scrub& scrub);

} // namespace lol::agent
