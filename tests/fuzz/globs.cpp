// Fuzz target (findings/tests.md QA9): glob matching and overlap: pattern and path split at the
// first NUL. Built with -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with
// replay_main.cpp, which runs the corpus in corpus/globs/ once.

#include "lol/agent/glob.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view all(reinterpret_cast<const char*>(data), size);
    const auto nul = all.find('\0');
    const auto pattern = all.substr(0, nul);
    const auto path = nul == std::string_view::npos ? std::string_view{} : all.substr(nul + 1);
    (void)lol::agent::glob_match(pattern, path);
    (void)lol::agent::glob_match_anchored(pattern, path);
    (void)lol::agent::globs_overlap(pattern, path);
    (void)lol::agent::glob_expands(pattern);
    return 0;
}
