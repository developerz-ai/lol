#pragma once

// A made-up key and texts full of it, for the places that shorten a text: a part of a key must not
// come out of any of them.

#include <cstddef>
#include <format>
#include <string>
#include <string_view>

namespace lol::test {

// A key in a text without a blank, as in a URL, so that no cut finds the end of a word: `/` and the
// key over and over, `size` bytes of it or a little more, the first one `at` bytes further on.
inline constexpr std::string_view kFakeKey = "KEY-0123456789";

inline std::string keys_from(std::size_t at, std::size_t size) {
    std::string out(at, '.');
    while (out.size() < size) {
        out += std::format("/{}", kFakeKey);
    }
    return out;
}

// What a session's scrubber does (Services::scrub): it knows a key only whole.
inline std::string without_fake_key(std::string_view text) {
    std::string out(text);
    for (auto i = out.find(kFakeKey); i != std::string::npos; i = out.find(kFakeKey, i)) {
        out.replace(i, kFakeKey.size(), "«redacted»");
    }
    return out;
}

// Any four letters of it in a row are a part of it.
inline bool holds_part_of_key(std::string_view text) {
    for (std::size_t i = 0; i + 4 <= kFakeKey.size(); ++i) {
        if (text.contains(kFakeKey.substr(i, 4))) {
            return true;
        }
    }
    return false;
}

// Of a text that may name it whole, as tool output does: a scrubber takes that one out later.
inline bool holds_cut_key(std::string_view text) {
    return holds_part_of_key(without_fake_key(text));
}

} // namespace lol::test
