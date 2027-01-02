#include "lol/provider/quirks.hpp"

#include "lol/provider/json_util.hpp"
#include "lol/provider/message.hpp"
#include "lol/provider/reasoning.hpp"

#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <string>
#include <utility>

namespace lol::provider {

namespace {

struct BoolField {
    std::string_view name{};
    bool Quirks::* member;
};

constexpr std::array<BoolField, 22> kBoolFields{{
    {"effort_none", &Quirks::effort_none},
    {"over_high", &Quirks::over_high},
    {"developer_role", &Quirks::developer_role},
    {"usage_in_streaming", &Quirks::usage_in_streaming},
    {"non_null_assistant_content", &Quirks::non_null_assistant_content},
    {"tools_with_tool_history", &Quirks::tools_with_tool_history},
    {"tool_result_name", &Quirks::tool_result_name},
    {"assistant_after_tool_result", &Quirks::assistant_after_tool_result},
    {"mid_convo_system", &Quirks::mid_convo_system},
    {"replay_reasoning", &Quirks::replay_reasoning},
    {"reasoning_on_every_turn", &Quirks::reasoning_on_every_turn},
    {"reasoning_details", &Quirks::reasoning_details},
    {"keep_thinking", &Quirks::keep_thinking},
    {"prompt_cache_key", &Quirks::prompt_cache_key},
    {"cache_options", &Quirks::cache_options},
    {"cache_marks", &Quirks::cache_marks},
    {"require_parameters", &Quirks::require_parameters},
    {"billed_cost", &Quirks::billed_cost},
    {"cache_ttl", &Quirks::cache_ttl},
    {"listed_levels", &Quirks::listed_levels},
    {"thinking_off", &Quirks::thinking_off},
    {"keep_warm", &Quirks::keep_warm},
}};

constexpr std::array<std::string_view, 5> kThinking{
    "none", "openai", "openrouter", "thinking_object", "qwen"};
constexpr std::array<std::string_view, 3> kEfforts{"low_medium_high", "low_high", "none"};
constexpr std::array<std::string_view, 2> kMaxTokens{"max_tokens", "max_completion_tokens"};

// What the vendor of a model needs, whoever relays the call to it: found by a word in the model's
// id, first match wins. Sources: docs.z.ai (thinking mode, chat completion), api-docs.deepseek.com
// (thinking mode), platform.kimi.ai (thinking models), platform.minimax.io (OpenAI API).
struct Vendor {
    std::string_view word{};
    Efforts efforts = Efforts::low_medium_high;
    bool replay_reasoning = false;
    bool reasoning_on_every_turn = false;
    bool cache_marks = false;
};

constexpr std::array<Vendor, 8> kVendors{{
    {.word = "claude", .cache_marks = true},
    // Reasoning is part of the cached prefix: left out, the cache misses from that turn on.
    {.word = "glm", .efforts = Efforts::low_high, .replay_reasoning = true},
    {.word = "zai", .efforts = Efforts::low_high, .replay_reasoning = true}, // GLM's seller
    // "reasoning_content must be fully passed back in all subsequent requests", else a 400.
    {.word = "deepseek",
     .efforts = Efforts::low_high,
     .replay_reasoning = true,
     .reasoning_on_every_turn = true},
    {.word = "kimi",
     .efforts = Efforts::low_high,
     .replay_reasoning = true,
     .reasoning_on_every_turn = true},
    {.word = "minimax", .replay_reasoning = true},
    {.word = "mimo", .replay_reasoning = true},
    {.word = "qwen", .cache_marks = true},
}};

// "GLM-5.4, GLM-5.3 and GLM-5.3-Flash use forced thinking and cannot be disabled" (docs.z.ai,
// thinking mode, 2027-01-02), and OpenRouter's list has them as `"mandatory": true`, whoever
// serves them. A later one says so with a 400.
constexpr std::array<std::string_view, 2> kAlwaysThink{"glm-5.3", "glm-5.4"};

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

const Vendor* vendor_of(std::string_view model) {
    const auto name = lower(model);
    const auto* it = std::ranges::find_if(
        kVendors, [&](const Vendor& v) { return name.find(v.word) != std::string::npos; });
    return it != kVendors.end() ? it : nullptr;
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

// A content that must be a string, in the words of pydantic (vLLM, LiteLLM), zod and serde.
bool wants_a_string(std::string_view body) {
    return mentions(body, "valid string") || mentions(body, "expected string") ||
           mentions(body, "expected a string") || mentions(body, "must be a string");
}

// The effort a request body asks for: Chat's `reasoning_effort`, Responses' `reasoning.effort`.
std::string_view sent_effort(const boost::json::value& request) {
    const auto* o = request.if_object();
    if (o == nullptr) {
        return {};
    }
    for (const auto* holder : {"reasoning", "output_config"}) { // the latter is Anthropic's
        if (const auto* in = json::object_at(*o, holder)) {
            return json::string_at(*in, "effort");
        }
    }
    return json::string_at(*o, "reasoning_effort");
}

// Thinking was switched off in the vendor's own way: z.ai's and DeepSeek's object, Alibaba's flag.
bool says_off(const boost::json::value& request) {
    const auto* o = request.if_object();
    const auto* thinking = o != nullptr ? json::object_at(*o, "thinking") : nullptr;
    const auto* flag = o != nullptr ? o->if_contains("enable_thinking") : nullptr;
    return (thinking != nullptr && json::string_at(*thinking, "type") == "disabled") ||
           (flag != nullptr && flag->is_bool() && !flag->get_bool());
}

// `word` in quotes: 'max', "max" (also as JSON has it), `max`. "Maximum context length" is not it.
bool quotes(std::string_view body, std::string_view word) {
    for (auto at = body.find(word); at != body.npos; at = body.find(word, at + 1)) {
        const auto after = at + word.size();
        if (at > 0 && std::string_view{"'\"`"}.contains(body[at - 1]) && after < body.size() &&
            std::string_view{"'\"`\\"}.contains(body[after])) {
            return true;
        }
    }
    return false;
}

bool refused_level(std::string_view body, const boost::json::value& request) {
    const auto level = reasoning_from(sent_effort(request));
    return level && *level > Reasoning::high && quotes(body, name_of(*level));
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

bool says_vendor(std::string_view model) {
    return vendor_of(model) != nullptr;
}

bool cached_by_mark(std::string_view model) {
    const auto* vendor = vendor_of(model);
    return vendor != nullptr && vendor->cache_marks;
}

std::chrono::minutes cache_life(std::string_view model, const Usage& last) {
    using std::chrono::minutes;
    if (pays_to_cache(model)) {
        return minutes{30};
    }
    const bool cached = last.cache_read + last.cache_write > 0;
    return cached && last.cache_write <= last.cache_write_hour ? minutes{60} : minutes{5};
}

bool pays_to_cache(std::string_view model) {
    constexpr std::string_view kFamily = "gpt-";
    const auto at = model.find(kFamily);
    if (at == std::string_view::npos) {
        return false;
    }
    auto version = model.substr(at + kFamily.size());
    const auto number = [&version] { // at its start, and past it; none: 0
        int n = 0;
        const auto [end, ec] = std::from_chars(version.data(), version.data() + version.size(), n);
        version.remove_prefix(static_cast<std::size_t>(end - version.data()));
        return ec == std::errc{} ? n : 0;
    };
    const auto generation = number(); // "gpt-oss-120b" has none
    const bool more = version.starts_with('.');
    version.remove_prefix(more ? 1 : 0);
    const auto release = more ? number() : 0;
    return std::pair{generation, release} >= std::pair{5, 6};
}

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
        q.effort_none = true;
        q.developer_role = true;
        q.prompt_cache_key = true;
        q.cache_options = true;
    } else if (host == "api.anthropic.com") {
        q.cache_marks = true;
        q.keep_warm = true;
    } else if (host_is(host, "openrouter.ai")) {
        q.cache_options = true;
        q.thinking = ThinkingFormat::openrouter;
        q.effort_none = true;
        q.replay_reasoning = true;
        q.reasoning_details = true;
        q.cache_marks = true;
        q.require_parameters = true;
        q.billed_cost = true;
    } else if (host_is(host, "z.ai") || host_is(host, "bigmodel.cn")) {
        q.thinking = ThinkingFormat::thinking_object;
        q.efforts = Efforts::low_high;
        q.replay_reasoning = true;
        q.keep_thinking = true;
    } else if (host_is(host, "deepseek.com")) {
        q.thinking = ThinkingFormat::thinking_object;
        q.efforts = Efforts::low_high;
        q.replay_reasoning = true;
        q.reasoning_on_every_turn = true;
    } else if (host_is(host, "moonshot.ai") || host_is(host, "moonshot.cn")) {
        q.efforts = Efforts::low_high;
        q.replay_reasoning = true;
        q.reasoning_on_every_turn = true;
        q.non_null_assistant_content = true;
    } else if (host_is(host, "aliyuncs.com")) { // dashscope(-intl), a workspace's own host
        q.thinking = ThinkingFormat::qwen;
        q.cache_marks = true;
    } else if (host == "localhost" || host == "127.0.0.1" || host == "::1" || host == "[::1]") {
        // vLLM / Ollama / llama.cpp: chat templates often reject a system turn that is not first
        // and differ in how reasoning is switched on.
        q.thinking = ThinkingFormat::none;
        q.mid_convo_system = false;
        q.non_null_assistant_content = true;
    }
    return q;
}

Quirks quirks_for_model(Quirks quirks, std::string_view host, std::string_view model) {
    const auto name = lower(model);
    if (std::ranges::any_of(kAlwaysThink, [&](auto word) { return name.contains(word); })) {
        quirks.thinking_off = false;
        quirks.effort_none = false;
    }
    const bool gateway = quirks_for_host(host) == Quirks{};
    const auto* vendor = gateway ? vendor_of(model) : nullptr;
    if (vendor == nullptr) {
        return quirks;
    }
    // The effort goes as `reasoning_effort`, which every one of them takes: the vendors' own
    // thinking objects are for their own hosts, where nobody in between has to know them.
    quirks.efforts = vendor->efforts;
    quirks.replay_reasoning = quirks.replay_reasoning || vendor->replay_reasoning;
    quirks.reasoning_on_every_turn =
        quirks.reasoning_on_every_turn || vendor->reasoning_on_every_turn;
    quirks.cache_marks = quirks.cache_marks || vendor->cache_marks;
    return quirks;
}

bool refuses_level(std::string_view body, std::string_view sent) {
    boost::system::error_code ec;
    const auto request = boost::json::parse(sent, ec);
    return !ec && refused_level(body, request);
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
        // Behind a gateway the host does not say which vendor answers; its 400 does. Sent back
        // already: then a turn without any is what it misses (another model's, a compacted one).
        quirks.reasoning_on_every_turn = quirks.reasoning_on_every_turn || quirks.replay_reasoning;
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
    // A mark makes a string content an array of parts: a server that takes only strings there says
    // so, and never names the mark ("messages.3.content: Input should be a valid string").
    if (was_sent("cache_control") && mentions(body, "content") && wants_a_string(body)) {
        quirks.cache_marks = false;
        return quirks != before;
    }
    // "Reasoning is mandatory for this endpoint and cannot be disabled." (OpenRouter), "Unsupported
    // value: 'none' is not supported with …" (OpenAI): the model always thinks, the parameter is
    // fine.
    if (quirks.effort_none && !ec && sent_effort(request) == "none" &&
        (mentions(body, "reasoning") || mentions(body, "effort"))) {
        quirks.effort_none = false;
        return true;
    }
    // The same of the vendor's own switch: "thinking.type only supports enabled" (z.ai), "The value
    // of the enable_thinking parameter is restricted to True" (Alibaba).
    if (quirks.thinking_off && !ec && says_off(request) && mentions(body, "thinking") &&
        !refused("reasoning_content")) {
        quirks.thinking_off = false;
        return true;
    }
    // "Unsupported value: 'xhigh' is not supported with …": who answers takes less than the list
    // says of the model.
    if (quirks.over_high && !ec && refused_level(body, request)) {
        quirks.over_high = false;
        return true;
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
    if (refused("prompt_cache_options") || refused("prompt_cache_breakpoint")) {
        quirks.cache_options = false; // the key of its older models is another parameter
    }
    if (refused("prompt_cache_key")) {
        quirks.prompt_cache_key = false;
        quirks.cache_options = false; // which sends one too
    }
    if (refused("reasoning_details")) {
        quirks.reasoning_details = false;
    } else if (refused("reasoning_content")) {
        quirks.replay_reasoning = false;
        quirks.reasoning_on_every_turn = false;
    } else if (refused("clear_thinking")) {
        quirks.keep_thinking = false;
    } else if (!ec && quirks.listed_levels && mentions(body, "medium") &&
               mentions(body, "effort") && sent_effort(request) == "medium") {
        quirks.efforts = Efforts::low_high; // the level is refused, not the parameter
        quirks.listed_levels = false;
    } else if ((quirks.thinking == ThinkingFormat::thinking_object ||
                quirks.thinking == ThinkingFormat::qwen) &&
               refused("reasoning_effort")) {
        quirks.efforts = Efforts::none;
    } else if (((quirks.thinking == ThinkingFormat::openai ||
                 quirks.thinking == ThinkingFormat::openrouter) &&
                mentions(body, "reasoning") &&
                (was_sent("reasoning") || was_sent("reasoning_effort"))) ||
               (quirks.thinking == ThinkingFormat::thinking_object && refused("thinking")) ||
               (quirks.thinking == ThinkingFormat::qwen && refused("enable_thinking"))) {
        // ThinkingFormat::openai is reasoning_effort in Chat and a reasoning object in Responses:
        // a refusal naming either turns it off.
        quirks.thinking = ThinkingFormat::none;
    }
    if (refused("cache_control")) {
        quirks.cache_marks = false;
    }
    // require_parameters is never learned away: it is what keeps OpenRouter from routing to a
    // backend that silently drops a parameter (contracts § 2). A refusal surfaces as the 400.
    return quirks != before;
}

namespace {

// `field`'s value as the enumerator of that place in `words`; absent keeps `out`. False: a word
// this build does not know.
template <class Enum, std::size_t N>
bool read_word(const boost::json::object& o,
               std::string_view field,
               const std::array<std::string_view, N>& words,
               Enum& out) {
    const auto word = json::string_at(o, field);
    if (word.empty()) {
        return true;
    }
    const auto it = std::ranges::find(words, word);
    if (it == words.end()) {
        return false;
    }
    out = static_cast<Enum>(it - words.begin());
    return true;
}

} // namespace

boost::json::value to_json(const Quirks& quirks) {
    boost::json::object o{};
    o["max_tokens_field"] = kMaxTokens.at(std::to_underlying(quirks.max_tokens_field));
    o["thinking"] = kThinking.at(std::to_underlying(quirks.thinking));
    o["efforts"] = kEfforts.at(std::to_underlying(quirks.efforts));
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
    if (!read_word(*o, "max_tokens_field", kMaxTokens, q.max_tokens_field) ||
        !read_word(*o, "thinking", kThinking, q.thinking) ||
        !read_word(*o, "efforts", kEfforts, q.efforts)) {
        return std::nullopt;
    }
    for (const auto& f : kBoolFields) {
        if (const auto* v = o->if_contains(f.name); v != nullptr && v->is_bool()) {
            q.*(f.member) = v->get_bool();
        }
    }
    return q;
}

} // namespace lol::provider
