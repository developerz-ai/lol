#pragma once

#include "support/fake_provider.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::e2e {

// A tool result as lol sent it back to the model (Anthropic messages body).
struct SentToolResult {
    std::size_t request = 0; // index into the provider's requests
    bool is_error = false;
    std::string text; // the content, text blocks joined
};

// The first request carrying a tool_result for `tool_use_id`; nullopt when none does (or a
// body is not the Anthropic messages shape).
[[nodiscard]] std::optional<SentToolResult>
sent_tool_result(const std::vector<HttpRequest>& requests, std::string_view tool_use_id);

} // namespace lol::e2e
