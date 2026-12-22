#include "lol/tools/web/chrome.hpp"

#include <format>

namespace lol::tools::web {

namespace {

constexpr std::string_view kVersion = "159";
constexpr std::string_view kUserAgent =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/159.0.0.0 "
    "Safari/537.36";

// As this version names itself: the third brand and the order change from version to version.
std::string sec_ch_ua() {
    return std::format(R"("Google Chrome";v="{0}", "Not/A)Brand";v="8", "Chromium";v="{0}")",
                       kVersion);
}

} // namespace

Headers chrome_headers() {
    // A navigation over HTTP/1.1 as Chrome 159 sends it, in its order (net puts Host first).
    // Accept-Encoding lacks Chrome's br and zstd: lol decodes only what it advertises.
    return {
        {"Connection", "keep-alive"},
        {"sec-ch-ua", sec_ch_ua()},
        {"sec-ch-ua-mobile", "?0"},
        {"sec-ch-ua-platform", "\"Linux\""},
        {"Upgrade-Insecure-Requests", "1"},
        {"User-Agent", std::string(kUserAgent)},
        {"Accept",
         "text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,image/apng,"
         "*/*;q=0.8,application/signed-exchange;v=b3;q=0.7"},
        {"Sec-Fetch-Site", "none"},
        {"Sec-Fetch-Mode", "navigate"},
        {"Sec-Fetch-User", "?1"},
        {"Sec-Fetch-Dest", "document"},
        {"Accept-Encoding", "gzip, deflate"},
        {"Accept-Language", "en-US,en;q=0.9"},
    };
}

Headers api_headers() {
    return {
        {"User-Agent", std::string(kUserAgent)},
        {"Accept", "application/json"},
        {"Accept-Encoding", "gzip, deflate"},
        {"Accept-Language", "en-US,en;q=0.9"},
    };
}

} // namespace lol::tools::web
