#pragma once

// OpenAI-compat endpoint quirks (docs/idea/15-contracts.md § 2; flag list after pi, research
// coding-agents.md § 4). Defaults come from the base URL host and, behind a gateway, from the
// vendor of the model it is asked for; a 400 that names a parameter lol sent flips the matching
// flag, and the learned set is cached per host and model for a week. No config.

#include <boost/json/value.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

namespace lol::provider {

struct Usage; // message.hpp

enum class MaxTokensField : std::uint8_t { max_tokens, max_completion_tokens };

// How a reasoning request is spelled.
enum class ThinkingFormat : std::uint8_t {
    none,            // never send a reasoning parameter
    openai,          // "reasoning_effort": "high"
    openrouter,      // "reasoning": {"effort": "high"}
    thinking_object, // "thinking": {"type": "enabled"} + "reasoning_effort" (z.ai, DeepSeek)
    qwen,            // "enable_thinking": true (DashScope)
};

// The effort words a model takes up to high (over it: Quirks::over_high). A level it does not know
// is a 400, and one it is not told is its own default, the dearest there is (z.ai and Kimi: max).
enum class Efforts : std::uint8_t {
    low_medium_high, // as asked
    low_high,        // no medium: it goes as high (z.ai, DeepSeek, Kimi: low, high, max), unless
                     // the model list names one (Quirks::listed_levels)
    none,            // takes no level
};

struct Quirks {
    MaxTokensField max_tokens_field = MaxTokensField::max_tokens;
    ThinkingFormat thinking = ThinkingFormat::openai;
    Efforts efforts = Efforts::low_medium_high;
    bool effort_none = false;       // effort "none" turns thinking off; else "low" is least
    bool over_high = true;          // xhigh and max, where the model list names them
    bool listed_levels = true;      // medium too, over Efforts::low_high
    bool thinking_off = true;       // the vendor's switch for off; else off is the least level
    bool developer_role = false;    // system prompt as role "developer"
    bool usage_in_streaming = true; // stream_options.include_usage
    bool non_null_assistant_content = false;  // "" instead of null on tool-call-only turns
    bool tools_with_tool_history = false;     // "tools": [] when history has tool calls
    bool tool_result_name = false;            // "name" on role "tool" messages
    bool assistant_after_tool_result = false; // a bridge assistant turn before a user turn
    bool mid_convo_system = true;             // else system turns in history become user turns
    bool replay_reasoning = false;            // reasoning_content on assistant turns
    bool reasoning_on_every_turn = false;     // " " where a turn has no reasoning to send back
    bool reasoning_details = false;           // OpenRouter's signed reasoning, sent back as it came
    bool keep_thinking = false;               // thinking.clear_thinking: false (z.ai)
    bool prompt_cache_key = false;            // prompt_cache_key = the session key
    bool cache_options = false;               // OpenAI's cache fields for a pays_to_cache() model
    bool cache_marks = false;                 // cache_control blocks for a model cached_by_mark()
    bool require_parameters = false;          // OpenRouter provider.require_parameters
    bool billed_cost = false; // usage.cost is what the call cost, in USD (OpenRouter)
    bool cache_ttl = true;    // Anthropic format: `ttl: "1h"` on cache marks
    // Request::keep_warm, `max_tokens: 0`: documented for Anthropic's own API alone
    // (platform.claude.com, Prompt caching § Pre-warming the cache). What a gateway in between
    // makes of it, or bills for it, nobody says.
    bool keep_warm = false;

    bool operator==(const Quirks&) const = default;
};

// How an Anthropic-format request asks for thinking. One host serves both kinds, so the form is
// chosen per model, never per host: the model list's `capabilities.thinking.types.adaptive`, else
// a 400 that named the other form, else the model's name.
enum class ThinkingForm : std::uint8_t {
    budget,   // thinking {type: enabled, budget_tokens}: Claude 4.5 and older, any other model
    adaptive, // thinking {type: adaptive} + output_config.effort: Claude 4.6 and later
};

// By name: adaptive for a Claude model of version 4.6 or later or of no version ("claude-mythos-
// preview"); budget for older Claude and for every other model (z.ai's GLM documents only that).
[[nodiscard]] ThinkingForm thinking_form_for(std::string_view model);

// The form a 400 asks for instead of the one sent ("\"thinking.type.enabled\" is not supported
// … use \"thinking.type.adaptive\"", "adaptive thinking is not supported on this model"), or
// nullopt when the 400 is about something else.
[[nodiscard]] std::optional<ThinkingForm> thinking_form_from_400(std::string_view body,
                                                                 ThinkingForm sent);

// Defaults for a base URL's host (openrouter.ai, api.z.ai, api.deepseek.com, api.moonshot.ai,
// dashscope, api.openai.com, localhost → vLLM/Ollama); anything else gets the generic set.
[[nodiscard]] Quirks quirks_for_host(std::string_view host);

// Whether a model's name says who makes it ("glm-5.4", "moonshotai/kimi-k3"), so that lol knows
// what it needs: any of the vendors below.
[[nodiscard]] bool says_vendor(std::string_view model);

// `quirks` (the host's) as `model` needs them. A host lol does not know is a gateway: what counts
// is the vendor that serves the model behind it, as the model's name says it (Request::stands_for
// where the gateway's own word is another). A known host keeps its own set.
// Of a model that always thinks, on any host: off is its least level.
[[nodiscard]] Quirks quirks_for_model(Quirks quirks, std::string_view host, std::string_view model);

// The vendor caches this model's prompt where a `cache_control` block says so (Claude, and Qwen,
// whose automatic cache promises no hit). Every other vendor caches the prefix by itself: marks
// would buy nothing (OpenAI, z.ai, DeepSeek, Kimi, MiniMax), and Gemini pays to store each one.
[[nodiscard]] bool cached_by_mark(std::string_view model);

// GPT-5.6 and later: what is written to the cache costs a quarter more than plain input, and is
// written unless the request says no.
[[nodiscard]] bool pays_to_cache(std::string_view model);

// How long what `last`, a reply of `model`, read or wrote stays in the vendor's cache when nobody
// asks again. By the vendors' docs of 2026-12-25: five minutes or an hour for a mark, half an hour
// for a pays_to_cache() model. The others promise nothing and keep it from minutes to a day: an
// hour, as taking a warm cache for a cold one costs more than the reverse.
[[nodiscard]] std::chrono::minutes cache_life(std::string_view model, const Usage& last);

// Flips the flag a 400 body names as unsupported, or turns on what the body asks for:
// reasoning_content back (and on every turn, when it was sent already), tools beside a tool
// history, a name on tool results, an assistant turn after tool results. An effort of "none" that
// is refused ("Reasoning is mandatory for this endpoint") is "low" from then on, and so is the
// vendor's switch for off ("thinking.type only supports enabled"). A refusal counts
// only for a parameter `sent` (the request body that got the 400) holds: a 400 that merely mentions
// one lol did not send teaches nothing. Returns true when something changed, so the caller may
// retry once with the new set.
[[nodiscard]] bool learn_from_400(std::string_view body, std::string_view sent, Quirks& quirks);

// This 400 refuses the level over `high` that `sent`, a request in any format, asked for.
[[nodiscard]] bool refuses_level(std::string_view body, std::string_view sent);

[[nodiscard]] boost::json::value to_json(const Quirks& quirks);

// Missing fields keep the given base's value, so a cache written by an older build still loads.
[[nodiscard]] std::optional<Quirks> quirks_from_json(const boost::json::value& json,
                                                     const Quirks& base);

} // namespace lol::provider
