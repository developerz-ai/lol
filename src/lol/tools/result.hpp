#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools {

// An image a tool hands back to the model (read of a .png, an MCP image part).
struct Image {
    std::string media_type{};
    std::string base64;
};

// What one tool call returns. Every result is text; an error sets is_error and the text says the
// cause and the next move. The agent maps this onto provider::ToolResult with the call id.
struct ToolResult {
    std::string content{};
    bool is_error = false;
    std::optional<Image> image{};
    // The paths this result recorded as read: whoever spills it instead of showing it (the
    // executor's cap, the loop's step budget) un-reads them, so an edit still asks for a read.
    std::vector<std::filesystem::path> forget_on_spill{};
    // How long the call stood in the heavy queue: a wait, not work of its own (the run's watchdog).
    std::chrono::steady_clock::duration waited{};
    // The call let go for a line of the user's before its command ended: `bash` moved it to the
    // background, or (is_error) never started it.
    bool let_go = false;
    std::vector<Image> more_images{}; // behind `image`, of a call that shows several
};

// The longest prefix of `text` of at most `max` bytes that ends on a character boundary: a cut
// never leaves half a UTF-8 sequence.
[[nodiscard]] inline std::string_view utf8_prefix(std::string_view text, std::size_t max) {
    if (text.size() <= max) {
        return text;
    }
    auto end = max;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
        --end;
    }
    return text.substr(0, end);
}

[[nodiscard]] inline ToolResult ok(std::string text) {
    return ToolResult{.content = std::move(text),
                      .is_error = false,
                      .image = std::nullopt,
                      .forget_on_spill = {},
                      .waited = {},
                      .let_go = false};
}

[[nodiscard]] inline ToolResult fail(std::string text) {
    return ToolResult{.content = std::move(text),
                      .is_error = true,
                      .image = std::nullopt,
                      .forget_on_spill = {},
                      .waited = {},
                      .let_go = false};
}

} // namespace lol::tools
