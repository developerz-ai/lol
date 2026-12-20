// Fuzz target (findings/tests.md QA9): Set-Cookie headers and HTTP dates. Built with
// -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which runs the
// corpus in corpus/cookies/ once.

#include "lol/tools/web/cookies.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view header(reinterpret_cast<const char*>(data), size);
    namespace web = lol::tools::web;
    const auto request = web::split_url("https://www.example.test/a/b?c=d");
    if (!request) {
        __builtin_trap();
    }
    const auto now = web::Clock::time_point{} + std::chrono::hours{24 * 365 * 56};
    (void)web::parse_set_cookie(header, *request, now);
    (void)web::parse_http_date(header);
    (void)web::split_url(header);
    return 0;
}
