#include "lol/tools/web/charset.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/tools/web/html.hpp"

#include <iconv.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <format>
#include <optional>
#include <utility>

namespace lol::tools::web {

namespace {

constexpr std::string_view kReplacement = "\xEF\xBF\xBD";

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// The value of `key` in s (lowercase), quoted or not; empty without one.
std::string_view charset_in(std::string_view s, std::string_view key = "charset=") {
    const auto at = s.find(key);
    if (at == std::string_view::npos) {
        return {};
    }
    s.remove_prefix(at + key.size());
    s.remove_prefix(std::min(s.find_first_not_of("\"' "), s.size()));
    return s.substr(0, s.find_first_of("\"' ;/>\t\r\n"));
}

// What the document says itself: `<?xml encoding=…?>`, else the first <meta> that names one.
// Browsers too look in the first 1024 bytes.
std::string own_charset(std::string_view body) {
    const auto head = lower(body.substr(0, 1024));
    if (head.starts_with("<?xml")) {
        if (const auto found =
                charset_in(std::string_view(head).substr(0, head.find("?>")), "encoding=");
            !found.empty()) {
            return std::string(found);
        }
    }
    for (auto at = head.find("<meta"); at != std::string::npos; at = head.find("<meta", at + 1)) {
        const auto tag = std::string_view(head).substr(at, head.find('>', at) - at);
        if (const auto found = charset_in(tag); !found.empty()) {
            return std::string(found);
        }
    }
    return {};
}

// The names of Windows-1252, which browsers also read Latin-1 and ASCII as.
bool western(std::string_view charset) {
    static constexpr std::array<std::string_view, 11> kNames{"",
                                                             "iso-8859-1",
                                                             "iso8859-1",
                                                             "iso_8859-1",
                                                             "latin1",
                                                             "l1",
                                                             "windows-1252",
                                                             "cp1252",
                                                             "x-cp1252",
                                                             "us-ascii",
                                                             "ascii"};
    return std::ranges::contains(kNames, charset);
}

// The name iconv knows it by: pages use these labels for the larger set that holds it (WHATWG).
std::string_view iconv_name(std::string_view label) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 13> kNames{{
        {"utf-16", "utf-16le"},
        {"gb2312", "gb18030"},
        {"gbk", "gb18030"},
        {"x-gbk", "gb18030"},
        {"shift_jis", "cp932"},
        {"shift-jis", "cp932"},
        {"x-sjis", "cp932"},
        {"windows-31j", "cp932"},
        {"euc-kr", "cp949"},
        {"ks_c_5601-1987", "cp949"},
        {"x-euc-jp", "euc-jp"},
        {"big5", "big5-hkscs"},
        {"iso-8859-9", "windows-1254"},
    }};
    const auto* it =
        std::ranges::find(kNames, label, &std::pair<std::string_view, std::string_view>::first);
    return it == kNames.end() ? label : it->second;
}

class Iconv {
public:
    explicit Iconv(std::string_view from)
        : unit_(from.starts_with("utf-16") ? 2UZ : 1UZ)
        , cd_(::iconv_open("UTF-8", std::string(from).c_str())) {}

    Iconv(const Iconv&) = delete;
    Iconv& operator=(const Iconv&) = delete;
    Iconv(Iconv&&) = delete;
    Iconv& operator=(Iconv&&) = delete;

    ~Iconv() {
        if (*this) {
            ::iconv_close(cd_);
        }
    }

    explicit operator bool() const noexcept {
        return cd_ != reinterpret_cast<iconv_t>(-1); // NOLINT: how POSIX spells it
    }

    // What is no character of the charset, or is cut off at the end, becomes U+FFFD.
    std::string convert(std::string body) {
        std::string out;
        out.reserve(body.size() + body.size() / 2);
        std::array<char, 8192> chunk{};
        char* in = body.data();
        auto left = body.size();
        while (left > 0) {
            char* to = chunk.data();
            auto room = chunk.size();
            const bool done = ::iconv(cd_, &in, &left, &to, &room) != static_cast<std::size_t>(-1);
            const int why = done ? 0 : errno;
            out.append(chunk.data(), chunk.size() - room);
            if (!done && why != E2BIG) {
                out += kReplacement;
                const auto bad = why == EINVAL ? left : std::min(unit_, left);
                in += bad;
                left -= bad;
            }
        }
        return out;
    }

private:
    std::size_t unit_; // the bytes to go on by after one that is no character
    iconv_t cd_;
};

// More characters past ASCII than bytes that are none: UTF-8 with a few broken, not another
// charset, in which such pairs of bytes hardly occur. `repaired`: body with U+FFFD for each of
// them.
bool mostly_utf8(std::string_view body, std::string_view repaired) {
    const auto broken = (repaired.size() - body.size()) / (kReplacement.size() - 1);
    const auto starts = static_cast<std::size_t>(std::ranges::count_if(
        repaired, [](char c) { return (static_cast<unsigned char>(c) & 0xC0U) == 0xC0U; }));
    return starts > 2 * broken;
}

} // namespace

Decoded decode_body(std::string_view body, std::string_view content_type) {
    std::string charset;
    if (body.starts_with("\xEF\xBB\xBF")) {
        body.remove_prefix(3);
        charset = "utf-8";
    } else if (body.starts_with("\xFE\xFF") || body.starts_with("\xFF\xFE")) {
        charset = body.starts_with('\xFE') ? "utf-16be" : "utf-16le";
        body.remove_prefix(2);
    } else {
        const auto type = lower(content_type);
        charset = charset_in(type);
        if (charset.empty() && (type.empty() || type.contains("html") || type.contains("xml"))) {
            charset = own_charset(body);
            if (charset.starts_with("utf-16")) {
                charset = "utf-8"; // its name could be read
            }
        }
    }
    // In these two, bytes that are valid UTF-8 (ASCII even) spell something else.
    if (!charset.starts_with("utf-16") && charset != "iso-2022-jp") {
        auto repaired = simd::valid_utf8(std::string(body));
        if (repaired == body || charset == "utf-8" || charset == "utf8" ||
            mostly_utf8(body, repaired)) {
            return {.text = std::move(repaired), .note = {}};
        }
        if (western(charset)) {
            return {.text = windows1252_to_utf8(body), .note = {}};
        }
    }
    Iconv decoder(iconv_name(charset));
    if (!decoder) {
        return {.text = simd::valid_utf8(std::string(body)),
                .note = std::format("its charset, {}, is unknown here: what is not ASCII in the "
                                    "text below is wrong",
                                    charset)};
    }
    return {.text = decoder.convert(std::string(body)), .note = {}};
}

} // namespace lol::tools::web
