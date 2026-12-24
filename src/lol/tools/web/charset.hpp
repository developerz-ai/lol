#pragma once

// A response body as UTF-8, whatever charset it came in (WHATWG Encoding: a byte order mark, then
// the Content-Type, then a page's <meta>). The decoding is libc's iconv.

#include <string>
#include <string_view>

namespace lol::tools::web {

struct Decoded {
    std::string text; // always valid UTF-8
    std::string note; // what the reader should know, when the charset could not be decoded
};

// Valid UTF-8 is kept as it is, whatever its label says (mislabelled pages are common), without its
// byte order mark; so is a page that is UTF-8 but for a few bytes, each of them as U+FFFD. A body
// that names no charset and is no UTF-8 is Windows-1252, as in a browser.
[[nodiscard]] Decoded decode_body(std::string_view body, std::string_view content_type);

} // namespace lol::tools::web
