// OpenAI Chat Completions: POST {base}/chat/completions (base includes /v1), Bearer auth.
// The baseline every OpenAI-compatible endpoint speaks; quirks (quirks.hpp) cover the
// differences. Caching is automatic upstream; Claude models behind OpenRouter get Anthropic-style
// cache_control blocks.

#include "lol/provider/dialect.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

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
        const auto session = detail::session_of(endpoint_, request_);
        if (q_.prompt_cache_key && !session.empty()) {
            body["prompt_cache_key"] = session;
        }
        detail::add_routing(body, endpoint_);
        detail::add_data_policy(body, endpoint_, request_);
        return detail::json_post(api_url(endpoint_.base_url, "/chat/completions"),
                                 body,
                                 auth_headers(Dialect::openai_chat, endpoint_.key),
                                 session);
    }

private:
    boost::json::array messages() {
        const bool cache =
            request_.cache && q_.claude_cache_control && detail::is_claude(request_.model);
        boost::json::array out{};
        if (!request_.system.empty() || !request_.system_tail.empty()) {
            const auto role = q_.developer_role ? "developer" : "system";
            boost::json::object sys{{"role", role}, {"content", detail::whole_system(request_)}};
            if (cache && !request_.system.empty()) {
                // The mark ends the stable part; the volatile tail follows it unmarked.
                sys["content"] = request_.system;
                mark_cached(sys);
                if (!request_.system_tail.empty()) {
                    sys["content"].as_array().push_back(
                        {{"type", "text"}, {"text", request_.system_tail}});
                }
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
            // The newest turn that carries content: in a tool loop that is a tool result, so the
            // mark moves with every step instead of staying on the first user message.
            const auto last =
                std::ranges::find_if(out | std::views::reverse, [](const boost::json::value& v) {
                    const auto& m = v.as_object();
                    const auto role = json::string_at(m, "role");
                    const auto* content = m.if_contains("content");
                    return (role == "user" || role == "tool") && content != nullptr &&
                           ((content->is_string() && !content->as_string().empty()) ||
                            (content->is_array() && !content->as_array().empty()));
                });
            if (last != out.rend()) {
                mark_cached(last->as_object());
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
            done_ = true;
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

    [[nodiscard]] bool done() const override { return done_; }

private:
    struct Call;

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
            } else if (const auto* parts = json::array_at(*delta, "content")) {
                // Typed parts (Mistral and others): [{"type": "text", "text": "…"}].
                for (const auto& p : *parts) {
                    const auto* part = p.if_object();
                    if (part != nullptr && json::string_at(*part, "type") == "text") {
                        if (const auto piece = json::string_at(*part, "text"); !piece.empty()) {
                            out.on_event(TextDelta{piece});
                        }
                    }
                }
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
        const auto said_id = json::string_at(call, "id");
        const auto said_name = fn != nullptr ? json::string_at(*fn, "name") : std::string_view{};
        const auto piece = fn != nullptr ? arguments_of(*fn) : std::string{};
        // The latest call at this index. Some servers number every call 0: a new id there is a
        // new call, not more of the old one.
        auto it = std::ranges::find(calls_ | std::views::reverse, index, &Call::index).base();
        Call* current = it == calls_.begin() ? nullptr : &*std::prev(it);
        if (current == nullptr) {
            current = &start_call(index, said_id, said_name, out);
        } else if (!said_id.empty() && current->id != said_id) {
            if (current->named) {
                current = &start_call(index, said_id, said_name, out);
            } else if (!said_name.empty() && whole_json(current->args)) {
                // After an id-less call whose arguments are whole, a new id with a name is the
                // next call or the old one's late id said with its name again. Arguments decide:
                // with them it is the next call; without, it waits for the next fragment, and
                // only arguments make it a call (more for the old one would break its JSON).
                if (piece.empty()) {
                    current->next_id = said_id;
                    current->next_name = said_name;
                    return;
                }
                current = &start_call(index, said_id, said_name, out);
            }
            // Else the old call's late id: its arguments go on.
        } else if (!current->next_id.empty() && !piece.empty()) {
            const auto id = std::exchange(current->next_id, {});
            const auto name = std::exchange(current->next_name, {});
            current = &start_call(index, id, name, out);
        }
        if (!piece.empty()) {
            if (!current->named) {
                current->args += piece;
            }
            out.on_event(ToolCallArgsDelta{current->id, piece});
        }
    }

    // A call's arguments in a delta: a string of JSON, as the API says; some servers send the
    // object itself.
    static std::string arguments_of(const boost::json::object& fn) {
        const auto* args = fn.if_contains("arguments");
        if (args == nullptr) {
            return {};
        }
        if (const auto* text = args->if_string()) {
            return std::string{*text};
        }
        return args->is_object() ? boost::json::serialize(*args) : std::string{};
    }

    Call& start_call(std::int64_t index,
                     std::string_view said_id,
                     std::string_view name,
                     EventSink& out) {
        const bool named = !said_id.empty();
        calls_.push_back({.index = index,
                          .id = named ? std::string{said_id} : detail::synthetic_call_id(),
                          .closed = false,
                          .named = named,
                          .args = {},
                          .next_id = {},
                          .next_name = {}});
        out.on_event(ToolCallStart{calls_.back().id, name});
        return calls_.back();
    }

    static bool whole_json(std::string_view text) {
        if (text.empty()) {
            return false;
        }
        boost::system::error_code ec;
        (void)boost::json::parse(text, ec);
        return !ec;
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
        bool named{};       // the id is the server's, not made up here
        std::string args{}; // an id-less call's arguments so far: is a new id its, or the next?
        // A new id and name said without arguments after this id-less call's whole arguments:
        // the next call's, once its arguments come; else this call's late id.
        std::string next_id{};
        std::string next_name{};
    };

    bool refused_ = false;
    bool done_ = false;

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
