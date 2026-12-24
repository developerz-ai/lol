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
    text,   // a printable character in `ch`
    pasted, // one from a paste, where a line break is a space: text, never a choice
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
    cursor, // no key: the terminal's answer to where the cursor is, its row (1-based) in `ch`
    other,  // an escape sequence or control key lol does not use
};

struct Key {
    KeyKind kind = KeyKind::other;
    char32_t ch = 0;

    friend bool operator==(const Key&, const Key&) = default;
};

// Decodes bytes into keys. Of a paste (a bracketed one, up to its end mark or the end of `bytes`)
// only the start counts: what these screens take is one short line. A lone ESC at the end is the
// Esc key: a reader that may have cut a sequence short asks incomplete_tail() first and waits
// briefly for the rest.
[[nodiscard]] std::vector<Key> decode_keys(std::string_view bytes);

// Bytes at the end of `bytes` that start a key but do not finish it: an ESC, an unfinished
// `ESC [` / `ESC O` sequence, or the lead of a multi-byte UTF-8 character. 0 when complete.
[[nodiscard]] std::size_t incomplete_tail(std::string_view bytes) noexcept;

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
