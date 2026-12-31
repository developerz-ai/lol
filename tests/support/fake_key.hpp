#pragma once

// A made-up key and texts full of it, and a made-up private key, for the places that shorten a
// text: a part of a key must not come out of any of them.

#include "lol/config/scrub.hpp"

#include <algorithm>
#include <array>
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
// A configured one that goes over three lines, and whether a text has a line of it.
inline constexpr std::string_view kWideKey = "one-1111-of-it\ntwo-2222-of-it\nend-3333-of-it";

inline bool holds_part_of_wide(std::string_view text) {
    // With what stands beside them: a commit's hash or a name in /tmp may have the digits alone.
    return text.contains("-1111-") || text.contains("-2222-") || text.contains("-3333-");
}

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

// What a run of tests about PEM prints. It only names a private key's header, and the names of the
// tests are as mixed as a key.
inline std::string log_of_pem_tests() {
    return std::format("=== RUN   TestParsePKCS8PrivateKey\n"
                       "    pkcs8_test.go:41: got \"\", want a block that starts with \"{}\"\n"
                       "--- FAIL: TestParsePKCS8PrivateKey (0.00s)\n"
                       "=== RUN   TestParsePKCS1PrivateKey\n"
                       "    pkcs1_test.go:77: error: x509: failed to parse private key\n"
                       "--- FAIL: TestParsePKCS1PrivateKey (0.00s)\n"
                       "=== RUN   TestMarshalPKCS8PublicKey\n"
                       "panic: runtime error: index out of range [3] with length 3\n"
                       "--- FAIL: TestMarshalPKCS8PublicKey (0.01s)\n"
                       "FAIL\tcrypto/x509\t0.412s\n",
                       kPemBegin);
}

// The lines of it that tell of a failure.
inline constexpr std::array<std::string_view, 6> kPemFailures{
    "--- FAIL: TestParsePKCS8PrivateKey (0.00s)",
    "pkcs1_test.go:77: error: x509: failed to parse private key",
    "--- FAIL: TestParsePKCS1PrivateKey (0.00s)",
    "panic: runtime error: index out of range [3] with length 3",
    "--- FAIL: TestMarshalPKCS8PublicKey (0.01s)",
    "FAIL\tcrypto/x509\t0.412s"};

// What googletest and PHPUnit print at the end: a line ends in the name of a test.
inline constexpr std::array<std::string_view, 3> kPemNames{
    "[  FAILED  ] Pem.ParsePKCS8PrivateKey",
    "[  FAILED  ] Pem.ParsePKCS1PrivateKey",
    "2) App\\Tests\\PemTest::testLoadsPKCS1PrivateKey"};

// The log of a server that names the header once: `count` requests, each with a name as mixed.
inline std::string log_of_requests(int count) {
    auto out = std::format("no block that starts with {}\n", kPemBegin);
    for (int i = 0; i < count; ++i) {
        out += std::format("req=Aq{}Zk7PdWm3XtLb9 error: timeout talking to db\n", 1000 + i);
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

// A configured key longer than any private key: whoever keeps a fixed number of bytes beside a cut
// loses its start, and then nothing knows the rest of it.
inline const std::string& long_key() {
    static const auto key = pem_letters(20UZ * 1024);
    return key;
}

// The first letters of it, or the last ones.
inline bool holds_edge_of_long_key(std::string_view text) {
    const std::string_view key = long_key();
    return text.contains(key.substr(0, 12)) || text.contains(key.substr(key.size() - 12));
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
