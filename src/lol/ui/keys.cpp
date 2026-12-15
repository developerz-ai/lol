#include "lol/ui/keys.hpp"

namespace lol::ui {

namespace {

// Length of the UTF-8 sequence led by `b`, 1 for an invalid lead byte.
std::size_t utf8_len(unsigned char b) noexcept {
    if ((b & 0xE0U) == 0xC0U) {
        return 2;
    }
    if ((b & 0xF0U) == 0xE0U) {
        return 3;
    }
    if ((b & 0xF8U) == 0xF0U) {
        return 4;
    }
    return 1;
}

char32_t utf8_decode(std::string_view s) noexcept {
    const auto b0 = static_cast<unsigned char>(s[0]);
    if (s.size() == 1) {
        return b0;
    }
    char32_t cp = b0 & (0x7FU >> s.size());
    for (std::size_t i = 1; i < s.size(); ++i) {
        cp = (cp << 6U) | (static_cast<unsigned char>(s[i]) & 0x3FU);
    }
    return cp;
}

KeyKind arrow(char c) noexcept {
    switch (c) {
    case 'A':
        return KeyKind::up;
    case 'B':
        return KeyKind::down;
    case 'C':
        return KeyKind::right;
    case 'D':
        return KeyKind::left;
    default:
        return KeyKind::other;
    }
}

} // namespace

std::vector<Key> decode_keys(std::string_view bytes) {
    std::vector<Key> keys;
    std::size_t i = 0;
    while (i < bytes.size()) {
        const auto c = static_cast<unsigned char>(bytes[i]);
        if (c == 0x1B) {
            if (i + 1 >= bytes.size() || bytes[i + 1] == '\x1b') {
                keys.push_back({KeyKind::esc});
                ++i;
                continue;
            }
            const char kind = bytes[i + 1];
            if (kind == '[' || kind == 'O') {
                std::size_t j = i + 2;
                while (j < bytes.size() && (static_cast<unsigned char>(bytes[j]) < 0x40 ||
                                            static_cast<unsigned char>(bytes[j]) > 0x7E)) {
                    ++j;
                }
                if (j >= bytes.size()) {
                    keys.push_back({KeyKind::other}); // truncated sequence: drop it whole
                    break;
                }
                keys.push_back({j == i + 2 ? arrow(bytes[j]) : KeyKind::other});
                i = j + 1;
                continue;
            }
            keys.push_back({KeyKind::other}); // Alt+key
            i += 2;
            continue;
        }
        switch (c) {
        case '\r':
        case '\n':
            keys.push_back({KeyKind::enter});
            ++i;
            continue;
        case 0x7F:
        case 0x08:
            keys.push_back({KeyKind::backspace});
            ++i;
            continue;
        case '\t':
            keys.push_back({KeyKind::tab});
            ++i;
            continue;
        case 0x03:
            keys.push_back({KeyKind::ctrl_c});
            ++i;
            continue;
        case 0x04:
            keys.push_back({KeyKind::ctrl_d});
            ++i;
            continue;
        default:
            break;
        }
        if (c < 0x20) {
            keys.push_back({KeyKind::other});
            ++i;
            continue;
        }
        const auto len = utf8_len(c);
        if (i + len > bytes.size()) {
            keys.push_back({KeyKind::other});
            break;
        }
        keys.push_back({KeyKind::text, utf8_decode(bytes.substr(i, len))});
        i += len;
    }
    return keys;
}

} // namespace lol::ui
