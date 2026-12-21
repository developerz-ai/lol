// Fuzz target (findings/tests.md QA9): the shell guards: one command line as bash would get it.
// Built with -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which
// runs the corpus in corpus/shell_guards/ once.

#include "lol/guards/guards.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view command(reinterpret_cast<const char*>(data), size);
    namespace guards = lol::guards;
    // No repo root: nothing on disk is read; the parsing is what is fuzzed.
    (void)guards::inspect_command(command, guards::Where{});
    (void)guards::command_words(command);
    (void)guards::commit_scope(command);
    return 0;
}
