#include "lol/provider/dialect_util.hpp"

#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>
#include <utility>

namespace lol::provider::detail {

namespace {

constexpr std::size_t kEscape = 6;  // `\ud83d`
constexpr std::size_t kSpelled = 3; // the same half as spell_halves() writes it

bool is_first(unsigned half) {
    return half >= 0xD800 && half < 0xDC00;
}

bool is_second(unsigned half) {
    return half >= 0xDC00 && half < 0xE000;
}

void add_bits(std::string& out, unsigned code, unsigned shift) {
    out += static_cast<char>(0x80U | ((code >> shift) & 0x3FU));
}

// The half that is escaped at `at`; 0: none is.
unsigned escaped_at(std::string_view data, std::size_t at) {
    const auto escape = data.substr(std::min(at, data.size()), kEscape);
    unsigned half = 0;
    if (escape.size() == kEscape && escape.starts_with("\\u")) {
        std::from_chars(escape.data() + 2, escape.data() + kEscape, half, 16);
    }
    return is_first(half) || is_second(half) ? half : 0;
}

// The same of one that spell_halves() wrote. No character begins with these two bytes.
unsigned spelled_at(std::string_view text, std::size_t at) {
    const auto bytes = text.substr(at, kSpelled);
    const auto byte = [&](std::size_t n) { return static_cast<unsigned char>(bytes[n]); };
    return bytes.size() == kSpelled && byte(0) == 0xED && byte(1) >= 0xA0
               ? 0xD000U | ((byte(1) & 0x3FU) << 6U) | (byte(2) & 0x3FU)
               : 0;
}

// `data` with each escaped half that stands alone as the three bytes it would have were it a
// character: no JSON parser takes the one, and ours takes the other when told to. Empty: none does.
std::string spell_halves(std::string_view data) {
    std::string out;
    std::size_t done = 0; // of `data`, what is in `out`
    for (auto at = data.find('\\'); at < data.size(); at = data.find('\\', at)) {
        const auto half = escaped_at(data, at);
        if (half == 0) {
            at += 2; // an escaped backslash is no start of one
        } else if (is_first(half) && is_second(escaped_at(data, at + kEscape))) {
            at += 2 * kEscape;
        } else {
            out += data.substr(done, at - done);
            out += '\xED';
            add_bits(out, half, 6);
            add_bits(out, half, 0);
            at += kEscape;
            done = at;
        }
    }
    return done > 0 ? out.append(data.substr(done)) : std::string{};
}

} // namespace

// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): see the class
EventJson::EventJson(std::string_view data) {
    boost::system::error_code ec{};
    value_ = boost::json::parse(data, ec, &arena_);
    if (ec) {
        if (const auto spelled = spell_halves(data); !spelled.empty()) {
            boost::json::parse_options options{};
            options.allow_invalid_utf8 = true;
            value_ = boost::json::parse(spelled, ec, &arena_, options);
        }
    }
    ok_ = !ec;
}

std::string_view
join_halves(Cut& cut, std::string_view piece, std::string& spare, std::uint64_t text) {
    auto first = std::exchange(cut.text, text) == text ? std::exchange(cut.half, 0) : 0;
    if (first == 0 && !piece.contains('\xED')) {
        cut.half = 0;
        return piece;
    }
    spare.clear();
    for (std::size_t at = 0; at < piece.size();) {
        const auto half = spelled_at(piece, at);
        if (half == 0) {
            spare += piece[at++];
            first = 0; // the one before it stood alone: it says nothing
            continue;
        }
        at += kSpelled;
        if (is_first(half)) {
            first = half;
        } else if (first != 0) {
            const auto code = 0x10000U + ((first - 0xD800U) << 10U) + (half - 0xDC00U);
            spare += static_cast<char>(0xF0U | (code >> 18U));
            add_bits(spare, code, 12);
            add_bits(spare, code, 6);
            add_bits(spare, code, 0);
            first = 0;
        } else {
            spare += "\xEF\xBF\xBD";
        }
    }
    cut.half = first;
    return spare;
}

} // namespace lol::provider::detail
