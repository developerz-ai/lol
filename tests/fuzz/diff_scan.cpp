// Fuzz target (findings/tests.md QA9): the secret and loosening scans over a unified diff. Built
// with -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which runs
// the corpus in corpus/diff_scan/ once.

#include "lol/guards/guards.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view diff(reinterpret_cast<const char*>(data), size);
    (void)lol::guards::scan_diff(diff);
    (void)lol::guards::loosened(diff);
    (void)lol::guards::check_commit_diff(diff);
    return 0;
}
