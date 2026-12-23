#include "lol/ui/keys.hpp"

#include "lol/ui/pastes.hpp"

#include <algorithm>
#include <charconv>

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

// The paste at the start of `bytes` (its start mark) as keys; returns its length, marks included.
std::size_t decode_paste(std::string_view bytes, std::vector<Key>& keys) {
    constexpr std::size_t kMaxChars = 200;
    const auto end = bytes.find(kPasteEnd);
    auto text =
        clean_paste(bytes.substr(0, end).substr(kPasteStart.size(), std::size_t{8} * kMaxChars));
    text.erase(text.find_last_not_of(" \t\n") + 1);
    std::size_t chars = 0;
    for (std::size_t i = 0; i < text.size() && chars < kMaxChars; ++chars) {
        const auto len = std::min(utf8_len(static_cast<unsigned char>(text[i])), text.size() - i);
        const auto ch = utf8_decode(std::string_view{text}.substr(i, len));
        keys.push_back({KeyKind::pasted, ch == U'\n' || ch == U'\t' ? U' ' : ch});
        i += len;
    }
    return end == std::string_view::npos ? bytes.size() : end + kPasteEnd.size();
}

} // namespace

std::vector<Key> decode_keys(std::string_view bytes) {
    std::vector<Key> keys;
    std::size_t i = 0;
    while (i < bytes.size()) {
        const auto c = static_cast<unsigned char>(bytes[i]);
        if (c == 0x1B) {
            if (bytes.substr(i).starts_with(kPasteStart)) {
                i += decode_paste(bytes.substr(i), keys);
                continue;
            }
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
                const auto params = bytes.substr(i + 2, j - i - 2);
                unsigned row = 0;
                std::from_chars(params.data(), params.data() + params.size(), row);
                if (kind == '[' && bytes[j] == 'R' && params.contains(';') && row > 0) {
                    keys.push_back({KeyKind::cursor, static_cast<char32_t>(row)});
                } else {
                    keys.push_back({j == i + 2 ? arrow(bytes[j]) : KeyKind::other});
                }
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

std::size_t incomplete_tail(std::string_view bytes) noexcept {
    // An escape sequence: the last ESC with no final byte after it.
    if (const auto esc = bytes.rfind('\x1b'); esc != std::string_view::npos) {
        const auto rest = bytes.substr(esc);
        if (rest.size() == 1) {
            return 1;
        }
        if (rest[1] == '[' || rest[1] == 'O') {
            const bool finished = std::ranges::any_of(rest.substr(2), [](char ch) {
                const auto u = static_cast<unsigned char>(ch);
                return u >= 0x40 && u <= 0x7E;
            });
            if (!finished) {
                return rest.size();
            }
        }
    }
    // A UTF-8 lead byte whose continuation bytes have not all arrived.
    for (std::size_t back = 1; back <= std::min<std::size_t>(3, bytes.size()); ++back) {
        const auto c = static_cast<unsigned char>(bytes[bytes.size() - back]);
        if ((c & 0xC0U) != 0x80U) { // not a continuation byte: a lead or ASCII
            return c >= 0xC0U && utf8_len(c) > back ? back : 0;
        }
    }
    return 0;
}

} // namespace lol::ui
