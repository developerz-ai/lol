#pragma once

#include <optional>
#include <string>
#include <utility>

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
};

[[nodiscard]] inline ToolResult ok(std::string text) {
    return ToolResult{.content = std::move(text), .is_error = false, .image = std::nullopt};
}

[[nodiscard]] inline ToolResult fail(std::string text) {
    return ToolResult{.content = std::move(text), .is_error = true, .image = std::nullopt};
}

} // namespace lol::tools
