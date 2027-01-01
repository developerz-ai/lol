#include "lol/tools/charset.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/tools/web/html.hpp"

#include <algorithm>

namespace lol::tools {

namespace {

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
        c1_ = c1_ || (c >= 0x80 && c < 0xA0);
        hole_ = hole_ || c == 0x81 || c == 0x8D || c == 0x8F || c == 0x90 || c == 0x9D;
    }
}

Charset CharsetScan::result() const noexcept {
    const auto broken = broken_ + had_;
    if (broken <= characters_) { // none, or a few in what is UTF-8 otherwise
        return Charset::utf8;
    }
    if (other_ || hole_) {
        return Charset::unknown;
    }
    return c1_ ? Charset::windows1252 : Charset::latin1;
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
