#pragma once

// A made-up key and texts full of it, and a made-up private key, for the places that shorten a
// text: a part of a key must not come out of any of them.

#include "lol/config/scrub.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <random>
#include <string>
#include <string_view>
#include <vector>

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

// The scrubber of a session that knows the key (Services::scrubber).
inline const config::Scrubber* fake_keys() {
    static const config::Scrubber known{std::vector<std::string>{std::string(kFakeKey)}};
    return &known;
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
    return holds_part_of_key(config::scrubbed(text, fake_keys()));
}

// How a private key begins: a text may also only name it, as this one does.
inline constexpr std::string_view kPemBegin = "-----BEGIN PRIVATE"
                                              " KEY-----";

// The first `size` letters of a private key's body, as mixed as those of a real one.
inline std::string pem_letters(std::size_t size) {
    constexpr std::string_view kLetters =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::minstd_rand next(7); // NOLINT(bugprone-random-generator-seed): the same key each time
    std::string out;
    while (out.size() < size) {
        out += kLetters[(next() >> 8U) % kLetters.size()];
    }
    return out;
}

// It in lines of `width`, each between `before` and `after`.
inline std::string pem_body(std::size_t size,
                            std::size_t width = 64,
                            std::string_view before = "",
                            std::string_view after = "\n") {
    const auto letters = pem_letters(size);
    std::string out;
    for (std::size_t at = 0; at < size; at += width) {
        out += std::format("{}{}{}", before, std::string_view(letters).substr(at, width), after);
    }
    return out;
}

// Any twelve letters of it in a row are a part of it.
inline bool holds_part_of_pem(std::string_view text) {
    static const auto letters = pem_letters(4000);
    for (std::size_t i = 0; i + 12 <= letters.size(); ++i) {
        if (text.contains(std::string_view(letters).substr(i, 12))) {
            return true;
        }
    }
    return false;
}

// `size` bytes of lines without a key, or a line more, the last one `LAST-LINE`.
inline std::string plain_lines(std::size_t size) {
    std::string out;
    for (int i = 0; out.size() < size; ++i) {
        out += std::format("step {} of the build is done\n", i);
    }
    return out + "LAST-LINE\n";
}

} // namespace lol::test
