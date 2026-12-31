#pragma once

#include "lol/agent/redact.hpp"
#include "lol/config/scrub.hpp"
#include "lol/provider/message.hpp"

#include <initializer_list>
#include <string>
#include <string_view>

namespace lol::app {

using agent::Scrub;
using agent::scrub_args;
using agent::scrub_json;

// Without the keys `scrubber` knows. One with escape codes inside counts too (a screen that drops
// the codes would join it); then the codes go as well.
[[nodiscard]] std::string scrub_text(const config::Scrubber& scrubber, std::string_view text);

// Text as ui::text::sanitize() makes it safe to show, without the keys that one of `known` (null:
// left out) knows in it as it came, without its escape codes, or as it is shown.
[[nodiscard]] std::string shown_text(std::initializer_list<const config::Scrubber*> known,
                                     std::string_view text);

// A message as lol.db may keep it: agent::scrub_message() with scrub_text().
[[nodiscard]] provider::Message scrub_message(provider::Message message,
                                              const config::Scrubber& scrubber);

} // namespace lol::app
