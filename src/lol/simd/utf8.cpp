#include "lol/simd/utf8.hpp"

#include "lol/simd/simd.hpp"

#include <algorithm>

namespace lol::simd {

namespace {

constexpr std::string_view kReplacement = "\xEF\xBF\xBD";

// Index of the first byte at or after `from` that starts no character, or s.size(). Runs of
// ASCII go by at SIMD speed; find_non_text also stops at controls, which are characters.
std::size_t first_invalid(std::string_view s, std::size_t from) noexcept {
    std::size_t i = from;
    while (i < s.size()) {
        const auto run = find_non_text(s.substr(i));
        if (run == kNpos) {
            return s.size();
        }
        i += run;
        const auto n = character_at(s.substr(i)).size;
        if (n == 0) {
            return i;
        }
        i += n;
    }
    return s.size();
}

} // namespace

Character character_at(std::string_view s) noexcept {
    if (s.empty()) {
        return {};
    }
    const auto byte = [s](std::size_t i) {
        return i < s.size() ? static_cast<unsigned char>(s[i]) : 0U;
    };
    const auto lead = byte(0);
    if (lead < 0x80U) {
        return {.code = lead, .size = 1};
    }
    if (lead < 0xC2U || lead > 0xF4U) {
        return {};
    }
    const std::size_t length = lead >= 0xF0U ? 4 : lead >= 0xE0U ? 3 : 2;
    const auto low = lead == 0xE0U ? 0xA0U : lead == 0xF0U ? 0x90U : 0x80U;
    const auto high = lead == 0xEDU ? 0x9FU : lead == 0xF4U ? 0x8FU : 0xBFU;
    if (byte(1) < low || byte(1) > high) {
        return {};
    }
    char32_t code = lead & (0x7FU >> length);
    for (std::size_t i = 1; i < length; ++i) {
        if ((byte(i) & 0xC0U) != 0x80U) {
            return {};
        }
        code = (code << 6U) | (byte(i) & 0x3FU);
    }
    return {.code = code, .size = length};
}

std::string valid_utf8(std::string s) {
    auto bad = first_invalid(s, 0);
    if (bad == s.size()) {
        return s;
    }
    std::string out;
    out.reserve(s.size() + kReplacement.size());
    std::size_t done = 0;
    while (bad < s.size()) {
        out.append(s, done, bad - done);
        out += kReplacement;
        done = bad + 1;
        bad = first_invalid(s, done);
    }
    out.append(s, done);
    return out;
}

std::size_t utf8_floor(std::string_view s, std::size_t n) noexcept {
    const auto cut = std::min(n, s.size());
    // A character is at most 4 bytes: its lead sits at most 3 before the cut.
    for (std::size_t back = 1; back <= 3 && back <= cut; ++back) {
        const auto at = cut - back;
        const auto c = static_cast<unsigned char>(s[at]);
        if ((c & 0xC0U) != 0x80U) {
            return character_at(s.substr(at)).size > back ? at : cut;
        }
    }
    return cut;
}

} // namespace lol::simd
