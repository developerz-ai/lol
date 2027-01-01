#include "lol/tools/charset.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/tools/web/html.hpp"

#include <algorithm>
#include <cctype>

namespace lol::tools {

namespace {

// What a byte of Windows-1252 is to the one beside it. One from 0x80 to 0x9F is a mark there, but
// for its seven letters.
bool is_digit(unsigned char c) {
    return c >= '0' && c <= '9';
}

bool is_letter(unsigned char c) {
    return std::isalpha(c) != 0 || c >= 0xC0 ||
           std::string_view("\x8A\x8C\x8E\x9A\x9C\x9E\x9F").contains(static_cast<char>(c));
}

bool is_blank(unsigned char c) {
    return c <= ' ' || c == 0xA0;
}

// The byte `charset` has for the character that `text` starts with; nullopt: none.
std::optional<char> byte_of(std::string_view character, char32_t code, Charset charset) {
    if (code < 0x80 || (code >= 0xA0 && code <= 0xFF && charset != Charset::unknown)) {
        return static_cast<char>(code);
    }
    if (charset == Charset::windows1252 && code > 0xFF) {
        for (unsigned byte = 0x80; byte < 0xA0; ++byte) {
            const char c = static_cast<char>(byte);
            if (web::windows1252_to_utf8({&c, 1}) == character) {
                return c;
            }
        }
    }
    return std::nullopt;
}

} // namespace

void CharsetScan::feed(std::string_view bytes) noexcept {
    for (const char at : bytes) {
        const auto c = static_cast<unsigned char>(at);
        if (left_ > 0 && c >= low_ && c <= high_) {
            ++had_;
            low_ = 0x80;
            high_ = 0xBF;
            if (--left_ == 0) {
                ++characters_;
                had_ = 0;
            }
        } else {
            broken_ += had_; // what had begun ends here
            had_ = left_ = 0;
            low_ = 0x80;
            high_ = 0xBF;
            if (c >= 0xC2 && c <= 0xF4) { // RFC 3629: no overlong form, no surrogate
                left_ = c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
                had_ = 1;
                low_ = c == 0xE0 ? 0xA0 : c == 0xF0 ? 0x90 : 0x80;
                high_ = c == 0xED ? 0x9F : c == 0xF4 ? 0x8F : 0xBF;
            } else if (c >= 0x80) {
                ++broken_;
            }
        }
        // A word of another alphabet, or of two Chinese characters, is a run of them. Of Latin
        // letters with an accent hardly three stand side by side, with a quote around them (`«é»`)
        // as well.
        constexpr std::size_t kRun = 3;
        constexpr std::size_t kLetters = 2;
        constexpr unsigned char kSpace = 0xA0; // French has one inside its quotes
        const bool sign = c > kSpace && c < 0xC0;
        run_ = c >= 0x80 && c != kSpace ? run_ + 1 : 0;
        letters_ = run_ > 0 && !sign ? letters_ + 1 : 0;
        other_ = other_ || run_ > kRun || letters_ > kLetters;
        if (c1_ != 0) {
            weigh(before_, c1_, c);
        }
        before_ = last_;
        c1_ = c >= 0x80 && c < 0xA0 ? c : 0;
        last_ = c;
    }
}

void CharsetScan::weigh(unsigned char before, unsigned char c1, unsigned char behind) noexcept {
    const bool starts = !is_letter(before) && !is_digit(before);
    const bool ends = !is_letter(behind) && !is_digit(behind);
    const bool alone = is_blank(before) && is_blank(behind);
    const auto stands = [this](bool fits, bool surely) {
        any_ = true;
        odd_ = odd_ || !fits;
        sure_ = sure_ || (fits && surely);
    };
    // A quote, by the one that begins it: `“a”`, `„a“`, `„a”`, `‘a’`, `‚a‘`, `‹a›`.
    const auto opens = [&] {
        stands(starts && !is_blank(behind) && open_ == 0, false);
        open_ = c1;
    };
    const auto closes = [&] {
        stands(!is_blank(before) && ends, true);
        open_ = 0;
    };
    switch (c1) {
    case 0x80: // €: `5 €`, `€5`
        stands(!is_letter(before) && !is_letter(behind), true);
        break;
    case 0x82: // ‚
    case 0x84: // „
    case 0x8B: // ‹
        opens();
        break;
    case 0x91: // ‘
        open_ == 0x82 ? closes() : opens();
        break;
    case 0x93: // “
        open_ == 0x84 ? closes() : opens();
        break;
    case 0x92: // ’
        if (is_letter(before) && is_letter(behind)) {
            // `don’t`, `it’s`, `we’ll`, `l’homme`, `l’été`; `O’Brien`. MacRoman has its í here:
            // `línea`, `típico`.
            const bool known = behind >= 0xC0 || std::string_view("stdmrvlaeiouyhSTDMRVLAEIOUYH")
                                                     .contains(static_cast<char>(behind));
            stands(known || std::isupper(before) != 0, known);
        } else if (open_ == 0x91) {
            closes();
        } else {
            stands(!is_letter(behind), false); // `the users’ files`, `the ’90s`
        }
        break;
    case 0x94: // ”
        open_ == 0x93 || open_ == 0x84 ? closes() : stands(false, false);
        break;
    case 0x9B: // ›
        open_ == 0x8B ? closes() : stands(false, false);
        break;
    case 0x85: // …, and `à` of CP850, which ends a word too
        stands(true, false);
        break;
    case 0x86: // †
    case 0x87: // ‡
        stands(ends, false);
        break;
    case 0x89: // ‰
        stands(is_digit(before) && ends, true);
        break;
    case 0x95: // •
        stands(alone, true);
        break;
    case 0x96: // –, and the û and the ñ of others between letters
    case 0x97: // —
        stands(!is_letter(before) && !is_letter(behind),
               alone || (is_digit(before) && is_digit(behind)));
        break;
    case 0x99: // ™
        stands(is_letter(before) && ends, false);
        break;
    case 0x8A: // Š
    case 0x8E: // Ž: no capital in the middle of a word
        stands(is_letter(behind) && std::islower(before) == 0, false);
        break;
    case 0x8C: // Œ
        stands(starts && (behind == 'u' || behind == 'U'), true);
        break;
    case 0x9A: // š
    case 0x9E: // ž
        stands(is_letter(before) || is_letter(behind), false);
        break;
    case 0x9C: // œ: `cœur`; `œdème`, `œstrogène` may be another's
        stands(std::string_view("uidst").contains(static_cast<char>(behind)), behind == 'u');
        break;
    default: // ƒ, ˆ, ˜, Ÿ, and the five that Windows-1252 has nothing for
        stands(false, false);
    }
}

Charset CharsetScan::result() const noexcept {
    const auto broken = broken_ + had_;
    if (broken <= characters_) { // none, or a few in what is UTF-8 otherwise
        return Charset::utf8;
    }
    auto whole = *this;
    if (c1_ != 0) {
        whole.weigh(before_, c1_, '\n');
    }
    if (other_ || whole.odd_ || (whole.any_ && (!whole.sure_ || whole.open_ != 0))) {
        return Charset::unknown;
    }
    return whole.any_ ? Charset::windows1252 : Charset::latin1;
}

std::string_view to_string(Charset charset) noexcept {
    switch (charset) {
    case Charset::utf8:
        return "UTF-8";
    case Charset::latin1:
        return "Latin-1";
    case Charset::windows1252:
        return "Windows-1252";
    case Charset::unknown:
        break;
    }
    return "an encoding lol cannot tell";
}

std::optional<std::string> in_charset(std::string_view text, Charset charset) {
    if (charset == Charset::utf8) {
        return std::string(text);
    }
    std::string out;
    out.reserve(text.size());
    while (!text.empty()) {
        const auto next = simd::character_at(text);
        const auto size = std::max<std::size_t>(next.size, 1);
        const auto byte =
            next.size == 0 ? std::nullopt : byte_of(text.substr(0, size), next.code, charset);
        if (!byte) {
            return std::nullopt;
        }
        out += *byte;
        text.remove_prefix(size);
    }
    return out;
}

std::string_view not_in_charset(std::string_view text, Charset charset) {
    while (charset != Charset::utf8 && !text.empty()) {
        const auto next = simd::character_at(text);
        const auto size = std::max<std::size_t>(next.size, 1);
        if (next.size == 0 || !byte_of(text.substr(0, size), next.code, charset)) {
            return text.substr(0, size);
        }
        text.remove_prefix(size);
    }
    return {};
}

} // namespace lol::tools
