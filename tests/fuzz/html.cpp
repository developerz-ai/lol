// Fuzz target (findings/tests.md QA9): the HTML reader of `web`: parse, extract, meta refresh,
// entities. Built with -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with
// replay_main.cpp, which runs the corpus in corpus/html/ once.

#include "lol/tools/web/html.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view html(reinterpret_cast<const char*>(data), size);
    namespace web = lol::tools::web;
    (void)web::extract(html, "https://example.test/a/b.html", true);
    (void)web::extract(html, "https://example.test/", false);
    (void)web::meta_refresh(html);
    (void)web::decode_entities(html);
    (void)web::resolve_url("https://example.test/a/", html);
    return 0;
}
