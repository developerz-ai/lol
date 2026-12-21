// Fuzz target (findings/tests.md QA9): the gunzip of `lol update`, with its output cap. Built with
// -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which runs the
// corpus in corpus/gunzip/ once.

#include "lol/update/gunzip.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view gz(reinterpret_cast<const char*>(data), size);
    const auto out = lol::update::gunzip(gz, std::size_t{1} << 20U);
    if (out && out->size() > (std::size_t{1} << 20U)) {
        __builtin_trap(); // the cap holds whatever the header claims
    }
    return 0;
}
