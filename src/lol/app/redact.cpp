#include "lol/app/redact.hpp"

#include "lol/ui/text.hpp"

#include <utility>

namespace lol::app {

namespace {

// They all look at the same text: the mark of one would break up a key that another knows.
std::string marked(std::initializer_list<const config::Scrubber*> known, std::string_view text) {
    config::Scrubber::Found found;
    for (const auto* scrubber : known) {
        if (scrubber != nullptr) {
            found.add(scrubber->find(text).spans);
        }
    }
    return config::Scrubber::without(text, found);
}

} // namespace

std::string scrub_text(const config::Scrubber& scrubber, std::string_view text) {
    auto out = marked({&scrubber}, text);
    if (out.contains('\x1b')) {
        // Without the codes alone first: sanitize() makes blanks of a tab and drops a return, which
        // may stand in a key.
        for (const auto step : {&ui::text::strip_ansi, &ui::text::sanitize}) {
            const auto plain = step(out);
            if (auto again = marked({&scrubber}, plain); again != plain) {
                out = std::move(again);
            }
        }
    }
    return out;
}

std::string shown_text(std::initializer_list<const config::Scrubber*> known,
                       std::string_view text) {
    const auto plain = marked(known, ui::text::strip_ansi(marked(known, text)));
    return marked(known, ui::text::sanitize(plain));
}

provider::Message scrub_message(provider::Message message, const config::Scrubber& scrubber) {
    return agent::scrub_message(
        std::move(message), [&scrubber](std::string_view s) { return scrub_text(scrubber, s); });
}

} // namespace lol::app
