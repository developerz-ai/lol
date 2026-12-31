#include "lol/app/redact.hpp"

#include "lol/ui/text.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

using Known = std::initializer_list<const config::Scrubber*>;
using Found = config::Scrubber::Found;
using Spans = std::vector<config::Scrubber::Span>;

Found find(Known known, std::string_view text) {
    Found found;
    for (const auto* scrubber : known) {
        if (scrubber != nullptr) {
            found.add(scrubber->find(text).spans);
        }
    }
    return found;
}

// Where they are in step(text). It changes a character or an escape sequence whatever stands beside
// it (a tab is four blanks in every column), so a part of the text becomes the same part of the
// result.
Spans moved(Spans spans, std::string_view text, std::string (*step)(std::string_view)) {
    std::size_t done = 0; // of text
    std::size_t size = 0; // of step() of that
    const auto to = [&](std::size_t at) {
        const auto part = text.substr(done, at - done);
        const auto whole = ui::text::open_escape(part); // the rest goes with its sequence
        size += step(part.substr(0, whole)).size();
        done += whole;
        return size;
    };
    for (auto& span : spans) {
        span.begin = to(span.begin);
        span.end = to(span.end);
        span.from = span.begin;
    }
    // One within an escape sequence is gone with that.
    std::erase_if(spans, [](const auto& span) { return span.begin == span.end; });
    return spans;
}

// A text as it is shown, and the keys in that: as it came, without its escape codes, or as it is
// shown. No mark is put in before all are found, as one would break up a longer key that another
// look or another scrubber knows.
struct Shown {
    std::string text;
    Found keys;
    bool more = false; // than were known in the text as it came
};

Shown shown(Known known, std::string_view text, const Found& as_it_came) {
    const auto plain = ui::text::strip_ansi(text);
    Shown out{.text = ui::text::sanitize(plain), .keys = {}};
    Found before;
    before.add(
        moved(moved(as_it_came.spans, text, &ui::text::strip_ansi), plain, &ui::text::sanitize));
    out.keys = before;
    out.keys.add(moved(find(known, plain).spans, plain, &ui::text::sanitize));
    out.keys.add(find(known, out.text).spans);
    out.more = !std::ranges::equal(out.keys.spans, before.spans, [](const auto& a, const auto& b) {
        return a.begin == b.begin && a.end == b.end;
    });
    return out;
}

} // namespace

std::string scrub_text(const config::Scrubber& scrubber, std::string_view text) {
    const auto found = find({&scrubber}, text);
    if (text.contains('\x1b')) {
        if (const auto out = shown({&scrubber}, text, found); out.more) {
            return config::Scrubber::without(out.text, out.keys);
        }
    }
    return config::Scrubber::without(text, found);
}

std::string shown_text(Known known, std::string_view text) {
    const auto out = shown(known, text, find(known, text));
    return config::Scrubber::without(out.text, out.keys);
}

provider::Message scrub_message(provider::Message message, const config::Scrubber& scrubber) {
    return agent::scrub_message(
        std::move(message), [&scrubber](std::string_view s) { return scrub_text(scrubber, s); });
}

} // namespace lol::app
