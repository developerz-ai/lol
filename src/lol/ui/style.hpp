#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace lol::ui {

// The few looks the UI uses. Each maps to one SGR attribute with its own "off" code, so they nest.
enum class Tone : std::uint8_t {
    dim,
    bold,
    italic,
    underline,
    strike,
    red,
    green,
    yellow,
    blue,
    magenta,
    cyan,
};

// Colour on or off for one output. Off (`NO_COLOR`, `TERM=dumb`, not a TTY) = plain text.
struct Style {
    bool color = false;

    [[nodiscard]] std::string paint(Tone tone, std::string_view text) const;

    // An agent's name in its own colour, the same in every run and on every line that names it
    // (10-ui.md): green, magenta or cyan, picked by the name. `main` stays plain.
    [[nodiscard]] std::string agent(std::string_view name) const { return agent(name, name); }

    // `shown` (the name cut or padded to a column) in the colour of `name`.
    [[nodiscard]] std::string agent(std::string_view name, std::string_view shown) const;

    // The SGR that turns `tone` on / off; empty when colour is off.
    [[nodiscard]] std::string_view on(Tone tone) const noexcept;
    [[nodiscard]] std::string_view off(Tone tone) const noexcept;
};

// The attributes a character has. Only what Style paints with is told apart.
struct Look {
    std::size_t color = 0; // its SGR code, 0 without
    std::size_t flags = 0; // a bit per code: bold 1, dim 2, italic 3, underline 4, strike 9

    friend bool operator==(const Look&, const Look&) = default;

    // Applies `ESC [ … m`; false when it is not one of Style's.
    bool apply(std::string_view sgr) noexcept;

    // The sequence that sets these attributes and no other.
    [[nodiscard]] std::string sgr() const;
};

// Colour is on for a TTY unless `NO_COLOR` is set (to anything non-empty) or `TERM` is `dumb`.
// Pointers are the raw getenv values (null = unset).
[[nodiscard]] bool color_enabled(bool is_tty, const char* no_color, const char* term) noexcept;

} // namespace lol::ui
