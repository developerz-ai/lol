#pragma once

// Helpers shared by the three dialect .cpp files. Internal to src/lol/provider.

#include "lol/config/host_order.hpp"
#include "lol/provider/dialect.hpp"
#include "lol/provider/json_util.hpp"
#include "lol/provider/json_writer.hpp"
#include "lol/provider/session_key.hpp"
#include "lol/simd/utf8.hpp"

#include <boost/json/monotonic_resource.hpp>
#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace lol::provider::detail {

[[nodiscard]] std::unique_ptr<Decoder> make_anthropic_decoder();
[[nodiscard]] std::unique_ptr<Decoder> make_openai_chat_decoder();
[[nodiscard]] std::unique_ptr<Decoder> make_openai_responses_decoder();

// Each SSE payload is parsed into a stack arena: a typical delta never touches the heap, and
// everything it allocated is gone when the event has been handled. So is a signature that is JSON.
class EventJson {
public:
    // The buffer is not cleared: that would cost more than most payloads do to parse. Half a
    // character at either end of a string is no error: join_halves() has to see it.
    explicit EventJson(std::string_view data);

    EventJson(const EventJson&) = delete;
    EventJson& operator=(const EventJson&) = delete;
    EventJson(EventJson&&) = delete;
    EventJson& operator=(EventJson&&) = delete;
    ~EventJson() = default;

    [[nodiscard]] bool valid() const { return ok_; }

    // The payload's top-level object, or nullptr when it is not valid JSON or not an object.
    [[nodiscard]] const boost::json::object* object() const {
        return ok_ ? value_.if_object() : nullptr;
    }

    [[nodiscard]] const boost::json::array* array() const {
        return ok_ ? value_.if_array() : nullptr;
    }

private:
    static constexpr std::size_t kArenaBytes = 8192;
    std::array<unsigned char, kArenaBytes> buffer_;
    boost::json::monotonic_resource arena_{buffer_.data(), buffer_.size()};
    // Same resource as the parse, so assigning the parsed value moves it instead of copying.
    boost::json::value value_ = boost::json::value(boost::json::storage_ptr(&arena_));
    bool ok_ = false;
};

// What a text, a thought or a call's arguments keep from one piece to the next: the first half of a
// character, where the last piece ended in one. `text`: of which one it was.
struct Cut {
    unsigned half = 0;
    std::uint64_t text = 0;
};

// Puts a character back together that a server cut in two: JavaScript counts an emoji as two
// halves, and a server written in it that cuts a text by length sends one as `\ud83d` at the end of
// an event and the other, `\ude00`, at the start of the next. Neither is JSON that a parser takes,
// and the reply was lost over it. A first half that no second follows in the same text is dropped,
// a second one alone is U+FFFD. What comes back is `piece`, or in `spare`.
[[nodiscard]] std::string_view
join_halves(Cut& cut, std::string_view piece, std::string& spare, std::uint64_t text = 0);

// Token counts are untrusted: a negative one counts as zero, so no sum or difference of them can
// overflow or go below it.
[[nodiscard]] inline std::int64_t count_at(const boost::json::object& o, std::string_view key) {
    return std::max<std::int64_t>(0, json::int_at(o, key).value_or(0));
}

inline void malformed(std::string_view data, EventSink& out) {
    out.on_event(ProviderError{0, data});
}

// A payload that is no JSON object: a broken stream, or a server's `event: error` in plain text.
inline void no_object(std::string_view event, std::string_view data, EventSink& out) {
    if (event == "error") {
        out.on_event(ProviderError{500, data});
    } else {
        malformed(data, out);
    }
}

[[nodiscard]] inline std::string_view effort(Reasoning reasoning) {
    return reasoning == Reasoning::off ? std::string_view{} : name_of(reasoning);
}

// The same in the words the model takes (Quirks); empty: nothing is said. "Off" is said to a model
// that can think, as its own default is to think, often at its dearest: `none` where the server
// takes that, else the least there is. A level that the model list names goes out as it is.
[[nodiscard]] inline std::string_view effort(const Request& request, const Quirks& quirks) {
    if (quirks.efforts == Efforts::none) {
        return "";
    }
    // Its vendor's host has a switch for off: without it the model thinks, whatever its list says.
    const bool must_think =
        !quirks.thinking_off && (quirks.thinking == ThinkingFormat::thinking_object ||
                                 quirks.thinking == ThinkingFormat::qwen);
    if (request.reasoning == Reasoning::off && (request.reasons || must_think)) {
        return quirks.effort_none ? "none" : "low";
    }
    const bool listed =
        quirks.listed_levels && std::ranges::contains(request.efforts, Reasoning::medium);
    if (quirks.efforts == Efforts::low_high && request.reasoning == Reasoning::medium && !listed) {
        return "high";
    }
    return effort(quirks.over_high ? request.reasoning
                                   : std::min(request.reasoning, Reasoning::high));
}

// A thinking part's signature is whatever its producer needs back unchanged: an Anthropic
// signature, OpenRouter's `reasoning_details` (a JSON array) or an OpenAI reasoning item (a JSON
// object). Empty: plain text, signed by nobody.
enum class Signature : std::uint8_t { none, anthropic, details, item };

[[nodiscard]] inline Signature signature_of(const Thinking& thinking) {
    if (thinking.signature.empty()) {
        return Signature::none;
    }
    switch (thinking.signature.front()) {
    case '[':
        return Signature::details;
    case '{':
        return Signature::item;
    default:
        return Signature::anthropic;
    }
}

// `image` as a data URL, the value of `key`.
inline json::Writer& write_image(json::Writer& out, std::string_view key, const Image& image) {
    return out.key(key)
        .begin_string()
        .add("data:")
        .add(image.media_type)
        .add(";base64,")
        .add(image.base64)
        .end_string();
}

// An id for a tool call the server sent without one, or with that of another call of the reply:
// unique in the process, so two such calls in one history (another turn's, another index's) are
// never taken for each other.
[[nodiscard]] inline std::string synthetic_call_id() {
    static std::atomic<std::uint64_t> next{0};
    return "call_lol_" + std::to_string(next.fetch_add(1, std::memory_order_relaxed));
}

// What OpenAI and Anthropic take in the name of a call, and Anthropic in its id.
[[nodiscard]] inline bool is_plain(std::string_view name) {
    return !name.empty() && std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '-';
    });
}

// `name` with every other character as `_`: the same each time, as the prompt cache wants it.
[[nodiscard]] inline std::string made_plain(std::string_view name) {
    std::string out{name};
    std::ranges::replace_if(out, [](char c) { return !is_plain({&c, 1}); }, '_');
    return out;
}

// The name of a call as a history may hold it. A model makes some up, and a call stays in the
// history whether it ran or not: sent back as it was, one such name ("Invalid
// 'messages[2].tool_calls[0].function.name': string does not match pattern") has every later
// request refused. GPT's are the ones it was trained on: `multi_tool_use.parallel`, which is lol's
// `batch` down to its arguments, and `functions.read`. `spare` holds a name that had to change.
[[nodiscard]] inline std::string_view tool_name(std::string_view name, std::string& spare) {
    constexpr std::size_t kMost = 64;
    if (name.size() <= kMost && is_plain(name)) {
        return name;
    }
    if (name == "multi_tool_use.parallel") {
        return "batch";
    }
    constexpr std::string_view kNamespace = "functions.";
    if (name.starts_with(kNamespace)) {
        name.remove_prefix(kNamespace.size());
    }
    spare = name.empty() ? "unnamed" : made_plain(name.substr(0, kMost));
    return spare;
}

// A call's arguments as the string OpenAI's formats have for them: always the JSON of an object.
// What a model sent that is none goes inside one, under the key Anthropic's docs give it
// (fine-grained tool streaming, 2026-12-31). As it was, llama.cpp and older vLLM, which read the
// string, refuse the conversation for ever.
inline json::Writer& write_arguments(json::Writer& out, const ToolCall& call) {
    out.key("arguments");
    if (call.raw_args.empty()) {
        return out.string_of(call.args);
    }
    return out.string_of({{"INVALID_JSON", call.raw_args}});
}

// How long a model call waits for its first byte (contracts § 2; 16 § Sockets): a local model
// loading, a long think, a gateway that tries each account for 5 minutes before the next. Asking
// again sooner starts it all over, and a gateway counts a client cancel, not a slow account.
// Between bytes the 120 s idle limit stays.
inline constexpr std::chrono::milliseconds kFirstByte{std::chrono::minutes{10}};

// A Claude model, by its id ("claude-opus-5-5", "anthropic/claude-sonnet-4.6").
[[nodiscard]] inline bool is_claude(std::string_view model) {
    return model.find("claude") != std::string_view::npos;
}

// The model a request goes to, by the name that says what it is (Endpoint::stands_for).
[[nodiscard]] inline std::string_view true_name(const Endpoint& endpoint, const Request& request) {
    return endpoint.stands_for.empty() ? std::string_view{request.model} : endpoint.stands_for;
}

// The conversation's key at this endpoint's host (session_key.hpp); empty without a session.
[[nodiscard]] inline std::string session_of(const Endpoint& endpoint, const Request& request) {
    return session_key(request.session_secret, host_of(endpoint.base_url), request.agent);
}

// OpenAI's own words on caching, in both of its formats. The key names who may read what was
// written: an old model wants one per conversation, to find it again; a pays_to_cache() one finds
// it by itself, so all agents of a session share theirs and a worker reads the prompt and the tools
// the worker before it wrote (mark_shared). A one-shot request says that nothing is to be written.
inline void add_cache_words(json::Writer& body,
                            const Endpoint& endpoint,
                            const Request& request,
                            std::string_view session) {
    const auto& q = endpoint.quirks;
    if (q.cache_options && pays_to_cache(true_name(endpoint, request))) {
        if (!request.cache) {
            // and nothing is marked
            body.key("prompt_cache_options").begin_object().member("mode", "explicit").end_object();
        } else if (!session.empty()) {
            body.member("prompt_cache_key",
                        session_group(request.session_secret, host_of(endpoint.base_url)));
        }
    } else if (q.prompt_cache_key && !session.empty()) {
        body.member("prompt_cache_key", session);
    }
}

// Whether the text that ends what agents of one role share is marked: the prompt, with the tools
// before it. By itself a pays_to_cache() model writes and looks only where messages end, and the
// first of those is past each agent's own words, so every worker would write the shared part anew,
// for twelve times the price of reading it. The mark costs nothing: a token is billed once however
// many marks stand behind it (developers.openai.com/api/docs/guides/prompt-caching, 2026-12-25).
[[nodiscard]] inline bool marks_shared(const Endpoint& endpoint, const Request& request) {
    return request.cache && endpoint.quirks.cache_options &&
           pays_to_cache(true_name(endpoint, request));
}

// That mark, in the block of the text.
inline void mark_shared(json::Writer& block) {
    block.key("prompt_cache_breakpoint").begin_object().member("mode", "explicit").end_object();
}

// `session`: session_of(), sent as `x-session-id` when not empty (a host that does not know the
// header ignores it; a gateway keeps the conversation on one account by it).
[[nodiscard]] inline net::Request json_post(std::string url,
                                            json::Writer body,
                                            std::vector<net::Header> headers,
                                            std::string_view session) {
    headers.push_back({"content-type", "application/json"});
    headers.push_back({"accept", "text/event-stream"});
    if (!session.empty()) {
        headers.push_back({"x-session-id", std::string{session}});
    }
    // replay_unanswered: a stale pooled connection that drops the call before any byte is
    // retried once on a fresh one (the server never answered; a long tool phase idles the pool).
    // valid_utf8: a byte that is no character (a Latin-1 file read, a cut line, a CLAUDE.md) would
    // make the body invalid JSON a strict API refuses; the writer copies such bytes as they are
    // and everything JSON itself writes is ASCII, so the repair touches only text.
    return net::Request{.method = net::Method::post,
                        .url = std::move(url),
                        .headers = std::move(headers),
                        .body = simd::valid_utf8(std::move(body).take()),
                        .first_byte_timeout = kFirstByte,
                        .replay_unanswered = true};
}

[[nodiscard]] inline bool has_tool_history(const Request& request) {
    for (const auto& m : request.messages) {
        for (const auto& p : m.parts) {
            if (std::holds_alternative<ToolCall>(p) || std::holds_alternative<ToolResult>(p)) {
                return true;
            }
        }
    }
    return false;
}

// OpenRouter's `provider` object, in any format: the routing passed through, and
// require_parameters so it routes only to upstreams that honour tools and every parameter sent
// (contracts § 2). A model asked for as `…:nitro` says its own order: no `sort` beside it.
// Request::deny_data_collection is for the one gateway that takes it.
inline void add_routing(json::Writer& body, const Endpoint& endpoint, const Request& request) {
    boost::json::object routing = endpoint.openrouter_routing;
    if (config::has_own_order(request.model)) {
        routing.erase("sort");
    }
    if (endpoint.quirks.require_parameters) {
        routing["require_parameters"] = true;
    }
    if (request.deny_data_collection && config::at_openrouter(endpoint.base_url)) {
        routing["data_collection"] = "deny";
    }
    if (!routing.empty()) {
        body.member("provider", routing);
    }
}

// Maps the error type or code a stream reports mid-body onto the status the router decides by.
// Only a server that is busy or broken stays 5xx (retried, then failed over); a type nobody
// listed is the request's fault, a 400 returned at once with the provider's own message.
[[nodiscard]] inline int status_for_error_type(std::string_view type) {
    struct Kind {
        std::string_view word;
        int status;
    };

    // First match wins: "insufficient_quota" is about money, not a rate limit.
    static constexpr std::array<Kind, 19> kKinds{{
        {.word = "overloaded", .status = 529},
        {.word = "billing", .status = 402},
        {.word = "credit", .status = 402},
        {.word = "payment", .status = 402},
        {.word = "insufficient_quota", .status = 402},
        {.word = "rate_limit", .status = 429},
        {.word = "too_large", .status = 413},
        {.word = "context_length", .status = 413},
        {.word = "not_found", .status = 404},
        {.word = "authentication", .status = 401},
        {.word = "invalid_api_key", .status = 401},
        {.word = "permission", .status = 403},
        {.word = "timeout", .status = 504},
        {.word = "unavailable", .status = 503},
        {.word = "api_error", .status = 500},
        {.word = "server", .status = 500},
        {.word = "internal", .status = 500},
        {.word = "unmapped", .status = 500},   // OpenRouter: an upstream error it has no word for
        {.word = "generation", .status = 500}, // Hugging Face's TGI: it failed at its work
    }};
    for (const auto& kind : kKinds) {
        if (type.find(kind.word) != std::string_view::npos) {
            return kind.status;
        }
    }
    return 400;
}

// The status an error object stands for, in a stream or in a 200 that is none: an HTTP status as
// its code (OpenRouter's Chat; in a string: LiteLLM), else OpenRouter's `error_type`, else the code
// word, which is the more precise ("context_length_exceeded" beside "invalid_request_error"), else
// the type. `error_type` is there because the other two lie: in the Responses format a refused key
// and an empty balance are both `server_error`, which would be waited out like an outage. That
// format says it beside the error (`beside`), the others in it.
[[nodiscard]] inline int status_of_error(const boost::json::object& error,
                                         const boost::json::object* beside = nullptr) {
    const auto code = json::number_at(error, "code");
    if (code && *code >= 400 && *code < 600) {
        return static_cast<int>(*code);
    }
    for (const auto* o : {beside, &error, json::object_at(error, "metadata")}) {
        const auto said = o != nullptr ? json::string_at(*o, "error_type") : std::string_view{};
        if (!said.empty()) {
            return status_for_error_type(said);
        }
    }
    const auto status = status_for_error_type(json::string_at(error, "code"));
    return status != 400 ? status : status_for_error_type(json::string_at(error, "type"));
}

// The same inside a stream, where words alone, with no code or type beside them, are a 500: the
// server had begun to answer, and a request that never works is found out (contracts § 2).
[[nodiscard]] inline int status_in_stream(const boost::json::object& error,
                                          const boost::json::object* beside = nullptr) {
    const auto* code = error.if_contains("code");
    const auto type = json::string_at(error, "type");
    bool alone = (code == nullptr || code->is_null()) && (type.empty() || type == "error");
    for (const auto* o : {beside, &error, json::object_at(error, "metadata")}) {
        alone = alone && (o == nullptr || json::string_at(*o, "error_type").empty());
    }
    return alone ? 500 : status_of_error(error, beside);
}

// The status of the error that an event of a stream is, in every shape a server has for one;
// nullopt: it is none. `{"error": {…}}`, `{"error": "text"}` (LM Studio, TGI), the error itself
// (`"object": "error"`: SGLang, Mistral; `"type": "error"`: OpenAI's Responses), or whatever comes
// as `event: error`. One dropped here left "stream ended before the model stopped", asked again and
// again, where the server had said why. A `"error": null` in each chunk says there is none.
[[nodiscard]] inline std::optional<int> status_of_event(std::string_view event,
                                                        const boost::json::object& o) {
    if (const auto* error = json::object_at(o, "error")) {
        return status_in_stream(*error, &o);
    }
    if (json::string_at(o, "error").empty() && event != "error" &&
        json::string_at(o, "type") != "error" && json::string_at(o, "object") != "error") {
        return std::nullopt;
    }
    return status_in_stream(o);
}

// What the server says it charged for the call, in USD: OpenRouter's `usage.cost`, the same field
// in every format (openrouter.ai/docs, Usage Accounting; a credit is a dollar). With the user's own
// upstream key it is OpenRouter's fee alone, and what the upstream took stands beside it. A zero
// total is valid, but a separate upstream charge must be finite and positive.
[[nodiscard]] inline std::optional<double> billed_usd(const boost::json::object& usage) {
    const auto cost = json::number_at(usage, "cost");
    if (!cost || !std::isfinite(*cost) || *cost < 0) {
        return std::nullopt;
    }
    const auto* details = json::object_at(usage, "cost_details");
    // Missing and zero upstream charges both leave a BYOK total unknown. Keep this local a
    // scalar to avoid GCC 14's maybe-uninitialized warning in optimized TSan builds.
    const double upstream = details != nullptr
                                ? json::number_at(*details, "upstream_inference_cost").value_or(0.0)
                                : 0.0;
    const auto* flag = usage.if_contains("is_byok");
    // Without the flag an upstream part above the whole can only stand beside it.
    const bool own_key = flag != nullptr && flag->is_bool() ? flag->get_bool() : upstream > *cost;
    if (own_key && (!std::isfinite(upstream) || upstream <= 0)) {
        return std::nullopt;
    }
    return own_key ? *cost + upstream : *cost;
}

// MiniMax says what went wrong beside the reply, with HTTP 200: `base_resp: {status_code}`, 0 when
// all is well. nullopt: no error said that way.
[[nodiscard]] inline std::optional<int> base_resp_status(const boost::json::object& body) {
    struct Kind {
        std::int64_t code;
        int status;
    };

    static constexpr std::array<Kind, 24> kKinds{{
        {.code = 1002, .status = 429}, // rate limit; the next eight are limits too
        {.code = 1039, .status = 429},
        {.code = 1041, .status = 429},
        {.code = 1045, .status = 429},
        {.code = 2045, .status = 429},
        {.code = 2046, .status = 429},
        {.code = 2047, .status = 429},
        {.code = 2056, .status = 429}, // the plan's five hours are spent
        {.code = 2062, .status = 429},
        {.code = 1004, .status = 401}, // the key
        {.code = 2049, .status = 401},
        {.code = 2057, .status = 401}, // a key of another product
        {.code = 1008, .status = 402}, // balance, credit
        {.code = 2053, .status = 402},
        {.code = 2067, .status = 402},
        {.code = 1026, .status = 400}, // refused content: what went in, what came out
        {.code = 1027, .status = 400},
        {.code = 1042, .status = 400}, // a bad parameter: these three
        {.code = 2013, .status = 400},
        {.code = 2014, .status = 400},
        {.code = 2022, .status = 404}, // no such model, not in the plan, or gone
        {.code = 2061, .status = 404},
        {.code = 2068, .status = 404},
        {.code = 2069, .status = 404},
    }};
    const auto* said = json::object_at(body, "base_resp");
    const auto code = said != nullptr ? json::int_at(*said, "status_code").value_or(0) : 0;
    if (code == 0) {
        return std::nullopt;
    }
    const auto* kind = std::ranges::find(kKinds, code, &Kind::code);
    return kind != kKinds.end() ? kind->status : 500; // "please retry your requests later"
}

} // namespace lol::provider::detail
