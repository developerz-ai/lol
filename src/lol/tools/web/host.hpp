#pragma once

// The part of a URL between its `//` and its path: a host in letters outside ASCII
// (`bücher.example`), as the DNS and TLS name it, and the `user:password@` in front of one.

#include <optional>
#include <string>
#include <string_view>

namespace lol::tools::web {

// `bücher.example`, percent-encoded or not, as `xn--bcher-kva.example` (RFC 3492, each label for
// itself, in small letters as browsers do for the alphabets of Europe). Letters written in two
// parts (`u` and a diaeresis) stay so. nullopt: a host in ASCII, or one that no name can have.
[[nodiscard]] std::optional<std::string> ascii_host(std::string_view host);

// The `user:password` of a URL (as encode_url() leaves it), taken out of it.
std::string take_login(std::string& url);

// A URL, or a text with any number of them, as it may be shown: none of them with its login.
[[nodiscard]] std::string without_login(std::string_view text);

} // namespace lol::tools::web
