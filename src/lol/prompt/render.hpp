#pragma once

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::prompt {

// One `{{name}}` → value binding. Views: the caller keeps the strings alive for the call.
using Var = std::pair<std::string_view, std::string_view>;

struct RenderError {
    std::string message;
};

// Fills every `{{name}}` in `tmpl` (contracts § 10). A placeholder with no binding is an error,
// never a literal left in the prompt: the model would read `{{goal}}` as the goal.
[[nodiscard]] std::expected<std::string, RenderError> render(std::string_view tmpl,
                                                             std::span<const Var> vars);

// The distinct placeholder names in `tmpl`, in order of first use.
[[nodiscard]] std::vector<std::string_view> placeholders(std::string_view tmpl);

} // namespace lol::prompt
