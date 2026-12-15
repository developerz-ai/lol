#pragma once

#include "lol/ui/error.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

// Raw terminal bytes → keys, for the screens lol drives itself (pickers, up-front picks).
// The prompt's own editing keys belong to isocline.
namespace lol::ui {

enum class KeyKind : std::uint8_t {
    text, // a printable character in `ch`
    enter,
    esc,
    backspace,
    tab,
    up,
    down,
    left,
    right,
    ctrl_c,
    ctrl_d,
    other, // an escape sequence or control key lol does not use
};

struct Key {
    KeyKind kind = KeyKind::other;
    char32_t ch = 0;

    friend bool operator==(const Key&, const Key&) = default;
};

// Decodes one read's worth of bytes. A lone ESC at the end of the read is the Esc key (the
// terminal sends a sequence in one write, so a split one is not worth waiting for).
[[nodiscard]] std::vector<Key> decode_keys(std::string_view bytes);

// Where interactive screens read keys from: the tty in the app, a script in tests.
class KeySource {
public:
    KeySource() = default;
    KeySource(const KeySource&) = delete;
    KeySource& operator=(const KeySource&) = delete;
    KeySource(KeySource&&) = delete;
    KeySource& operator=(KeySource&&) = delete;
    virtual ~KeySource() = default;

    // Keys that arrived within `timeout`; empty when none did.
    [[nodiscard]] virtual std::expected<std::vector<Key>, Error>
    read(std::chrono::milliseconds timeout) = 0;
};

} // namespace lol::ui
