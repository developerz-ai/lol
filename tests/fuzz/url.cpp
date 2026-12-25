// Fuzz target: whatever a user writes as a base URL or a proxy, or a server as a Location, what lol
// sends for it holds no byte that could end a line of the request. Built with -fsanitize=fuzzer
// under LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which runs the corpus in
// corpus/url/ once.

#include "lol/net/url.hpp"

#include "lol/net/proxy.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

bool fits_a_request_line(std::string_view text) {
    return !text.empty() && std::ranges::all_of(text, [](char c) { return c > ' ' && c < '\x7f'; });
}

void check(std::string_view text) {
    const auto url = lol::net::parse_url(text);
    if (!url) {
        return;
    }
    if (!fits_a_request_line(url->authority()) || !fits_a_request_line(url->target) ||
        !url->target.starts_with('/')) {
        std::abort();
    }
    // What was understood once is understood the same again: the pool and the rule on where
    // credentials may go both compare origins.
    const auto again = lol::net::parse_url(url->origin() + url->target);
    if (!again || again->origin() != url->origin() || again->target != url->target) {
        std::abort();
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    check(text);
    if (const auto next = lol::net::resolve_url("https://api.test:8443/v1/models?a=b", text)) {
        check(*next);
    }
    if (const auto joined = lol::net::join_url(text, "/v1/messages?beta=true")) {
        check(*joined);
    }
    (void)lol::net::no_proxy_matches(text, "api.test", 443);
    (void)lol::net::no_proxy_matches(text, "10.1.2.3", 443);
    (void)lol::net::no_proxy_matches(text, "::1", 443);
    return 0;
}
