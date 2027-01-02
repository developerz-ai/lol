// OpenAI Chat Completions: POST {base}/chat/completions (base includes /v1), Bearer auth.
// The baseline every OpenAI-compatible endpoint speaks; quirks (quirks.hpp) cover the
// differences. Caching is automatic upstream, but for the models cached_by_mark(): those get
// Anthropic-style cache_control blocks where the host passes them on.

#include "lol/provider/call_ids.hpp"
#include "lol/provider/dialect.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/estimate.hpp"
#include "lol/provider/json_util.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

bool has_text(const Message& m) {
    return std::ranges::any_of(m.parts, [](const Part& p) {
        const auto* t = std::get_if<Text>(&p);
        return t != nullptr && !t->text.empty();
    });
}

template <typename T>
bool has_part(const Message& m) {
    return std::ranges::any_of(m.parts, [](const Part& p) { return std::holds_alternative<T>(p); });
}

class ChatEncoder {
public:
    ChatEncoder(const Endpoint& endpoint, const Request& request)
        : endpoint_(endpoint)
        , request_(request)
        , q_(endpoint.quirks)
        , claude_(detail::is_claude(detail::true_name(endpoint, request)))
        , out_(body_bytes(request)) {}

    net::Request encode() {
        out_.begin_object()
            .member("model", request_.model)
            .member("stream", true)
            .member(q_.max_tokens_field == MaxTokensField::max_tokens ? "max_tokens"
                                                                      : "max_completion_tokens",
                    request_.max_tokens);
        if (q_.usage_in_streaming) {
            out_.key("stream_options").begin_object().member("include_usage", true).end_object();
        }
        out_.key("messages").begin_array();
        messages();
        out_.end_array();
        add_tools();
        add_reasoning();
        const auto session = detail::session_of(endpoint_, request_);
        detail::add_cache_words(out_, endpoint_, request_, session);
        detail::add_routing(out_, endpoint_, request_);
        out_.end_object();
        return detail::json_post(api_url(endpoint_.base_url, "/chat/completions"),
                                 std::move(out_),
                                 auth_headers(Dialect::openai_chat, endpoint_.key),
                                 session);
    }

private:
    // The content of a user or tool message with something to mark: where it stands in the body.
    struct Content {
        std::size_t begin = 0;
        std::size_t end = 0; // 0: there is none
        bool parts = false;  // typed ones; else a string
    };

    void messages() {
        const bool cache = request_.cache && q_.cache_marks &&
                           cached_by_mark(detail::true_name(endpoint_, request_));
        system(cache);
        std::string_view previous{};
        for (const auto& m : request_.messages) {
            if (m.role != Role::tool && flush_images()) {
                previous = "user";
            }
            if (m.role == Role::user && previous == "tool" && q_.assistant_after_tool_result) {
                out_.begin_object()
                    .member("role", "assistant")
                    .member("content", "Tool results received.")
                    .end_object();
                answered_ = true;
            }
            previous = append(m);
        }
        flush_images();
        if (cache) {
            // The newest turn that carries content: in a tool loop that is a tool result, so the
            // mark moves with every step instead of staying on the first user message. And where
            // the request before this one had it: a step of many calls would push that entry out
            // of the 20 blocks a vendor looks back from a mark.
            mark(newest_); // the later one first: the other stays put
            mark(before_);
        }
    }

    // System prompt and its volatile tail as one text: this format has one slot for them.
    void system(bool cache) {
        const auto& stable = request_.system;
        const auto& tail = request_.system_tail;
        if (stable.empty() && tail.empty()) {
            return;
        }
        out_.begin_object()
            .member("role", q_.developer_role ? "developer" : "system")
            .key("content");
        const bool shared = detail::marks_shared(endpoint_, request_);
        if ((cache || shared) && !stable.empty()) {
            // The mark ends the stable part; the volatile tail follows it unmarked.
            out_.begin_array().begin_object().member("type", "text").member("text", stable);
            if (cache) {
                out_.key("cache_control").begin_object().member("type", "ephemeral").end_object();
            }
            if (shared) {
                detail::mark_shared(out_);
            }
            out_.end_object();
            if (!tail.empty()) {
                text_part(tail);
            }
            out_.end_array();
        } else {
            out_.begin_string().add(stable);
            out_.add(stable.empty() || tail.empty() ? "" : "\n\n").add(tail).end_string();
        }
        out_.end_object();
    }

    // Returns the wire role of the last message appended.
    std::string_view append(const Message& m) {
        switch (m.role) {
        case Role::system: {
            const std::string_view role = q_.mid_convo_system ? "system" : "user";
            out_.begin_object().member("role", role).key("content");
            const auto begin = out_.size();
            all_text(m);
            if (!q_.mid_convo_system) {
                note_content(begin);
            }
            out_.end_object();
            return role;
        }
        case Role::user:
            append_user(m);
            return "user";
        case Role::assistant:
            append_assistant(m);
            return "assistant";
        case Role::tool:
            append_tool_results(m);
            return "tool";
        }
        return "";
    }

    // A plain string when it is only text, else typed parts.
    void append_user(const Message& m) {
        out_.begin_object().member("role", "user").key("content");
        const auto begin = out_.size();
        if (has_part<Image>(m)) {
            out_.begin_array();
            for (const auto& part : m.parts) {
                if (const auto* t = std::get_if<Text>(&part); t != nullptr && !t->text.empty()) {
                    text_part(t->text);
                } else if (const auto* img = std::get_if<Image>(&part)) {
                    image_part(*img);
                }
            }
            out_.end_array();
        } else {
            all_text(m);
        }
        note_content(begin);
        out_.end_object();
    }

    void append_assistant(const Message& m) {
        const bool calls = has_part<ToolCall>(m);
        ids_.next_turn();
        out_.begin_object().member("role", "assistant").key("content");
        if (calls && !q_.non_null_assistant_content && !has_text(m)) {
            out_.null();
        } else {
            all_text(m);
        }
        if (calls) {
            out_.key("tool_calls").begin_array();
            for (const auto& part : m.parts) {
                if (const auto* call = std::get_if<ToolCall>(&part)) {
                    out_.begin_object()
                        .member("id", ids_.call(*call, !claude_))
                        .member("type", "function");
                    out_.key("function").begin_object();
                    out_.member("name", detail::tool_name(call->name, spare_));
                    detail::write_arguments(out_, *call).end_object().end_object();
                }
            }
            out_.end_array();
        }
        append_reasoning(m);
        out_.end_object();
        answered_ = true;
    }

    void append_reasoning(const Message& m) {
        const bool replays = q_.replay_reasoning && replays_thinking(m, endpoint_);
        if (replays && q_.reasoning_details && append_details(m)) {
            return; // the text is in it
        }
        const auto plain = [](const Part& p) {
            const auto* th = std::get_if<Thinking>(&p);
            return th != nullptr && !th->redacted && !th->text.empty() ? th : nullptr;
        };
        // Claude reads none of its own thinking without the signature, which is in details.
        if (replays && std::ranges::any_of(m.parts, plain) && !claude_) {
            out_.key("reasoning_content").begin_string();
            for (const auto& part : m.parts) {
                if (const auto* th = plain(part)) {
                    out_.add(th->text);
                }
            }
            out_.end_string();
        } else if (q_.reasoning_on_every_turn && !thinking_off()) {
            // Another model's turn, or one without any: the vendor refuses a history where the
            // field is missing or empty, and a space is the least it takes.
            out_.member("reasoning_content", " ");
        }
    }

    // OpenRouter's signed reasoning, as it came; false when there is none.
    bool append_details(const Message& m) {
        bool any = false;
        for (const auto& part : m.parts) {
            const auto* th = std::get_if<Thinking>(&part);
            if (th == nullptr || detail::signature_of(*th) != detail::Signature::details) {
                continue;
            }
            const detail::EventJson kept(th->signature);
            if (const auto* items = kept.array()) {
                for (const auto& item : *items) {
                    if (!std::exchange(any, true)) {
                        out_.key("reasoning_details").begin_array();
                    }
                    out_.value(item);
                }
            }
        }
        if (any) {
            out_.end_array();
        }
        return any;
    }

    [[nodiscard]] bool thinks() const {
        return request_.reasoning != Reasoning::off || !q_.thinking_off;
    }

    // Only the thinking object says "off" (add_reasoning); elsewhere the model may think.
    [[nodiscard]] bool thinking_off() const {
        return q_.thinking == ThinkingFormat::thinking_object && !thinks();
    }

    // Chat has no image in a tool message: images tools returned follow as one user turn, after
    // the whole run of tool replies (a user turn between two replies breaks the call/reply
    // pairing).
    void append_tool_results(const Message& m) {
        for (const auto& part : m.parts) {
            if (const auto* r = std::get_if<ToolResult>(&part)) {
                const auto call = ids_.result(r->call_id);
                out_.begin_object().member("role", "tool").member("tool_call_id", call.sent);
                out_.key("content");
                const auto begin = out_.size();
                out_.string(r->content);
                note_content(begin);
                if (q_.tool_result_name) {
                    out_.member("name", detail::tool_name(call.tool, spare_));
                }
                out_.end_object();
            } else if (const auto* img = std::get_if<Image>(&part)) {
                pending_images_.push_back(img);
            }
        }
    }

    // Writes the tools' images as one user turn; true when there were any.
    bool flush_images() {
        if (pending_images_.empty()) {
            return false;
        }
        out_.begin_object().member("role", "user").key("content");
        const auto begin = out_.size();
        out_.begin_array();
        for (const auto* img : pending_images_) {
            image_part(*img);
        }
        out_.end_array();
        note_content(begin);
        out_.end_object();
        pending_images_.clear();
        return true;
    }

    void text_part(std::string_view text) {
        out_.begin_object().member("type", "text").member("text", text).end_object();
    }

    void image_part(const Image& image) {
        out_.begin_object().member("type", "image_url").key("image_url").begin_object();
        detail::write_image(out_, "url", image).end_object().end_object();
    }

    // Its text parts as one string.
    void all_text(const Message& m) {
        out_.begin_string();
        for (const auto& part : m.parts) {
            if (const auto* t = std::get_if<Text>(&part)) {
                out_.add(t->text);
            }
        }
        out_.end_string();
    }

    // The content that was just written, of a user-side message, from `begin` on.
    void note_content(std::size_t begin) {
        const auto end = out_.size();
        if (end - begin == 2) { // "": nothing to mark
            return;
        }
        if (std::exchange(answered_, false)) {
            before_ = newest_;
        }
        newest_ = {.begin = begin, .end = end, .parts = out_.at(begin) == '['};
    }

    // cache_control stands in a typed part, the last one: a string becomes one.
    void mark(const Content& content) {
        constexpr std::string_view kEnd = R"(,"cache_control":{"type":"ephemeral"}}])";
        if (content.end == 0) {
            return;
        }
        if (content.parts) {
            const auto open = kEnd.substr(0, kEnd.size() - 2); // its `}]` is there
            out_.insert(content.end - 2, open);
        } else {
            out_.insert(content.end, kEnd);
            out_.insert(content.begin, R"([{"type":"text","text":)");
        }
    }

    void add_tools() {
        if (request_.tools.empty()) {
            if (q_.tools_with_tool_history && detail::has_tool_history(request_)) {
                out_.key("tools").begin_array().end_array();
            }
            return;
        }
        out_.key("tools").begin_array();
        for (const auto& t : request_.tools) {
            out_.begin_object()
                .member("type", "function")
                .key("function")
                .begin_object()
                .member("name", t.name)
                .member("description", t.description)
                .member("parameters", t.schema)
                .end_object()
                .end_object();
        }
        out_.end_array();
    }

    void add_reasoning() {
        const auto level = detail::effort(request_, q_);
        switch (q_.thinking) {
        case ThinkingFormat::openai:
            if (!level.empty()) {
                out_.member("reasoning_effort", level);
            }
            break;
        case ThinkingFormat::openrouter:
            if (!level.empty()) {
                out_.key("reasoning").begin_object().member("effort", level).end_object();
            }
            break;
        case ThinkingFormat::thinking_object:
            // These models think by default: say so either way, so "off" really saves tokens.
            out_.key("thinking").begin_object();
            out_.member("type", thinking_off() ? "disabled" : "enabled");
            if (q_.keep_thinking && !thinking_off()) {
                // Else GLM before 5.4 drops the reasoning of past turns, and with it the cache.
                out_.member("clear_thinking", false);
            }
            out_.end_object();
            if (!level.empty() && !thinking_off()) {
                out_.member("reasoning_effort", level); // unsaid, it is the dearest
            }
            break;
        case ThinkingFormat::qwen:
            if (thinks() || request_.reasons) {
                out_.member("enable_thinking", thinks());
            }
            if (thinks() && !request_.efforts.empty() && !level.empty()) {
                out_.member("reasoning_effort", level); // unsaid, a Qwen takes high or xhigh
            }
            break;
        case ThinkingFormat::none:
            break;
        }
    }

    const Endpoint& endpoint_;
    const Request& request_;
    const Quirks& q_;
    bool claude_;
    json::Writer out_;
    detail::CallIds ids_{};
    std::string spare_{}; // detail::tool_name()'s
    std::vector<const Image*> pending_images_{};
    Content newest_{};
    Content before_{};      // the newest before the last answer that stands before newest_
    bool answered_ = false; // an assistant message was written since newest_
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
    void on_event(std::string_view event, std::string_view data, EventSink& out) override {
        if (data == "[DONE]") {
            finish(out);
            done_ = true;
            return;
        }
        const detail::EventJson parsed(data);
        const auto* o = parsed.object();
        if (o == nullptr) {
            detail::no_object(event, data, out);
            return;
        }
        if (const auto status = detail::status_of_event(event, *o)) {
            out.on_event(ProviderError{*status, data});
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
            thinking = whole(thinking_, thinking);
            if (!thinking.empty()) {
                out.on_event(ThinkingDelta{.text = thinking});
            }
            if (const auto* details = json::array_at(*delta, "reasoning_details")) {
                keep_details(*details, bytes);
            }
            if (const auto text = whole(text_, json::string_at(*delta, "content")); !text.empty()) {
                out.on_event(TextDelta{text});
            } else if (const auto* parts = json::array_at(*delta, "content")) {
                // Typed parts (Mistral and others): [{"type": "text", "text": "…"}].
                for (const auto& p : *parts) {
                    const auto* part = p.if_object();
                    if (part != nullptr && json::string_at(*part, "type") == "text") {
                        if (const auto piece = whole(text_, json::string_at(*part, "text"));
                            !piece.empty()) {
                            out.on_event(TextDelta{piece});
                        }
                    }
                }
            }
            if (const auto refusal = whole(refusing_, json::string_at(*delta, "refusal"));
                !refusal.empty()) {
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
            out.on_event(ProviderError{detail::status_in_stream(*error),
                                       json::serialized(boost::json::object{{"error", *error}})});
            return;
        }
        if (const auto reason = json::string_at(choice, "finish_reason"); broke_off(reason)) {
            const auto said = std::format("the provider broke the reply off ({})", reason);
            out.on_event(ProviderError{
                502, json::serialized(boost::json::object{{"error", {{"message", said}}}})});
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
                const auto kept = json::serialized(std::exchange(details_, {}));
                detail::Cut cut{}; // in the middle of it, where two pieces met
                out.on_event(ThinkingDelta{.signature = whole(cut, kept)});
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
        const auto name = fn != nullptr ? json::string_at(*fn, "name") : std::string_view{};
        const auto said_id = json::string_at(call, "id");
        // Calls are keyed by `index`, the wire's own key: an id or name on an index that has a
        // call is that call's (a late id), and a new index starts one. Only two ids the server
        // gave on one index are two calls: some servers number every call 0.
        const auto newest = calls_ | std::views::reverse;
        auto it = std::ranges::find(newest, index, &Call::index).base();
        // Some give every call of a reply one id. A new index that names a tool is a call of its
        // own then, and one that names none goes on with the call of that id.
        const auto same_id = said_id.empty()
                                 ? calls_.begin()
                                 : std::ranges::find(newest, said_id, &Call::said_id).base();
        if (it == calls_.begin() && name.empty()) {
            it = same_id;
        }
        if (it == calls_.begin() || (!said_id.empty() && !std::prev(it)->said_id.empty() &&
                                     std::prev(it)->said_id != said_id)) {
            const bool taken = said_id.empty() || same_id != calls_.begin();
            calls_.push_back(
                {.index = index, .id = taken ? detail::synthetic_call_id() : std::string{said_id}});
            it = calls_.end();
            out.on_event(ToolCallStart{calls_.back().id, name});
        }
        if (!said_id.empty()) {
            std::prev(it)->said_id = said_id;
        }
        if (fn == nullptr) {
            return;
        }
        auto& its = *std::prev(it);
        if (const auto* args = fn->if_contains("arguments"); args != nullptr) {
            // A string of JSON, as the API says; some servers send the object itself.
            if (const auto* text = args->if_string(); text != nullptr && !text->empty()) {
                out.on_event(ToolCallArgsDelta{its.id, whole(its.cut, *text)});
            } else if (args->is_object()) {
                out.on_event(ToolCallArgsDelta{its.id, whole(its.cut, json::serialized(*args))});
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
        std::string id{};      // in this reply's events: the server's, or one made up here
        std::string said_id{}; // the server's, as soon as it says one; others may have it too
        detail::Cut cut{};     // of its arguments
        bool closed = false;
    };

    std::string_view whole(detail::Cut& cut, std::string_view piece) {
        return detail::join_halves(cut, piece, spare_);
    }

    std::string refusal_{}; // the model's own words for no
    detail::Cut refusing_{};
    detail::Cut text_{};
    detail::Cut thinking_{};
    std::string spare_{}; // join_halves()'s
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
