// Fuzz target (findings/tests.md QA9): the config.toml reader. Built with -fsanitize=fuzzer under
// LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which runs the corpus in corpus/toml/
// once.

#include "lol/config/config.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    [[maybe_unused]] const auto parsed = lol::config::parse(text, "fuzz.toml");
    return 0;
}
