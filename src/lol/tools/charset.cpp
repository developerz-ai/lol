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

bool is_capital(unsigned char c) {
    return std::isupper(c) != 0 || (c >= 0xC0 && c < 0xDF);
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
    constexpr std::string_view kMark = "\xEF\xBB\xBF";
    for (const char at : bytes) {
        const auto c = static_cast<unsigned char>(at);
        at_start_ = at_start_ && mark_ < kMark.size() && at == kMark[mark_];
        mark_ += at_start_ ? 1 : 0;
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
        const bool sign = c < 0xC0 && !is_letter(c);
        if (seen_[2] >= 0x80 && seen_[2] < kSpace) {
            weigh(c);
        } else if (c < 0x80 || c == kSpace) {
            weigh_pair(c);
        }
        apart_ = apart_ || is_blank(c);
        run_ = c >= 0x80 && c != kSpace ? run_ + 1 : 0;
        letters_ = run_ > 0 && !sign ? letters_ + 1 : 0;
        other_ = other_ || run_ > kRun || letters_ > kLetters;
        seen_ = {seen_[1], seen_[2], c};
    }
}

void CharsetScan::weigh(unsigned char behind) noexcept {
    const auto before = seen_[1];
    const auto c1 = seen_[2];
    const bool starts = !is_letter(before) && !is_digit(before);
    const bool ends = !is_letter(behind) && !is_digit(behind);
    const bool alone = is_blank(before) && is_blank(behind);
    const bool after_oe = std::string_view("uidst").contains(static_cast<char>(behind));
    const auto stands = [this](bool fits, std::size_t surely) {
        any_ = true;
        odd_ += fits ? 0 : 1;
        sure_ += fits ? surely : 0;
    };
    // A quote, by the one that begins it: `“a”`, `„a“`, `„a”`, `”a”`, `‘a’`, `‚a‘`, `‹a›`. Of a
    // text over several paragraphs each begins with one, and only the last has the end.
    const auto opens = [&](unsigned char& open) {
        const bool fits = starts && !is_blank(behind);
        stands(fits, 0);
        if (fits) {
            open = c1;
            apart_ = false;
        }
    };
    const auto closes = [&](unsigned char& open, bool surely) {
        stands(open != 0 && !is_blank(before) && ends, surely ? 1 : 0);
        open = 0;
    };
    switch (c1) {
    case 0x80: // €: `5 €`, `€5`
        stands(!is_letter(before) && !is_letter(behind), 1);
        break;
    case 0x82: // ‚
    case 0x8B: // ‹
        opens(inner_);
        break;
    case 0x84: // „
        opens(open_);
        break;
    case 0x91: // ‘
        inner_ == 0x82 ? closes(inner_, true) : opens(inner_);
        break;
    case 0x93: // “
        open_ == 0x84 ? closes(open_, true) : opens(open_);
        break;
    case 0x92: // ’
        if (is_letter(before) && is_letter(behind)) {
            // `it’s`, `we’ll`, `l’homme`, `l’été`; `don’t` has it where hardly another letter is.
            // Before the rest stands MacRoman's í as often: `línea`, `típico`.
            const bool known = behind >= 0xC0 || std::string_view("stdmrvlaeiouyhSTDMRVLAEIOUYH")
                                                     .contains(static_cast<char>(behind));
            stands(true, before == 'n' && behind == 't' ? 2 : known ? 1 : 0);
        } else if (inner_ == 0x91 && !is_letter(behind)) {
            closes(inner_, true);
        } else {
            stands(true, is_digit(before) && behind == 's' ? 1 : 0); // `the 1990’s`; `get ’em`
        }
        break;
    case 0x94: // ”
        if (open_ == 0 && starts && !is_blank(behind)) {
            opens(open_); // as Swedish has it
        } else {
            // CP850 has ä and ö for `„` and `”`: `är en miljö`. No word ends in one behind a dot,
            // and hardly one both begins and ends so.
            closes(open_, open_ == 0x93 || !apart_ || !is_letter(before));
        }
        break;
    case 0x9B: // ›
        closes(inner_, true);
        break;
    case 0x85: // …, and `à` of CP850, which ends a word too
        stands(true, 0);
        break;
    case 0x86: // †
    case 0x87: // ‡
        stands(ends, 0);
        break;
    case 0x89: // ‰; what Shift-JIS has behind this byte is never below 0x40
        stands(is_digit(before) && behind < 0x40 && !is_digit(behind), 1);
        break;
    case 0x95: // •
        stands(alone, 1);
        break;
    case 0x96: // –, and the û and the ñ of others between letters
    case 0x97: // —
        stands(!is_letter(before) && !is_letter(behind),
               alone || (is_digit(before) && is_digit(behind)) ? 1 : 0);
        break;
    case 0x99: // ™
        stands(is_letter(before) && ends, 0);
        break;
    case 0x8A: // Š
    case 0x8E: // Ž: no capital in the middle of a word
        stands(is_letter(behind) && std::islower(before) == 0, 0);
        break;
    case 0x8C: // Œ
        stands(starts && (behind == 'U' || after_oe), behind == 'u' || behind == 'U' ? 1 : 0);
        break;
    case 0x9A: // š
    case 0x9E: // ž
        stands(is_letter(before) || is_letter(behind), 0);
        break;
    case 0x9C: // œ: `cœur`; `œdème`, `œstrogène` may be another's
        stands(after_oe, behind == 'u' ? 1 : 0);
        break;
    default: // ƒ, ˆ, ˜, Ÿ, and the five that Windows-1252 has nothing for
        stands(false, 0);
    }
}

// Two bytes past 0xA0 are one character of GBK or EUC-KR as well. As Latin they stand beside a
// plain letter and keep to its case: `créée`, `AÇÃO`, `Ääni`, `café»`, `«État`; and not `%mÔÂ`.
void CharsetScan::weigh_pair(unsigned char behind) noexcept {
    const auto [before, first, second] = seen_;
    if (run_ == 1 && second >= 0xC0) {
        accents_ += std::isalpha(first) != 0 || std::isalpha(behind) != 0 ? 1 : 0;
    }
    if (run_ != 2 || first < 0xA0 || (first < 0xC0 && second < 0xC0)) {
        return;
    }
    const bool in_word = is_letter(before);
    bool fits = in_word || std::isalpha(behind) != 0;
    if (first < 0xC0) { // ¡ « ¿ begin a word, no other sign does
        fits =
            fits && !in_word && std::string_view("\xA1\xAB\xBF").contains(static_cast<char>(first));
    } else if (second < 0xC0) {
        fits = in_word;
    } else if (is_capital(second)) {
        fits = fits && is_capital(first) && std::islower(before) == 0 && std::islower(behind) == 0;
    } else {
        fits = fits && !(in_word && is_capital(first));
    }
    ++(fits ? accents_ : odd_);
}

Charset CharsetScan::result() const noexcept {
    const auto broken = broken_ + had_;
    // It says so itself, or none are broken, or a few in what is UTF-8 otherwise.
    if (mark_ == 3 || broken <= characters_) {
        return Charset::utf8;
    }
    auto whole = *this;
    whole.feed("\n"); // what stands at the end has nothing behind it
    const auto odd = whole.odd_ + (whole.open_ != 0 ? 1 : 0) + (whole.inner_ != 0 ? 1 : 0);
    // Latin-1 has no sign of its own: it is what nothing stands against.
    if (other_ || odd >= (whole.any_ ? whole.sure_ : whole.accents_ + 1)) {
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
