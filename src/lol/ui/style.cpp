#include "lol/ui/style.hpp"

#include <array>
#include <cstdint>

namespace lol::ui {

std::string_view Style::on(Tone tone) const noexcept {
    if (!color) {
        return {};
    }
    switch (tone) {
    case Tone::dim:
        return "\x1b[2m";
    case Tone::bold:
        return "\x1b[1m";
    case Tone::italic:
        return "\x1b[3m";
    case Tone::underline:
        return "\x1b[4m";
    case Tone::strike:
        return "\x1b[9m";
    case Tone::red:
        return "\x1b[31m";
    case Tone::green:
        return "\x1b[32m";
    case Tone::yellow:
        return "\x1b[33m";
    case Tone::blue:
        return "\x1b[34m";
    case Tone::magenta:
        return "\x1b[35m";
    case Tone::cyan:
        return "\x1b[36m";
    }
    return {};
}

std::string_view Style::off(Tone tone) const noexcept {
    if (!color) {
        return {};
    }
    switch (tone) {
    case Tone::dim:
    case Tone::bold:
        return "\x1b[22m";
    case Tone::italic:
        return "\x1b[23m";
    case Tone::underline:
        return "\x1b[24m";
    case Tone::strike:
        return "\x1b[29m";
    case Tone::red:
    case Tone::green:
    case Tone::yellow:
    case Tone::blue:
    case Tone::magenta:
    case Tone::cyan:
        return "\x1b[39m";
    }
    return {};
}

std::string Style::paint(Tone tone, std::string_view text) const {
    if (!color || text.empty()) {
        return std::string{text};
    }
    std::string out;
    const auto start = on(tone);
    const auto stop = off(tone);
    out.reserve(start.size() + text.size() + stop.size());
    out += start;
    out += text;
    out += stop;
    return out;
}

std::string Style::agent(std::string_view name, std::string_view shown) const {
    // Red says "failed", yellow fades on a white background and blue on a black one; the rest tell
    // agents apart. FNV-1a: the same name, the same colour, in every run and on every machine.
    static constexpr std::array kTones{Tone::green, Tone::magenta, Tone::cyan};
    if (name == "main") {
        return std::string{shown};
    }
    std::uint32_t hash = 2166136261U;
    for (const char c : name) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 16777619U;
    }
    return paint(kTones.at(hash % kTones.size()), shown);
}

bool color_enabled(bool is_tty, const char* no_color, const char* term) noexcept {
    if (!is_tty) {
        return false;
    }
    if (no_color != nullptr && *no_color != '\0') {
        return false;
    }
    return term == nullptr || std::string_view{term} != "dumb";
}

} // namespace lol::ui
