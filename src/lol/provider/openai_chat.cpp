// OpenAI Chat Completions: POST {base}/chat/completions (base includes /v1), Bearer auth.
// The baseline every OpenAI-compatible endpoint speaks; quirks (quirks.hpp) cover the
// differences. Caching is automatic upstream, but for the models cached_by_mark(): those get
// Anthropic-style cache_control blocks where the host passes them on.

#include "lol/provider/dialect.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/json_util.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <string>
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

// A user or tool message with something to mark.
bool takes_mark(const boost::json::value& v) {
    const auto& m = v.as_object();
    const auto role = json::string_at(m, "role");
    const auto* content = m.if_contains("content");
    return (role == "user" || role == "tool") && content != nullptr &&
           ((content->is_string() && !content->as_string().empty()) ||
            (content->is_array() && !content->as_array().empty()));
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
        detail::add_cache_words(body, endpoint_, request_, session);
        detail::add_routing(body, endpoint_, request_.model);
        detail::add_data_policy(body, endpoint_, request_);
        return detail::json_post(api_url(endpoint_.base_url, "/chat/completions"),
                                 body,
                                 auth_headers(Dialect::openai_chat, endpoint_.key),
                                 session);
    }

private:
    boost::json::array messages() {
        const bool cache = request_.cache && q_.cache_marks &&
                           cached_by_mark(detail::true_name(endpoint_, request_));
        boost::json::array out{};
        if (!request_.system.empty() || !request_.system_tail.empty()) {
            const auto role = q_.developer_role ? "developer" : "system";
            boost::json::object sys{{"role", role}, {"content", detail::whole_system(request_)}};
            boost::json::object stable{{"type", "text"}, {"text", request_.system}};
            const auto unmarked = stable.size();
            if (cache) {
                stable["cache_control"] = {{"type", "ephemeral"}};
            }
            detail::mark_shared(stable, endpoint_, request_);
            if (stable.size() > unmarked && !request_.system.empty()) {
                // The mark ends the stable part; the volatile tail follows it unmarked.
                boost::json::array content{std::move(stable)};
                if (!request_.system_tail.empty()) {
                    content.push_back({{"type", "text"}, {"text", request_.system_tail}});
                }
                sys["content"] = std::move(content);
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
            // mark moves with every step instead of staying on the first user message. And where
            // the request before this one had it: a step of many calls would push that entry out
            // of the 20 blocks a vendor looks back from a mark.
            const auto newest = std::ranges::find_if(out | std::views::reverse, takes_mark);
            const auto answer =
                std::ranges::find(newest, out.rend(), "assistant", [](const boost::json::value& v) {
                    return json::string_at(v.as_object(), "role");
                });
            const auto before = std::ranges::find_if(answer, out.rend(), takes_mark);
            for (const auto& at : {newest, before}) {
                if (at != out.rend()) {
                    mark_cached(at->as_object());
                }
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
        const bool replays = q_.replay_reasoning && replays_thinking(m, endpoint_);
        std::string reasoning{};
        boost::json::array details{};
        for (const auto& part : m.parts) {
            if (const auto* call = std::get_if<ToolCall>(&part)) {
                calls.push_back(
                    {{"id", call->id},
                     {"type", "function"},
                     {"function",
                      {{"name", call->name}, {"arguments", detail::args_text(*call)}}}});
                names_.push_back({call->id, call->name});
            } else if (const auto* th = std::get_if<Thinking>(&part); th != nullptr && replays) {
                if (!th->redacted) {
                    reasoning += th->text;
                }
                if (q_.reasoning_details) {
                    append_details(details, *th);
                }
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
        if (!details.empty()) {
            msg["reasoning_details"] = std::move(details); // the text is in it
        } else if (!reasoning.empty() &&
                   !detail::is_claude(detail::true_name(endpoint_, request_))) {
            // Claude reads none of its own thinking without the signature, which is in details.
            msg["reasoning_content"] = reasoning;
        } else if (q_.reasoning_on_every_turn && !thinking_off()) {
            // Another model's turn, or one without any: the vendor refuses a history where the
            // field is missing or empty, and a space is the least it takes.
            msg["reasoning_content"] = " ";
        }
        out.push_back(std::move(msg));
    }

    static void append_details(boost::json::array& details, const Thinking& thinking) {
        if (detail::signature_of(thinking) != detail::Signature::details) {
            return;
        }
        boost::system::error_code ec{};
        const auto kept = boost::json::parse(thinking.signature, ec);
        if (const auto* items = ec ? nullptr : kept.if_array()) {
            details.insert(details.end(), items->begin(), items->end());
        }
    }

    // Only the thinking object says "off" (add_reasoning); elsewhere the model may think.
    [[nodiscard]] bool thinking_off() const {
        return q_.thinking == ThinkingFormat::thinking_object &&
               request_.reasoning == Reasoning::off;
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

    // The newest call of that id: a result follows its call closely, and some servers number the
    // calls of each reply from 0.
    std::string_view name_of(std::string_view call_id) const {
        const auto newest = names_ | std::views::reverse;
        const auto it =
            std::ranges::find(newest, call_id, &std::pair<std::string, std::string>::first);
        return it != newest.end() ? std::string_view{it->second} : std::string_view{};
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
        const auto level = detail::effort(request_, q_);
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
        case ThinkingFormat::thinking_object: {
            // These models think by default: say so either way, so "off" really saves tokens.
            boost::json::object thinking{{"type", thinking_off() ? "disabled" : "enabled"}};
            if (q_.keep_thinking && !thinking_off()) {
                // Else GLM before 5.4 drops the reasoning of past turns, and with it the cache.
                thinking["clear_thinking"] = false;
            }
            body["thinking"] = std::move(thinking);
            if (!level.empty() && !thinking_off()) {
                body["reasoning_effort"] = level; // unsaid, it is the dearest
            }
            break;
        }
        case ThinkingFormat::qwen:
            if (request_.reasoning != Reasoning::off || request_.reasons) {
                body["enable_thinking"] = request_.reasoning != Reasoning::off;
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
    // `model_length` is Mistral's; vLLM ends a reply that repeats itself with `repetition`.
    if (reason == "length" || reason == "model_context_window_exceeded" ||
        reason == "model_length" || reason == "repetition") {
        return StopReason::max_tokens;
    }
    if (reason == "content_filter" || reason == "sensitive") {
        return StopReason::refusal;
    }
    return StopReason::end_turn;
}

// A finish that is none: the vendor's side failed mid-reply. What came is half a reply, never the
// model's last word (OpenRouter and Mistral; z.ai; DeepSeek; vLLM, whose engine was paused or
// went down).
bool broke_off(std::string_view reason) {
    return reason == "error" || reason == "network_error" ||
           reason == "insufficient_system_resource" || reason == "abort" || reason == "aborted";
}

// prompt_tokens counts cached input too; split it so Usage::in means uncached input everywhere.
// The cached parts are clamped to the prompt, so the subtraction cannot go below zero.
Usage usage_of(const boost::json::object& u) {
    using detail::count_at;
    const auto prompt = count_at(u, "prompt_tokens");
    std::int64_t cached = count_at(u, "prompt_cache_hit_tokens"); // DeepSeek
    std::int64_t written = 0;
    if (const auto* details = json::object_at(u, "prompt_tokens_details")) {
        cached = std::max(cached, count_at(*details, "cached_tokens"));
        written = std::max(count_at(*details, "cache_write_tokens"),
                           count_at(*details, "cache_creation_input_tokens")); // Alibaba
    }
    cached = std::min(cached, prompt);
    written = std::min(written, prompt - cached);
    return Usage{.in = prompt - cached - written,
                 .out = count_at(u, "completion_tokens"),
                 .cache_read = cached,
                 .cache_write = written,
                 .cost_usd = detail::billed_usd(u)};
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
            out.on_event(ProviderError{detail::status_of_error(*error), data});
            return;
        }
        if (const auto status = detail::base_resp_status(*o)) {
            out.on_event(ProviderError{*status, data});
            return;
        }
        if (const auto* choices = json::array_at(*o, "choices"); choices != nullptr) {
            for (const auto& c : *choices) {
                if (const auto* choice = c.if_object();
                    choice != nullptr && json::int_at(*choice, "index").value_or(0) == 0) {
                    on_choice(*choice, data.size(), out);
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
    void on_choice(const boost::json::object& choice, std::size_t bytes, EventSink& out) {
        if (const auto* delta = json::object_at(choice, "delta")) {
            // vLLM / z.ai / DeepSeek / Moonshot say reasoning_content; OpenRouter says reasoning.
            auto thinking = json::string_at(*delta, "reasoning_content");
            if (thinking.empty()) {
                thinking = json::string_at(*delta, "reasoning");
            }
            if (!thinking.empty()) {
                out.on_event(ThinkingDelta{.text = thinking});
            }
            if (const auto* details = json::array_at(*delta, "reasoning_details")) {
                keep_details(*details, bytes);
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
                refusal_ += refusal;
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
        if (const auto* error = json::object_at(choice, "error")) { // OpenRouter, mid-reply
            out.on_event(
                ProviderError{detail::status_of_error(*error),
                              boost::json::serialize(boost::json::object{{"error", *error}})});
            return;
        }
        if (const auto reason = json::string_at(choice, "finish_reason"); broke_off(reason)) {
            const auto said = std::format("the provider broke the reply off ({})", reason);
            out.on_event(ProviderError{
                502, boost::json::serialize(boost::json::object{{"error", {{"message", said}}}})});
        } else if (!reason.empty()) {
            // Some endpoints say "stop" after tool calls; then the calls decide. "length" or
            // "content_filter" win over calls: those calls were cut off.
            auto stop = map_finish(reason);
            if (stop == StopReason::end_turn && !calls_.empty()) {
                stop = StopReason::tool_use;
            } else if (stop == StopReason::end_turn && !refusal_.empty()) {
                stop = StopReason::refusal;
            }
            close_calls(out);
            if (!details_.empty()) {
                // Whole now: sent back as it came, it is what the model behind OpenRouter goes on
                // thinking from (GPT's encrypted reasoning, Gemini's thought signature).
                const auto kept = boost::json::serialize(std::exchange(details_, {}));
                out.on_event(ThinkingDelta{.signature = kept});
            }
            const bool filtered = map_finish(reason) == StopReason::refusal; // else its own words
            out.on_event(Stop{.reason = stop,
                              .category = filtered ? reason : std::string_view{},
                              .said = refusal_});
        }
    }

    // One reasoning comes in many pieces: the pieces of a block are joined, as in the reply that
    // is not streamed. What only the last piece knows (the signature) wins.
    void keep_details(const boost::json::array& pieces, std::size_t bytes) {
        constexpr std::size_t kMost = std::size_t{8} << 20U;
        details_bytes_ += bytes;
        if (details_bytes_ > kMost) { // a stream without end: the reply goes on without them
            details_ = {};
            return;
        }
        for (const auto& v : pieces) {
            const auto* piece = v.if_object();
            if (piece == nullptr) {
                continue;
            }
            auto* last = details_.empty() ? nullptr : details_.back().if_object();
            const auto differs = [&](std::string_view key) -> std::optional<bool> {
                const auto* a = last->if_contains(key);
                const auto* b = piece->if_contains(key);
                const bool said = a != nullptr && b != nullptr && !a->is_null() && !b->is_null();
                return said ? std::optional{*a != *b} : std::nullopt;
            };
            // Blocks are told apart by their index, and by their id where there is none.
            if (last == nullptr || differs("type") == true ||
                differs("index").or_else([&] { return differs("id"); }) == true ||
                json::string_at(*piece, "type") == "reasoning.encrypted") {
                details_.emplace_back(*piece);
                continue;
            }
            for (const auto& [key, value] : *piece) {
                auto& kept = (*last)[key];
                if (kept.is_string() && value.is_string() && (key == "text" || key == "summary")) {
                    kept.as_string().append(value.as_string());
                } else if (!value.is_null()) {
                    kept = value;
                }
            }
        }
    }

    void on_tool_delta(const boost::json::object& call, std::int64_t position, EventSink& out) {
        const auto index = json::int_at(call, "index").value_or(position);
        const auto* fn = json::object_at(call, "function");
        const auto said_id = json::string_at(call, "id");
        // Calls are keyed by `index`, the wire's own key: an id or name on an index that has a
        // call is that call's (a late id), and a new index starts one. Only two ids the server
        // gave on one index are two calls: some servers number every call 0.
        auto it = std::ranges::find(calls_ | std::views::reverse, index, &Call::index).base();
        if (it == calls_.begin() ||
            (!said_id.empty() && std::prev(it)->named && std::prev(it)->id != said_id)) {
            const bool named = !said_id.empty();
            calls_.push_back(
                {index, named ? std::string{said_id} : detail::synthetic_call_id(), false, named});
            it = calls_.end();
            out.on_event(
                ToolCallStart{calls_.back().id, fn != nullptr ? json::string_at(*fn, "name") : ""});
        }
        const auto& id = std::prev(it)->id;
        if (fn == nullptr) {
            return;
        }
        if (const auto* args = fn->if_contains("arguments"); args != nullptr) {
            // A string of JSON, as the API says; some servers send the object itself.
            if (const auto* text = args->if_string(); text != nullptr && !text->empty()) {
                out.on_event(ToolCallArgsDelta{id, *text});
            } else if (args->is_object()) {
                out.on_event(ToolCallArgsDelta{id, boost::json::serialize(*args)});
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
        bool named{}; // the id is the server's, not made up here
    };

    std::string refusal_{}; // the model's own words for no
    bool done_ = false;

    std::vector<Call> calls_{};
    boost::json::array details_{};  // `reasoning_details` so far, joined block by block
    std::size_t details_bytes_ = 0; // of the events they came in
};

} // namespace

net::Request encode_openai_chat(const Endpoint& endpoint, const Request& request) {
    return ChatEncoder(endpoint, request).encode();
}

std::unique_ptr<Decoder> detail::make_openai_chat_decoder() {
    return std::make_unique<ChatDecoder>();
}

} // namespace lol::provider
