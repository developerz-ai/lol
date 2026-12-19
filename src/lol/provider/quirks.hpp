#pragma once

// OpenAI-compat endpoint quirks (docs/idea/15-contracts.md § 2; flag list after pi, research
// coding-agents.md § 4). Defaults come from the base URL host; a 400 that names a parameter
// flips the matching flag, and the learned set is cached per host. No config.

#include <boost/json/value.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

namespace lol::provider {

enum class MaxTokensField : std::uint8_t { max_tokens, max_completion_tokens };

// How a reasoning request is spelled.
enum class ThinkingFormat : std::uint8_t {
    none,            // never send a reasoning parameter
    openai,          // "reasoning_effort": "high"
    openrouter,      // "reasoning": {"effort": "high"}
    thinking_object, // "thinking": {"type": "enabled"} (z.ai, DeepSeek)
    qwen,            // "enable_thinking": true (DashScope)
};

struct Quirks {
    MaxTokensField max_tokens_field = MaxTokensField::max_tokens;
    ThinkingFormat thinking = ThinkingFormat::openai;
    bool developer_role = false;              // system prompt as role "developer"
    bool usage_in_streaming = true;           // stream_options.include_usage
    bool non_null_assistant_content = false;  // "" instead of null on tool-call-only turns
    bool tools_with_tool_history = false;     // "tools": [] when history has tool calls
    bool tool_result_name = false;            // "name" on role "tool" messages
    bool assistant_after_tool_result = false; // a bridge assistant turn before a user turn
    bool mid_convo_system = true;             // else system turns in history become user turns
    bool replay_reasoning = false;            // reasoning_content on assistant turns
    bool prompt_cache_key = false;            // prompt_cache_key = Request::cache_key
    bool claude_cache_control = false;        // cache_control blocks for Claude models
    bool require_parameters = false;          // OpenRouter provider.require_parameters

    bool operator==(const Quirks&) const = default;
};

// Defaults for a base URL's host (openrouter.ai, api.z.ai, api.deepseek.com, api.moonshot.ai,
// dashscope, api.openai.com, localhost → vLLM/Ollama); anything else gets the generic set.
[[nodiscard]] Quirks quirks_for_host(std::string_view host);

// Flips the flag a 400 body names as unsupported, or turns on what the body asks for:
// reasoning_content back, tools beside a tool history, a name on tool results, an assistant turn
// after tool results. Returns true when something changed, so the caller may retry once
// with the new set.
[[nodiscard]] bool learn_from_400(std::string_view body, Quirks& quirks);

[[nodiscard]] boost::json::value to_json(const Quirks& quirks);

// Missing fields keep the given base's value, so a cache written by an older build still loads.
[[nodiscard]] std::optional<Quirks> quirks_from_json(const boost::json::value& json,
                                                     const Quirks& base);

} // namespace lol::provider
