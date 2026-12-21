#include "lol/provider/quirks.hpp"

#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <string>
#include <utility>

namespace lol::provider {

namespace {

struct BoolField {
    std::string_view name{};
    bool Quirks::* member;
};

constexpr std::array<BoolField, 12> kBoolFields{{
    {"developer_role", &Quirks::developer_role},
    {"usage_in_streaming", &Quirks::usage_in_streaming},
    {"non_null_assistant_content", &Quirks::non_null_assistant_content},
    {"tools_with_tool_history", &Quirks::tools_with_tool_history},
    {"tool_result_name", &Quirks::tool_result_name},
    {"assistant_after_tool_result", &Quirks::assistant_after_tool_result},
    {"mid_convo_system", &Quirks::mid_convo_system},
    {"replay_reasoning", &Quirks::replay_reasoning},
    {"prompt_cache_key", &Quirks::prompt_cache_key},
    {"claude_cache_control", &Quirks::claude_cache_control},
    {"require_parameters", &Quirks::require_parameters},
    {"cache_ttl", &Quirks::cache_ttl},
}};

constexpr std::array<std::string_view, 5> kThinking{
    "none", "openai", "openrouter", "thinking_object", "qwen"};
constexpr std::array<std::string_view, 2> kMaxTokens{"max_tokens", "max_completion_tokens"};

bool host_is(std::string_view host, std::string_view domain) {
    return host == domain || (host.size() > domain.size() && host.ends_with(domain) &&
                              host[host.size() - domain.size() - 1] == '.');
}

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// A 400 we learn from complains about a parameter, not about the prompt.
// The parameter itself is refused (not its value).
bool names_an_unsupported_parameter(std::string_view body) {
    static constexpr std::array<std::string_view, 8> kMarkers{"unsupported",
                                                              "not supported",
                                                              "unknown",
                                                              "unrecognized",
                                                              "extra",
                                                              "not permitted",
                                                              "not allowed",
                                                              "does not support"};
    return std::ranges::any_of(kMarkers,
                               [&](std::string_view m) { return body.find(m) != body.npos; });
}

// Refused, or one of its values refused ("invalid value: 'developer'").
bool names_a_bad_parameter(std::string_view body) {
    return names_an_unsupported_parameter(body) || body.find("invalid") != body.npos;
}

bool mentions(std::string_view body, std::string_view param) {
    return body.find(param) != std::string_view::npos;
}

// Asked for, not refused: "The `reasoning_content` in the thinking mode must be passed back to the
// API." (DeepSeek), "reasoning_content is missing in assistant tool call message" (Moonshot).
// Only when reasoning_content itself is what is missing: "… is not allowed when the thinking field
// is missing" refuses it.
bool wants_reasoning_back(std::string_view body) {
    return (mentions(body, "reasoning_content") && mentions(body, "must be passed back")) ||
           mentions(body, "reasoning_content is missing") ||
           mentions(body, "missing reasoning_content");
}

// What an endpoint requires of the history, each in the words of the one that is known to say it.
// "tools": [] when the history has tool calls: LiteLLM before Anthropic ("doesn't support tool
// calling without `tools=` param specified"), Bedrock behind a gateway ("The toolConfig field must
// be defined when using toolUse and toolResult content blocks").
bool wants_tools_with_history(std::string_view body) {
    return mentions(body, "without `tools=`") ||
           (mentions(body, "toolconfig") && mentions(body, "must be defined"));
}

// "name" on tool results: Gemini's OpenAI endpoint ("function_response.name: Name cannot be
// empty").
bool wants_tool_result_name(std::string_view body) {
    return mentions(body, "function_response.name");
}

// A bridge assistant turn between tool results and the next user turn: Mistral ("Unexpected role
// 'user' after role 'tool'").
bool wants_assistant_after_tool(std::string_view body) {
    return mentions(body, "unexpected role 'user' after role 'tool'");
}

// Whether the request body `v` sent `param`: as a key, or as a role (`developer`), anywhere but
// in what the model's tools and calls hold. A tool schema's `reasoning` property, or a call's
// argument of that name, is no parameter lol sent.
bool sent_param(const boost::json::value& v, std::string_view param) {
    if (const auto* a = v.if_array()) {
        return std::ranges::any_of(
            *a, [&](const boost::json::value& e) { return sent_param(e, param); });
    }
    const auto* o = v.if_object();
    if (o == nullptr) {
        return false;
    }
    const bool tool_use = json::string_at(*o, "type") == "tool_use";
    for (const auto& field : *o) {
        const std::string_view key = field.key();
        if (key == param) {
            return true;
        }
        if (key == "role" && field.value().is_string() && field.value().as_string() == param) {
            return true;
        }
        if (key == "parameters" || key == "input_schema" || key == "schema" ||
            (tool_use && key == "input")) {
            continue;
        }
        if (sent_param(field.value(), param)) {
            return true;
        }
    }
    return false;
}

} // namespace

ThinkingForm thinking_form_for(std::string_view model) {
    const auto name = lower(model);
    const auto at = name.find("claude");
    if (at == std::string::npos) {
        return ThinkingForm::budget;
    }
    // The first short number after "claude" is the major version, the next one (if short too) the
    // minor: "claude-opus-4-6", "claude-sonnet-4.6", "claude-3-7-sonnet"; a date
    // ("claude-opus-4-20250514") is no minor.
    std::optional<int> major;
    int minor = 0;
    std::size_t i = at;
    while (i < name.size()) {
        if (std::isdigit(static_cast<unsigned char>(name[i])) == 0) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < name.size() && std::isdigit(static_cast<unsigned char>(name[end])) != 0) {
            ++end;
        }
        const bool short_number = end - i <= 2;
        const int value = short_number ? std::stoi(name.substr(i, end - i)) : 0;
        if (!major) {
            if (!short_number) {
                break;
            }
            major = value;
        } else {
            minor = short_number ? value : 0;
            break;
        }
        // Only a number right after a separator is the minor: "4-6", "4.6".
        if (end + 1 >= name.size() || (name[end] != '-' && name[end] != '.') ||
            std::isdigit(static_cast<unsigned char>(name[end + 1])) == 0) {
            break;
        }
        i = end + 1;
    }
    if (!major) {
        return ThinkingForm::adaptive; // a new name without a number: current models are adaptive
    }
    constexpr int kAdaptiveMajor = 4;
    constexpr int kAdaptiveMinor = 6;
    return *major > kAdaptiveMajor || (*major == kAdaptiveMajor && minor >= kAdaptiveMinor)
               ? ThinkingForm::adaptive
               : ThinkingForm::budget;
}

std::optional<ThinkingForm> thinking_form_from_400(std::string_view raw_body, ThinkingForm sent) {
    const auto body = lower(raw_body);
    // `"thinking.type.<form>" is not supported`, quoted plainly or JSON-escaped: the form the
    // refusal is about, not the one it recommends in the same sentence.
    const auto refuses = [&](std::string_view form) {
        const auto said = std::format("thinking.type.{}", form);
        for (auto at = body.find(said); at != std::string::npos; at = body.find(said, at + 1)) {
            auto rest = std::string_view{body}.substr(at + said.size());
            while (!rest.empty() && (rest.front() == '"' || rest.front() == '\\')) {
                rest.remove_prefix(1);
            }
            if (rest.starts_with(" is not supported")) {
                return true;
            }
        }
        return false;
    };
    if (sent == ThinkingForm::budget && refuses("enabled")) {
        return ThinkingForm::adaptive;
    }
    if (sent == ThinkingForm::adaptive &&
        (mentions(body, "adaptive thinking is not supported") || refuses("adaptive"))) {
        return ThinkingForm::budget;
    }
    return std::nullopt;
}

Quirks quirks_for_host(std::string_view host) {
    Quirks q{};
    if (host_is(host, "api.openai.com")) {
        q.max_tokens_field = MaxTokensField::max_completion_tokens;
        q.developer_role = true;
        q.prompt_cache_key = true;
    } else if (host_is(host, "openrouter.ai")) {
        q.thinking = ThinkingFormat::openrouter;
        q.claude_cache_control = true;
        q.require_parameters = true;
    } else if (host_is(host, "z.ai") || host_is(host, "bigmodel.cn") ||
               host_is(host, "deepseek.com")) {
        q.thinking = ThinkingFormat::thinking_object;
        q.replay_reasoning = true;
    } else if (host_is(host, "moonshot.ai") || host_is(host, "moonshot.cn")) {
        q.thinking = ThinkingFormat::none;
        q.replay_reasoning = true;
        q.non_null_assistant_content = true;
    } else if (host.find("dashscope") != std::string_view::npos) {
        q.thinking = ThinkingFormat::qwen;
    } else if (host == "localhost" || host == "127.0.0.1" || host == "::1" || host == "[::1]") {
        // vLLM / Ollama / llama.cpp: chat templates often reject a system turn that is not first
        // and differ in how reasoning is switched on.
        q.thinking = ThinkingFormat::none;
        q.mid_convo_system = false;
        q.non_null_assistant_content = true;
    }
    return q;
}

bool learn_from_400(std::string_view raw_body, std::string_view sent, Quirks& quirks) {
    const std::string body = lower(raw_body);
    // The parameter as a key (or a role) of what was sent, never a word inside its text.
    boost::system::error_code ec;
    const auto request = boost::json::parse(sent, ec);
    const auto was_sent = [&](std::string_view param) { return !ec && sent_param(request, param); };
    const auto refused = [&](std::string_view param) {
        return mentions(body, param) && was_sent(param);
    };
    const Quirks before = quirks;
    if (wants_reasoning_back(body)) {
        // Behind a gateway the host does not say which vendor answers; its 400 does.
        quirks.replay_reasoning = true;
        return quirks != before;
    }
    // Asked for, like the reasoning above: these never name a refused parameter.
    if (wants_tools_with_history(body)) {
        quirks.tools_with_tool_history = true;
        return quirks != before;
    }
    if (wants_tool_result_name(body)) {
        quirks.tool_result_name = true;
        return quirks != before;
    }
    if (wants_assistant_after_tool(body)) {
        quirks.assistant_after_tool_result = true;
        return quirks != before;
    }
    if (!names_a_bad_parameter(body)) {
        return false;
    }

    // "'max_tokens' is not supported … use 'max_completion_tokens'": the first named is the bad
    // one. Only a refused name switches fields: "invalid value for max_completion_tokens: must
    // be at least 1" is about the value, and the other spelling would fail the same way.
    // With one name in the message, that one is refused; with both, the first.
    const auto max_tokens_at = body.find("max_tokens");
    const auto completion_at = body.find("max_completion_tokens");
    if (names_an_unsupported_parameter(body) &&
        (max_tokens_at != body.npos || completion_at != body.npos)) {
        const auto refused_field = max_tokens_at < completion_at
                                       ? MaxTokensField::max_tokens
                                       : MaxTokensField::max_completion_tokens;
        const auto name =
            refused_field == MaxTokensField::max_tokens ? "max_tokens" : "max_completion_tokens";
        if (quirks.max_tokens_field == refused_field && was_sent(name)) {
            quirks.max_tokens_field = refused_field == MaxTokensField::max_tokens
                                          ? MaxTokensField::max_completion_tokens
                                          : MaxTokensField::max_tokens;
        }
    }

    if (refused("stream_options")) {
        quirks.usage_in_streaming = false;
    }
    if (refused("developer")) {
        quirks.developer_role = false;
    }
    if (refused("prompt_cache_key")) {
        quirks.prompt_cache_key = false;
    }
    // ThinkingFormat::openai is reasoning_effort in Chat and a reasoning object in Responses: a
    // refusal naming either turns it off.
    if (refused("reasoning_content")) {
        quirks.replay_reasoning = false;
    } else if (((quirks.thinking == ThinkingFormat::openai ||
                 quirks.thinking == ThinkingFormat::openrouter) &&
                mentions(body, "reasoning") &&
                (was_sent("reasoning") || was_sent("reasoning_effort"))) ||
               (quirks.thinking == ThinkingFormat::thinking_object && refused("thinking")) ||
               (quirks.thinking == ThinkingFormat::qwen && refused("enable_thinking"))) {
        quirks.thinking = ThinkingFormat::none;
    }
    if (refused("cache_control")) {
        quirks.claude_cache_control = false;
    }
    // require_parameters is never learned away: it is what keeps OpenRouter from routing to a
    // backend that silently drops a parameter (contracts § 2). A refusal surfaces as the 400.
    return quirks != before;
}

boost::json::value to_json(const Quirks& quirks) {
    boost::json::object o{};
    o["max_tokens_field"] = kMaxTokens.at(std::to_underlying(quirks.max_tokens_field));
    o["thinking"] = kThinking.at(std::to_underlying(quirks.thinking));
    for (const auto& f : kBoolFields) {
        o[f.name] = quirks.*(f.member);
    }
    return o;
}

std::optional<Quirks> quirks_from_json(const boost::json::value& json, const Quirks& base) {
    const auto* o = json.if_object();
    if (o == nullptr) {
        return std::nullopt;
    }
    Quirks q = base;
    if (const auto field = json::string_at(*o, "max_tokens_field"); !field.empty()) {
        const auto* it = std::ranges::find(kMaxTokens, field);
        if (it == kMaxTokens.end()) {
            return std::nullopt;
        }
        q.max_tokens_field = static_cast<MaxTokensField>(it - kMaxTokens.begin());
    }
    if (const auto thinking = json::string_at(*o, "thinking"); !thinking.empty()) {
        const auto* it = std::ranges::find(kThinking, thinking);
        if (it == kThinking.end()) {
            return std::nullopt;
        }
        q.thinking = static_cast<ThinkingFormat>(it - kThinking.begin());
    }
    for (const auto& f : kBoolFields) {
        if (const auto* v = o->if_contains(f.name); v != nullptr && v->is_bool()) {
            q.*(f.member) = v->get_bool();
        }
    }
    return q;
}

} // namespace lol::provider
