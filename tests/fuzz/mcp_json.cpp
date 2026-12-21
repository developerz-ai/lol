// Fuzz target (findings/tests.md QA9): the .mcp.json reader, with ${VAR} expansion. Built with
// -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which runs the
// corpus in corpus/mcp_json/ once.

#include "lol/tools/mcp/config.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    const lol::tools::mcp::EnvLookup env = [](std::string_view name) -> std::optional<std::string> {
        if (name == "HOME") {
            return "/srv/fuzz";
        }
        return std::nullopt;
    };
    (void)lol::tools::mcp::parse(text, "/repo/.mcp.json", env);
    [[maybe_unused]] const auto expanded = lol::tools::mcp::expand(text, env);
    return 0;
}
