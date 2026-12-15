#include "lol/simd/simd.hpp"

#include "support/simd_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace simd = lol::simd;
using lol::test::ScopedImplementation;

// Random bytes from a small alphabet, so needles and set members actually occur.
std::string random_text(std::mt19937& rng, std::size_t n, std::string_view alphabet) {
    std::uniform_int_distribution<std::size_t> pick(0, alphabet.size() - 1);
    std::string s(n, '\0');
    for (auto& c : s) {
        c = alphabet[pick(rng)];
    }
    return s;
}

std::size_t naive_find(std::string_view s, std::string_view needle) {
    if (needle.size() > s.size()) {
        return simd::kNpos;
    }
    for (std::size_t i = 0; i + needle.size() <= s.size(); ++i) {
        if (std::memcmp(s.data() + i, needle.data(), needle.size()) == 0) {
            return i;
        }
    }
    return simd::kNpos;
}

std::size_t naive_non_text(std::string_view s) {
    for (std::size_t i = 0; i < s.size(); ++i) {
        const auto b = static_cast<unsigned char>(s[i]);
        if (b < 0x20 || b > 0x7E) {
            return i;
        }
    }
    return simd::kNpos;
}

// Every start of every pattern, the oracle MultiLiteral must never skip.
std::vector<std::size_t> starts(std::string_view s, const std::vector<std::string>& patterns) {
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        for (const auto& p : patterns) {
            const auto window = s.substr(i, p.size());
            if (!window.empty() && p.starts_with(window)) { // a prefix cut by the end counts too
                out.push_back(i);
                break;
            }
        }
    }
    return out;
}

constexpr std::string_view kAlphabet = "ab\n\r\x1b\x7f\x80\xff c-sk";

} // namespace

TEST_CASE("simd: an unknown implementation is refused and the active one stays", "[simd]") {
    const auto before = simd::implementation();
    CHECK_FALSE(simd::use_implementation("NOPE"));
    CHECK(simd::implementation() == before);
    CHECK_THROWS_AS(ScopedImplementation("NOPE"), std::invalid_argument);
    const auto impls = simd::implementations();
    for (const auto& name : impls) {
        const ScopedImplementation use(name);
        CHECK_FALSE(simd::use_implementation("NOPE"));
        CHECK(simd::implementation() == name);
        CHECK(simd::implementations() == impls); // an override never narrows the list
    }
}

TEST_CASE("simd: the scalar reference and at least one SIMD target are available", "[simd]") {
    const auto impls = simd::implementations();
    REQUIRE(impls.size() >= 2);
    CHECK(impls.front() == "scalar");
    for (const auto& name : impls) {
        const ScopedImplementation use(name);
        CHECK(simd::implementation() == name);
    }
    CHECK(simd::implementation() == impls.back()); // the default is the widest
}

TEST_CASE("simd: empty input and edges", "[simd]") {
    for (const auto& name : simd::implementations()) {
        INFO(name);
        const ScopedImplementation use(name);
        CHECK(simd::find_byte("", 'a') == simd::kNpos);
        CHECK(simd::find_either("", 'a', 'b') == simd::kNpos);
        CHECK(simd::find_non_text("") == simd::kNpos);
        CHECK(simd::find_literal("", "") == 0);
        CHECK(simd::find_literal("abc", "") == 0);
        CHECK(simd::find_literal("ab", "abc") == simd::kNpos);
        CHECK(simd::find_literal("abc", "abc") == 0);
        CHECK(simd::find_literal("xabc", "c") == 3);
        CHECK(simd::find_non_text("plain text ~") == simd::kNpos);
        CHECK(simd::find_non_text("tab\there") == 3);
        CHECK(simd::find_non_text("del\x7f") == 3);
        CHECK(simd::find_non_text("\xc3\xa9") == 0);
        const simd::MultiLiteral none;
        CHECK(none.find("anything") == simd::kNpos);
        const simd::MultiLiteral ml({"sk-", "ghp_"});
        CHECK(ml.find("") == simd::kNpos);
        CHECK(ml.find("xx", 5) == simd::kNpos);
        CHECK(ml.find("a sk-1") == 2);
        CHECK(ml.find("trailing s") == 9); // a start cut by the end is a candidate
    }
}

TEST_CASE("simd: kernels equal the naive oracle on random input, every alignment and length",
          "[simd]") {
    std::mt19937 rng(20261215);
    const std::vector<std::string> patterns{"sk-", "ghp_", "-----BEGIN ", "a", "\x80\xff", "cc"};
    for (const auto& name : simd::implementations()) {
        INFO(name);
        const ScopedImplementation use(name);
        const simd::MultiLiteral ml(patterns);
        // A buffer with slack so every start offset (alignment) of every length is tried.
        const auto buffer = random_text(rng, 4096 + 64, kAlphabet);
        for (std::size_t len = 0; len <= 4096; len += len < 300 ? 1 : 61) {
            const std::size_t offset = len % 64;
            const std::string_view s(buffer.data() + offset, len);
            INFO("len " << len << " offset " << offset);
            REQUIRE(simd::find_byte(s, '\x80') == s.find('\x80'));
            REQUIRE(simd::find_either(s, '\n', '\r') == s.find_first_of("\n\r"));
            REQUIRE(simd::find_non_text(s) == naive_non_text(s));
            for (const std::string_view needle : {"ab", "a-sk", "\r\n", "bbbb", "c-sk-"}) {
                REQUIRE(simd::find_literal(s, needle) == naive_find(s, needle));
            }
            // Walking the candidates visits every true start (no false negatives).
            std::vector<std::size_t> visited;
            for (auto at = ml.find(s); at != simd::kNpos; at = ml.find(s, at + 1)) {
                visited.push_back(at);
            }
            for (const auto start : starts(s, patterns)) {
                REQUIRE(std::ranges::binary_search(visited, start));
            }
        }
    }
}

TEST_CASE("simd: hits at the very first and very last byte of long inputs", "[simd]") {
    for (const auto& name : simd::implementations()) {
        INFO(name);
        const ScopedImplementation use(name);
        for (std::size_t len = 1; len <= 1100; ++len) {
            std::string s(len, 'x');
            s.back() = '\n';
            REQUIRE(simd::find_either(s, '\r', '\n') == len - 1);
            REQUIRE(simd::find_byte(s, '\n') == len - 1);
            REQUIRE(simd::find_non_text(s) == len - 1);
            s.front() = '\r';
            REQUIRE(simd::find_either(s, '\r', '\n') == 0);
            if (len >= 3) {
                std::string h(len, 'x');
                h.replace(len - 3, 3, "key");
                REQUIRE(simd::find_literal(h, "key") == len - 3);
            }
        }
    }
}

namespace {

// A stream the way the scrubber runs one: append each chunk to the held-back tail, verify the
// candidates whose whole pattern fits, settle what can no longer start a match, keep the last
// longest - 1 bytes. Returns the absolute start of every verified match.
std::vector<std::size_t> stream_matches(const simd::MultiLiteral& ml,
                                        const std::vector<std::string>& patterns,
                                        const std::vector<std::string_view>& chunks) {
    std::size_t longest = 0;
    for (const auto& p : patterns) {
        longest = std::max(longest, p.size());
    }
    std::vector<std::size_t> out;
    std::string pending;
    std::size_t base = 0; // absolute offset of pending[0]
    const auto scan = [&](bool final) {
        // Starts below `settled` are decided now; later ones wait for more bytes.
        const std::size_t settled =
            final ? pending.size() : (pending.size() >= longest ? pending.size() - longest + 1 : 0);
        for (auto at = ml.find(pending); at != simd::kNpos && at < settled;
             at = ml.find(pending, at + 1)) {
            const auto rest = std::string_view(pending).substr(at);
            if (std::ranges::any_of(patterns,
                                    [&](const std::string& p) { return rest.starts_with(p); })) {
                out.push_back(base + at);
            }
        }
        pending.erase(0, settled);
        base += settled;
    };
    for (const auto chunk : chunks) {
        pending += chunk;
        scan(false);
    }
    scan(true);
    return out;
}

} // namespace

TEST_CASE("simd: a stream finds every match however it is cut into chunks", "[simd]") {
    const std::vector<std::string> patterns{"sk-", "github_pat_", "-----BEGIN ", "ghp_"};
    const std::string text = "ask sk-abc light github_pat_x and -----BEGIN key ghp_ end sk-";
    std::vector<std::size_t> truth;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (std::ranges::any_of(patterns, [&](const std::string& p) {
                return std::string_view(text).substr(i).starts_with(p);
            })) {
            truth.push_back(i);
        }
    }
    REQUIRE(truth.size() == 5);
    for (const auto& name : simd::implementations()) {
        INFO(name);
        const ScopedImplementation use(name);
        const simd::MultiLiteral ml(patterns);
        const std::string_view all(text);
        REQUIRE(stream_matches(ml, patterns, {all}) == truth);
        for (std::size_t cut = 0; cut <= text.size(); ++cut) {
            INFO("cut " << cut);
            REQUIRE(stream_matches(ml, patterns, {all.substr(0, cut), all.substr(cut)}) == truth);
        }
        std::vector<std::string_view> bytes;
        for (std::size_t i = 0; i < text.size(); ++i) {
            bytes.push_back(all.substr(i, 1));
        }
        REQUIRE(stream_matches(ml, patterns, bytes) == truth);
    }
}

TEST_CASE("simd: long needles stay linear and correct", "[simd]") {
    // All 'a' with a needle of 'a's ending in 'b': the first/last-byte filter passes nearly every
    // window. Needles over kMaxFilteredNeedle go to two-way memmem.
    const std::string hay(std::size_t{1} << 20U, 'a');
    for (const auto k :
         {simd::kMaxFilteredNeedle, simd::kMaxFilteredNeedle + 1, std::size_t{4096}}) {
        std::string needle(k, 'a');
        needle[k - 2] = 'b';
        std::string hit = hay;
        hit.replace(hit.size() - k, k, needle);
        for (const auto& name : simd::implementations()) {
            INFO(name << " k " << k);
            const ScopedImplementation use(name);
            REQUIRE(simd::find_literal(hay, needle) == simd::kNpos);
            REQUIRE(simd::find_literal(hit, needle) == hit.size() - k);
        }
    }
}

TEST_CASE("simd: every one of many distinct fingerprints is a candidate (buckets reused)",
          "[simd]") {
    // 40 fingerprints share 8 buckets: each still finds itself, alone in neutral text.
    std::vector<std::string> patterns;
    for (char a = 'A'; a < 'A' + 20; ++a) {
        patterns.push_back(std::string{a, static_cast<char>(a + 1), '_'});
        patterns.push_back(std::string{'#', a, '!'});
    }
    patterns.emplace_back("Z"); // a one-byte pattern: any successor
    for (const auto& name : simd::implementations()) {
        INFO(name);
        const ScopedImplementation use(name);
        const simd::MultiLiteral ml(patterns);
        for (const auto& p : patterns) {
            INFO(p);
            const std::string text = std::string(70, '.') + p + std::string(70, '.');
            std::vector<std::size_t> visited;
            for (auto at = ml.find(text); at != simd::kNpos; at = ml.find(text, at + 1)) {
                visited.push_back(at);
            }
            REQUIRE(std::ranges::binary_search(visited, std::size_t{70}));
        }
    }
}
