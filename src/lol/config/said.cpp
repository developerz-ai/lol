#include "lol/config/said.hpp"

#include "lol/config/scrub.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <system_error>
#include <utility>

namespace lol::config {

std::optional<std::int64_t> number_behind(std::string_view text, std::string_view phrase) {
    const auto at = text.find(phrase);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    auto rest = text.substr(at + phrase.size());
    rest.remove_prefix(std::min(rest.size(), rest.find_first_not_of(' ')));
    std::int64_t number = 0;
    const auto read = std::from_chars(rest.data(), rest.data() + rest.size(), number);
    return read.ec == std::errc{} ? std::optional(number) : std::nullopt;
}

Said::Said(std::string words, std::size_t max, const Scrubber* known)
    : words_(std::move(words)), shown_(scrubbed_lines(last_bytes(words_, max, known), known)) {
    words_.erase(0, words_.size() - std::min(words_.size(), max));
}

Said Said::lower() const {
    Said out = *this;
    for (auto* text : {&out.words_, &out.shown_}) {
        std::ranges::transform(*text, text->begin(), [](char c) {
            return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        });
    }
    return out;
}

std::optional<std::int64_t> Said::number_behind(std::string_view phrase) const {
    return config::number_behind(words_, phrase);
}

void Said::add(std::string_view own) {
    words_ += own;
    shown_ += own;
}

} // namespace lol::config
