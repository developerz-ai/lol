// Fuzz target (findings/tests.md QA9): the `---` header of skills, commands and agents. Built with
// -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which runs the
// corpus in corpus/frontmatter/ once.

#include "lol/agent/frontmatter.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    const auto fm = lol::agent::parse_frontmatter(text);
    // The body is a view into the text it came from.
    if (!fm.body.empty() &&
        (fm.body.data() < text.data() || fm.body.data() + fm.body.size() > text.data() + size)) {
        __builtin_trap();
    }
    (void)fm.get("description");
    (void)fm.list("tools");
    return 0;
}
