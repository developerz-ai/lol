#include "lol/app/redact.hpp"

#include "lol/ui/text.hpp"

#include <utility>

namespace lol::app {

std::string scrub_text(const config::Scrubber& scrubber, std::string_view text) {
    auto out = scrubber.scrub(text);
    if (out.contains('\x1b')) {
        // Without the colours alone first: sanitize() makes blanks of a tab and drops a return,
        // which may stand in a key.
        for (const auto& plain : {ui::text::strip_ansi(out), ui::text::sanitize(out)}) {
            if (auto again = scrubber.scrub(plain); again != plain) {
                return again;
            }
        }
    }
    return out;
}

provider::Message scrub_message(provider::Message message, const config::Scrubber& scrubber) {
    return agent::scrub_message(
        std::move(message), [&scrubber](std::string_view s) { return scrub_text(scrubber, s); });
}

} // namespace lol::app
