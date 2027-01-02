// Fuzz target (findings/tests.md QA9): the markdown renderer at every width, and the stream's
// complete prefix. Built with -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with
// replay_main.cpp, which runs the corpus in corpus/markdown/ once.

#include "lol/ui/markdown.hpp"

#include "lol/ui/style.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) {
        return 0;
    }
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view text(reinterpret_cast<const char*>(data) + 1, size - 1);
    const std::size_t width = data[0] % 64; // 0 and 1 included: the narrowest terminals
    (void)lol::ui::render_markdown(text, width, lol::ui::Style{.color = (data[0] & 0x80U) != 0});
    lol::ui::BlockScanner scanner;
    scanner.scan(text);
    if (scanner.done() > text.size()) {
        __builtin_trap();
    }
    return 0;
}
