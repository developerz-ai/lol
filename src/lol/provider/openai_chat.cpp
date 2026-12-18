// OpenAI Chat Completions: POST {base}/chat/completions (base includes /v1), Bearer auth.
// The baseline every OpenAI-compatible endpoint speaks; quirks (quirks.hpp) cover the
// differences. Caching is automatic upstream; Claude models behind OpenRouter get Anthropic-style
// cache_control blocks.

#include "lol/provider/dialect.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/json_util.hpp"

#include <algorithm>
#include <iterator>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

bool is_claude(std::string_view model) {
    return model.find("claude") != std::string_view::npos;
}

// Content of a user-side turn: a plain string when it is only text, else typed parts.
boost::json::value user_content(const Message& m) {
    const bool has_image = std::ranges::any_of(
        m.parts, [](const Part& p) { return std::holds_alternative<Image>(p); });
    if (!has_image) {
        return boost::json::string{text_of(m)};
    }
    boost::json::array parts{};
    for (const auto& part : m.parts) {
        if (const auto* t = std::get_if<Text>(&part); t != nullptr && !t->text.empty()) {
            parts.push_back({{"type", "text"}, {"text", t->text}});
        } else if (const auto* img = std::get_if<Image>(&part)) {
            parts.push_back(
                {{"type", "image_url"}, {"image_url", {{"url", detail::data_url(*img)}}}});
        }
    }
    return parts;
}

// Turns `content` into typed parts with cache_control on the last one.
void mark_cached(boost::json::object& message) {
    auto& content = message["content"];
    if (content.is_string()) {
        content = boost::json::array{{{"type", "text"}, {"text", content.as_string()}}};
    }
    if (auto* parts = content.if_array(); parts != nullptr && !parts->empty()) {
        parts->back().as_object()["cache_control"] = {{"type", "ephemeral"}};
    }
}

class ChatEncoder {
public:
    ChatEncoder(const Endpoint& endpoint, const Request& request)
        : endpoint_(endpoint), request_(request), q_(endpoint.quirks) {}

    net::Request encode() {
        boost::json::object body{{"model", request_.model}, {"stream", true}};
        body[q_.max_tokens_field == MaxTokensField::max_tokens ? "max_tokens"
                                                               : "max_completion_tokens"] =
            request_.max_tokens;
        if (q_.usage_in_streaming) {
            body["stream_options"] = {{"include_usage", true}};
        }
        body["messages"] = messages();
        add_tools(body);
        add_reasoning(body);
        if (q_.prompt_cache_key && !request_.cache_key.empty()) {
            body["prompt_cache_key"] = request_.cache_key;
        }
        detail::add_routing(body, endpoint_);
        detail::add_data_policy(body, endpoint_, request_);
        return detail::json_post(api_url(endpoint_.base_url, "/chat/completions"),
                                 body,
                                 auth_headers(Dialect::openai_chat, endpoint_.key));
    }

private:
    boost::json::array messages() {
        const bool cache = q_.claude_cache_control && is_claude(request_.model);
        boost::json::array out{};
        if (!request_.system.empty()) {
            boost::json::object sys{{"role", q_.developer_role ? "developer" : "system"},
                                    {"content", request_.system}};
            if (cache) {
                mark_cached(sys);
            }
            out.push_back(std::move(sys));
        }
        std::string_view previous{};
        for (const auto& m : request_.messages) {
            if (m.role != Role::tool && flush_images(out)) {
                previous = "user";
            }
            if (m.role == Role::user && previous == "tool" && q_.assistant_after_tool_result) {
                out.push_back({{"role", "assistant"}, {"content", "Tool results received."}});
            }
            previous = append(out, m);
        }
        flush_images(out);
        if (cache) {
            const auto last_user =
                std::ranges::find_if(out | std::views::reverse, [](const boost::json::value& v) {
                    return json::string_at(v.as_object(), "role") == "user";
                });
            if (last_user != out.rend()) {
                mark_cached(last_user->as_object());
            }
        }
        return out;
    }

    // Returns the wire role of the last message appended.
    std::string_view append(boost::json::array& out, const Message& m) {
        switch (m.role) {
        case Role::system:
            out.push_back(
                {{"role", q_.mid_convo_system ? "system" : "user"}, {"content", text_of(m)}});
            return q_.mid_convo_system ? "system" : "user";
        case Role::user:
            out.push_back({{"role", "user"}, {"content", user_content(m)}});
            return "user";
        case Role::assistant:
            append_assistant(out, m);
            return "assistant";
        case Role::tool:
            return append_tool_results(out, m);
        }
        return "";
    }

    void append_assistant(boost::json::array& out, const Message& m) {
        boost::json::object msg{{"role", "assistant"}};
        boost::json::array calls{};
        std::string reasoning{};
        for (const auto& part : m.parts) {
            if (const auto* call = std::get_if<ToolCall>(&part)) {
                calls.push_back(
                    {{"id", call->id},
                     {"type", "function"},
                     {"function",
                      {{"name", call->name}, {"arguments", detail::args_text(*call)}}}});
                names_.push_back({call->id, call->name});
            } else if (const auto* th = std::get_if<Thinking>(&part);
                       th != nullptr && !th->redacted) {
                reasoning += th->text;
            }
        }
        const auto text = text_of(m);
        if (!text.empty()) {
            msg["content"] = text;
        } else if (q_.non_null_assistant_content || calls.empty()) {
            msg["content"] = "";
        } else {
            msg["content"] = nullptr;
        }
        if (!calls.empty()) {
            msg["tool_calls"] = std::move(calls);
        }
        if (q_.replay_reasoning && replays_thinking(m, endpoint_) && !reasoning.empty()) {
            msg["reasoning_content"] = reasoning;
        }
        out.push_back(std::move(msg));
    }

    // Chat has no image in a tool message: images tools returned follow as one user turn, after
    // the whole run of tool replies (a user turn between two replies breaks the call/reply
    // pairing).
    std::string_view append_tool_results(boost::json::array& out, const Message& m) {
        for (const auto& part : m.parts) {
            if (const auto* r = std::get_if<ToolResult>(&part)) {
                boost::json::object msg{
                    {"role", "tool"}, {"tool_call_id", r->call_id}, {"content", r->content}};
                if (q_.tool_result_name) {
                    msg["name"] = name_of(r->call_id);
                }
                out.push_back(std::move(msg));
            } else if (const auto* img = std::get_if<Image>(&part)) {
                pending_images_.push_back(
                    {{"type", "image_url"}, {"image_url", {{"url", detail::data_url(*img)}}}});
            }
        }
        return "tool";
    }

    // Emits the buffered tool images as one user turn; true when there were any.
    bool flush_images(boost::json::array& out) {
        if (pending_images_.empty()) {
            return false;
        }
        out.push_back({{"role", "user"}, {"content", std::exchange(pending_images_, {})}});
        return true;
    }

    std::string_view name_of(std::string_view call_id) const {
        const auto it =
            std::ranges::find(names_, call_id, &std::pair<std::string, std::string>::first);
        return it != names_.end() ? std::string_view{it->second} : std::string_view{};
    }

    void add_tools(boost::json::object& body) const {
        if (request_.tools.empty()) {
            if (q_.tools_with_tool_history && detail::has_tool_history(request_)) {
                body["tools"] = boost::json::array{};
            }
            return;
        }
        boost::json::array tools{};
        for (const auto& t : request_.tools) {
            tools.push_back(
                {{"type", "function"},
                 {"function",
                  {{"name", t.name}, {"description", t.description}, {"parameters", t.schema}}}});
        }
        body["tools"] = std::move(tools);
    }

    void add_reasoning(boost::json::object& body) const {
        const auto level = detail::effort(request_.reasoning);
        switch (q_.thinking) {
        case ThinkingFormat::openai:
            if (!level.empty()) {
                body["reasoning_effort"] = level;
            }
            break;
        case ThinkingFormat::openrouter:
            if (!level.empty()) {
                body["reasoning"] = {{"effort", level}};
            }
            break;
        case ThinkingFormat::thinking_object:
            // These models think by default: say so either way, so "off" really saves tokens.
            body["thinking"] = {{"type", level.empty() ? "disabled" : "enabled"}};
            break;
        case ThinkingFormat::qwen:
            if (!level.empty()) {
                body["enable_thinking"] = true;
            }
            break;
        case ThinkingFormat::none:
            break;
        }
    }

    const Endpoint& endpoint_;
    const Request& request_;
    const Quirks& q_;
    std::vector<std::pair<std::string, std::string>> names_{}; // tool-call id → tool name
    boost::json::array pending_images_{};
};

StopReason map_finish(std::string_view reason) {
    if (reason == "tool_calls" || reason == "function_call") {
        return StopReason::tool_use;
    }
    if (reason == "length") {
        return StopReason::max_tokens;
    }
    if (reason == "content_filter") {
        return StopReason::refusal;
    }
    return StopReason::end_turn;
}

// prompt_tokens counts cached input too; split it so Usage::in means uncached input everywhere.
// Token counts are untrusted: negative ones count as zero, and the cached parts are clamped to
// the prompt, so the subtraction can neither overflow nor go below zero.
std::int64_t count_at(const boost::json::object& o, std::string_view key) {
    return std::max<std::int64_t>(0, json::int_at(o, key).value_or(0));
}

Usage usage_of(const boost::json::object& u) {
    const auto prompt = count_at(u, "prompt_tokens");
    std::int64_t cached = count_at(u, "prompt_cache_hit_tokens"); // DeepSeek
    std::int64_t written = 0;
    if (const auto* details = json::object_at(u, "prompt_tokens_details")) {
        cached = std::max(cached, count_at(*details, "cached_tokens"));
        written = count_at(*details, "cache_write_tokens");
    }
    cached = std::min(cached, prompt);
    written = std::min(written, prompt - cached);
    return Usage{.in = prompt - cached - written,
                 .out = count_at(u, "completion_tokens"),
                 .cache_read = cached,
                 .cache_write = written};
}

class ChatDecoder final : public Decoder {
public:
    void on_event(std::string_view /*event*/, std::string_view data, EventSink& out) override {
        if (data == "[DONE]") {
            finish(out);
            return;
        }
        const detail::EventJson parsed(data);
        const auto* o = parsed.object();
        if (o == nullptr) {
            detail::malformed(data, out);
            return;
        }
        if (const auto* error = json::object_at(*o, "error")) {
            // An HTTP status as the code (OpenRouter), else the code word, which is the more
            // precise ("context_length_exceeded" beside "invalid_request_error"), else the type.
            const auto code = json::int_at(*error, "code");
            int status = 0;
            if (code && *code >= 400 && *code < 600) {
                status = static_cast<int>(*code);
            } else {
                status = detail::status_for_error_type(json::string_at(*error, "code"));
                if (status == 400) { // a code nobody listed: the type may say more
                    status = detail::status_for_error_type(json::string_at(*error, "type"));
                }
            }
            out.on_event(ProviderError{status, data});
            return;
        }
        if (const auto* choices = json::array_at(*o, "choices"); choices != nullptr) {
            for (const auto& c : *choices) {
                if (const auto* choice = c.if_object();
                    choice != nullptr && json::int_at(*choice, "index").value_or(0) == 0) {
                    on_choice(*choice, out);
                }
            }
        }
        if (const auto* u = json::object_at(*o, "usage")) {
            out.on_event(UsageEvent{usage_of(*u)});
        }
    }

    // A body that ends without finish_reason gets no Stop: the caller sees a truncated stream.
    void finish(EventSink& out) override { close_calls(out); }

private:
    void on_choice(const boost::json::object& choice, EventSink& out) {
        if (const auto* delta = json::object_at(choice, "delta")) {
            // vLLM / z.ai / DeepSeek / Moonshot say reasoning_content; OpenRouter says reasoning.
            auto thinking = json::string_at(*delta, "reasoning_content");
            if (thinking.empty()) {
                thinking = json::string_at(*delta, "reasoning");
            }
            if (!thinking.empty()) {
                out.on_event(ThinkingDelta{.text = thinking});
            }
            if (const auto text = json::string_at(*delta, "content"); !text.empty()) {
                out.on_event(TextDelta{text});
            }
            if (const auto refusal = json::string_at(*delta, "refusal"); !refusal.empty()) {
                refused_ = true;
                out.on_event(TextDelta{refusal});
            }
            if (const auto* legacy = json::object_at(*delta, "function_call")) {
                // The pre-tools API: one call, no id, the function object directly in the delta.
                on_tool_delta(boost::json::object{{"index", 0}, {"function", *legacy}}, 0, out);
            }
            if (const auto* calls = json::array_at(*delta, "tool_calls")) {
                std::int64_t position = 0;
                for (const auto& c : *calls) {
                    if (const auto* call = c.if_object()) {
                        on_tool_delta(*call, position, out);
                    }
                    ++position;
                }
            }
        }
        if (const auto reason = json::string_at(choice, "finish_reason"); !reason.empty()) {
            // Some endpoints say "stop" after tool calls; then the calls decide. "length" or
            // "content_filter" win over calls: those calls were cut off.
            auto stop = map_finish(reason);
            if (stop == StopReason::end_turn && !calls_.empty()) {
                stop = StopReason::tool_use;
            } else if (stop == StopReason::end_turn && refused_) {
                stop = StopReason::refusal;
            }
            close_calls(out);
            out.on_event(Stop{stop});
        }
    }

    void on_tool_delta(const boost::json::object& call, std::int64_t position, EventSink& out) {
        const auto index = json::int_at(call, "index").value_or(position);
        const auto* fn = json::object_at(call, "function");
        auto it = std::ranges::find(calls_, index, &Call::index);
        if (it == calls_.end()) {
            auto id = std::string{json::string_at(call, "id")};
            if (id.empty()) {
                id = "call_" + std::to_string(index);
            }
            calls_.push_back({index, std::move(id), false});
            it = std::prev(calls_.end());
            out.on_event(ToolCallStart{it->id, fn != nullptr ? json::string_at(*fn, "name") : ""});
        }
        if (fn != nullptr) {
            if (const auto args = json::string_at(*fn, "arguments"); !args.empty()) {
                out.on_event(ToolCallArgsDelta{it->id, args});
            }
        }
    }

    void close_calls(EventSink& out) {
        for (auto& c : calls_) {
            if (!c.closed) {
                c.closed = true;
                out.on_event(ToolCallEnd{c.id});
            }
        }
    }

    struct Call {
        std::int64_t index{};
        std::string id{};
        bool closed{};
    };

    bool refused_ = false;

    std::vector<Call> calls_{};
};

} // namespace

net::Request encode_openai_chat(const Endpoint& endpoint, const Request& request) {
    return ChatEncoder(endpoint, request).encode();
}

std::unique_ptr<Decoder> detail::make_openai_chat_decoder() {
    return std::make_unique<ChatDecoder>();
}

} // namespace lol::provider
