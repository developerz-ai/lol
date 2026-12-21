// Fuzz target (findings/tests.md QA9): edit's matching ladder: text and old string split at the
// first NUL. Built with -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with
// replay_main.cpp, which runs the corpus in corpus/edit_match/ once.

#include "lol/tools/edit_match.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view all(reinterpret_cast<const char*>(data), size);
    const auto nul = all.find('\0');
    const auto text = all.substr(0, nul);
    const auto old = nul == std::string_view::npos ? std::string_view{} : all.substr(nul + 1);
    namespace em = lol::tools::edit;
    if (const auto m = em::find(text, old)) {
        for (const auto& span : m->spans) {
            if (span.begin > span.end || span.end > text.size()) {
                __builtin_trap(); // a span is always a slice of the text searched
            }
            (void)em::reindent(text.substr(span.begin, span.end - span.begin), old, old);
        }
    }
    (void)em::miss_hint(text, old, old);
    (void)em::xml_unescape(old);
    (void)em::count_lines(text);
    return 0;
}
