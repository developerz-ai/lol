// OpenAI Responses: POST {base}/responses, Bearer auth, stateless (store: false).
// Caching is automatic, on the prefix of `input`. The system prompt goes there as the first
// developer message, never as `instructions`: from GPT-6.2 on those are appended after the input
// and billed in full on every request.
// Reasoning items go back as they came, so a tool loop goes on from its own thinking and its prefix
// stays the one that was cached. A stateless request gets each with its `encrypted_content`,
// unasked: `include: ["reasoning.encrypted_content"]` is a legacy value the API accepts and does
// not need (developers.openai.com/api/docs/guides/reasoning, 2026-12-22). OpenAI drops an item the
// model of the day cannot read; that is no error.

#include "lol/provider/dialect.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/estimate.hpp"
#include "lol/provider/json_util.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

std::string_view system_role(const Endpoint& endpoint) {
    return endpoint.quirks.developer_role ? "developer" : "system";
}

// `mark`: this text ends what agents of one role share (detail::marks_shared).
void append_system(json::Writer& input, std::string_view role, std::string_view text, bool mark) {
    if (text.empty()) {
        return;
    }
    input.begin_object().member("role", role).key("content").begin_array();
    input.begin_object().member("type", "input_text").member("text", text);
    if (mark) {
        detail::mark_shared(input);
    }
    input.end_object().end_array().end_object();
}

// The turn's output items in the order they came: reasoning belongs before what it led to.
void append_assistant(json::Writer& input, const Message& m, const Endpoint& endpoint) {
    const bool replays = replays_thinking(m, endpoint);
    std::string spare{};         // detail::tool_name()'s
    auto held = m.parts.begin(); // reasoning from here on waits for its item: alone it is a 400
    const auto led_to = [&](std::vector<Part>::const_iterator item) {
        for (; held != item; ++held) {
            const auto* thinking = std::get_if<Thinking>(&*held);
            if (thinking != nullptr && replays &&
                detail::signature_of(*thinking) == detail::Signature::item) {
                const detail::EventJson kept(thinking->signature);
                if (const auto* reasoning = kept.object()) {
                    input.value(*reasoning);
                }
            }
        }
    };
    for (auto part = m.parts.begin(); part != m.parts.end(); ++part) {
        if (const auto* text = std::get_if<Text>(&*part); text != nullptr && !text->text.empty()) {
            led_to(part);
            // Plain string content: an output_text item would also need its annotations.
            input.begin_object().member("role", "assistant").member("content", text->text);
            if (replays && !text->phase.empty()) {
                input.member("phase", text->phase);
            }
            input.end_object();
        } else if (const auto* call = std::get_if<ToolCall>(&*part)) {
            led_to(part);
            input.begin_object()
                .member("type", "function_call")
                .member("call_id", call->id)
                .member("name", detail::tool_name(call->name, spare));
            detail::write_arguments(input, *call).end_object();
        }
    }
}

// The texts (when `texts`) and images of `m` as one turn; without any there is no turn.
void append_turn(json::Writer& input, std::string_view role, const Message& m, bool texts) {
    const auto text_in = [texts](const Part& part) {
        const auto* t = std::get_if<Text>(&part);
        return texts && t != nullptr && !t->text.empty() ? t : nullptr;
    };
    if (std::ranges::none_of(m.parts, [&](const Part& part) {
            return text_in(part) != nullptr || std::holds_alternative<Image>(part);
        })) {
        return;
    }
    input.begin_object().member("role", role).key("content").begin_array();
    for (const auto& part : m.parts) {
        if (const auto* t = text_in(part)) {
            input.begin_object().member("type", "input_text").member("text", t->text).end_object();
        } else if (const auto* img = std::get_if<Image>(&part)) {
            input.begin_object().member("type", "input_image");
            detail::write_image(input, "image_url", *img).end_object();
        }
    }
    input.end_array().end_object();
}

void append_input(json::Writer& input, const Message& m, const Endpoint& endpoint) {
    switch (m.role) {
    case Role::system:
        append_turn(input, system_role(endpoint), m, true);
        return;
    case Role::user:
        append_turn(input, "user", m, true);
        return;
    case Role::assistant:
        append_assistant(input, m, endpoint);
        return;
    case Role::tool:
        for (const auto& part : m.parts) {
            if (const auto* r = std::get_if<ToolResult>(&part)) {
                input.begin_object()
                    .member("type", "function_call_output")
                    .member("call_id", r->call_id)
                    .member("output", r->content)
                    .end_object();
            }
        }
        append_turn(input, "user", m, false); // function_call_output carries text only
        return;
    }
}

} // namespace

net::Request encode_openai_responses(const Endpoint& endpoint, const Request& request) {
    json::Writer body{body_bytes(request)};
    body.begin_object()
        .member("model", request.model)
        .member("stream", true)
        .member("store", false)
        .member("max_output_tokens", request.max_tokens);
    body.key("input").begin_array();
    append_system(
        body, system_role(endpoint), request.system, detail::marks_shared(endpoint, request));
    append_system(body, system_role(endpoint), request.system_tail, false);
    for (const auto& m : request.messages) {
        append_input(body, m, endpoint);
    }
    body.end_array();
    if (!request.tools.empty()) {
        body.key("tools").begin_array();
        for (const auto& t : request.tools) {
            // strict: false keeps the caller's schema as written; strict mode would make every
            // optional property required.
            body.begin_object()
                .member("type", "function")
                .member("name", t.name)
                .member("description", t.description)
                .member("parameters", t.schema)
                .member("strict", false)
                .end_object();
        }
        body.end_array();
    }
    if (const auto level = detail::effort(request, endpoint.quirks);
        !level.empty() && endpoint.quirks.thinking != ThinkingFormat::none) {
        body.key("reasoning")
            .begin_object()
            .member("effort", level)
            .member("summary", "auto")
            .end_object();
    }
    const auto session = detail::session_of(endpoint, request);
    detail::add_cache_words(body, endpoint, request, session);
    detail::add_routing(body, endpoint, request);
    body.end_object();
    return detail::json_post(api_url(endpoint.base_url, "/responses"),
                             std::move(body),
                             auth_headers(Dialect::openai_responses, endpoint.key),
                             session);
}

namespace {

Usage usage_of(const boost::json::object& u) {
    using detail::count_at;
    const auto input = count_at(u, "input_tokens");
    std::int64_t cached = 0;
    std::int64_t written = 0; // billed above the input price from GPT-5.6 on
    if (const auto* details = json::object_at(u, "input_tokens_details")) {
        cached = std::min(input, count_at(*details, "cached_tokens"));
        written = std::min(input - cached, count_at(*details, "cache_write_tokens"));
    }
    return Usage{.in = input - cached - written,
                 .out = count_at(u, "output_tokens"),
                 .cache_read = cached,
                 .cache_write = written,
                 .cost_usd = detail::billed_usd(u)};
}

class ResponsesDecoder final : public Decoder {
public:
    void on_event(std::string_view event, std::string_view data, EventSink& out) override {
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
        const auto type = json::string_at(*o, "type");
        if (type == "response.output_text.delta" || type == "response.refusal.delta") {
            const bool refuses = type == "response.refusal.delta";
            const auto delta = delta_of(*o, refuses ? refusing_ : text_);
            if (refuses) {
                refusal_ += delta;
            }
            out.on_event(TextDelta{.text = delta, .phase = phase_});
        } else if (type == "response.reasoning_summary_text.delta" ||
                   type == "response.reasoning_text.delta") {
            out.on_event(ThinkingDelta{.text = delta_of(*o, thinking_),
                                       .block_start = !std::exchange(reasoning_open_, true)});
        } else if (type == "response.output_item.added") {
            const auto* item = json::object_at(*o, "item");
            const auto kind = item != nullptr ? json::string_at(*item, "type") : "";
            if (kind == "function_call") {
                start_call(*item, out);
            } else if (kind == "message") {
                phase_ = json::string_at(*item, "phase");
                text_ = {};
                refusing_ = {};
            } else if (kind == "reasoning") {
                thinking_ = {};
            }
        } else if (type == "response.function_call_arguments.delta") {
            if (auto* call = find(json::string_at(*o, "item_id"))) {
                const auto delta = delta_of(*o, call->cut);
                call->streamed += delta;
                out.on_event(ToolCallArgsDelta{call->call_id, delta});
            }
        } else if (type == "response.function_call_arguments.done") {
            // Without a final value, wait: output_item.done may still carry it, and finish()
            // closes the call otherwise.
            const auto arguments = arguments_of(*o);
            if (auto* call = find(json::string_at(*o, "item_id"));
                call != nullptr && !call->closed && !arguments.empty()) {
                close_with(*call, arguments, out);
            }
        } else if (type == "response.output_item.done") {
            const auto* item = json::object_at(*o, "item");
            if (item != nullptr && json::string_at(*item, "type") == "reasoning") {
                keep_reasoning(*item, out);
            }
            // Some servers put the arguments only in the finished item.
            if (item != nullptr && json::string_at(*item, "type") == "function_call") {
                if (auto* call = find(json::string_at(*item, "id")); call != nullptr) {
                    const auto arguments = arguments_of(*item);
                    if (!call->closed) {
                        if (!arguments.empty()) { // none: the terminal output may still have them
                            close_with(*call, arguments, out);
                        }
                    } else if (!arguments.empty() && !same_json(arguments, call->streamed)) {
                        // Closed already with other arguments: those may not run.
                        detail::malformed("tool call arguments contradict the finished item", out);
                    }
                }
            }
        } else if (type == "response.completed" || type == "response.incomplete") {
            complete(*o, type == "response.incomplete", out);
            done_ = true;
        } else if (type == "response.failed") {
            const auto* response = json::object_at(*o, "response");
            const auto* error = response != nullptr ? json::object_at(*response, "error") : nullptr;
            out.on_event(ProviderError{
                error != nullptr ? detail::status_in_stream(*error, response) : 400, data});
        }
    }

    [[nodiscard]] bool done() const override { return done_; }

    void finish(EventSink& out) override {
        for (auto& call : calls_) {
            if (!call.closed) {
                call.closed = true;
                out.on_event(ToolCallEnd{call.call_id});
            }
        }
    }

private:
    // The finished item is what goes back: its summary was streamed, its encrypted content is
    // only here. Without that there is nothing the API could read it by (store: false).
    void keep_reasoning(const boost::json::object& item, EventSink& out) {
        const bool streamed = std::exchange(reasoning_open_, false);
        if (json::string_at(item, "encrypted_content").empty()) {
            return;
        }
        boost::json::object kept{{"type", "reasoning"}};
        for (const auto* key : {"id", "summary", "encrypted_content"}) {
            if (const auto* value = item.if_contains(key)) {
                kept[key] = *value;
            }
        }
        const auto text = json::serialized(kept);
        out.on_event(ThinkingDelta{.signature = text, .block_start = !streamed});
    }

    // The parts that wait for the other half of a character: a server may send several side by
    // side.
    using Cuts = std::map<std::uint64_t, detail::Cut>;

    struct Call {
        std::string item_id{};
        std::string call_id{};
        std::string streamed{}; // the argument deltas so far; once closed, the accepted value
        Cuts cut{};             // of them
        bool closed = false;
    };

    // A piece of one part of one item: each part is a text of its own.
    std::string_view delta_of(const boost::json::object& o, Cuts& cuts) {
        std::uint64_t part = 0;
        for (const auto* key : {"output_index", "content_index", "summary_index"}) {
            constexpr std::uint64_t kMost = 1U << 20U;
            part = part * kMost + static_cast<std::uint64_t>(json::int_at(o, key).value_or(-1)) + 1;
        }
        constexpr std::size_t kSideBySide = 16; // none has more: the first of them gives up
        auto& cut = cuts[part];
        const auto delta = detail::join_halves(cut, json::string_at(o, "delta"), spare_, part);
        if (cut.half == 0) {
            cuts.erase(part);
        } else if (cuts.size() > kSideBySide) {
            cuts.erase(cuts.begin());
        }
        return delta;
    }

    // The final arguments of a call, to compare with what was streamed of them.
    std::string_view arguments_of(const boost::json::object& o) {
        detail::Cut cut{};
        return detail::join_halves(cut, json::string_at(o, "arguments"), spare_);
    }

    // Equal text, or the same JSON value written differently ({"a":1} and { "a": 1 }).
    static bool same_json(std::string_view a, std::string_view b) {
        if (a == b) {
            return true;
        }
        boost::system::error_code ea{};
        boost::system::error_code eb{};
        const auto va = boost::json::parse(a, ea);
        const auto vb = boost::json::parse(b, eb);
        return !ea && !eb && va == vb;
    }

    // Ends a call. `arguments`, the final JSON, is authoritative: what the deltas have not sent
    // yet is sent now. A final value that contradicts the deltas cannot be taken back, so the
    // turn fails as malformed rather than run the tool with the wrong arguments.
    static void close_with(Call& call, std::string_view arguments, EventSink& out) {
        if (arguments.starts_with(call.streamed)) {
            if (arguments.size() > call.streamed.size()) {
                out.on_event(
                    ToolCallArgsDelta{call.call_id, arguments.substr(call.streamed.size())});
            }
        } else if (!arguments.empty() && !same_json(arguments, call.streamed)) {
            detail::malformed("tool call arguments contradict their deltas", out);
        } // empty, or the streamed JSON written differently: the deltas stand
        if (!arguments.empty()) {
            call.streamed = arguments; // the accepted arguments, checked against later events
        }
        call.closed = true;
        out.on_event(ToolCallEnd{call.call_id});
    }

    Call& start_call(const boost::json::object& item, EventSink& out) {
        std::string item_id{json::string_at(item, "id")};
        if (!item_id.empty()) {
            by_item_.insert_or_assign(item_id, calls_.size());
        }
        calls_.push_back({std::move(item_id), std::string{json::string_at(item, "call_id")}});
        out.on_event(ToolCallStart{calls_.back().call_id, json::string_at(item, "name")});
        return calls_.back();
    }

    Call* find_by_call_id(std::string_view call_id) {
        const auto it = std::ranges::find(calls_, call_id, &Call::call_id);
        return it != calls_.end() ? &*it : nullptr;
    }

    Call* find(std::string_view item_id) {
        const auto it = by_item_.find(item_id);
        return it != by_item_.end() ? &calls_.at(it->second) : nullptr;
    }

    struct IdHash {
        using is_transparent = void;

        std::size_t operator()(std::string_view s) const noexcept {
            return std::hash<std::string_view>{}(s);
        }
    };

    void complete(const boost::json::object& o, bool incomplete, EventSink& out) {
        const auto* response = json::object_at(o, "response");
        if (response == nullptr) {
            finish(out);
            detail::malformed("response.completed without response", out);
            return;
        }
        // Calls still open take their final arguments from the terminal output, if it has them.
        if (const auto* output = json::array_at(*response, "output")) {
            for (const auto& v : *output) {
                const auto* item = v.if_object();
                if (item == nullptr || json::string_at(*item, "type") != "function_call") {
                    continue;
                }
                const auto id = json::string_at(*item, "id");
                const auto call_id = json::string_at(*item, "call_id");
                if (id.empty() && call_id.empty()) {
                    detail::malformed("function call without an id", out);
                    continue;
                }
                auto* call = id.empty() ? nullptr : find(id);
                if (call == nullptr && !call_id.empty()) {
                    call = find_by_call_id(call_id); // announced without the item id
                }
                const auto arguments = arguments_of(*item);
                if (call == nullptr) { // never announced: rebuilt from the terminal item
                    if (call_id.empty()) {
                        detail::malformed("function call without a call_id", out);
                        continue;
                    }
                    call = &start_call(*item, out);
                }
                if (!call->closed) {
                    close_with(*call, arguments, out);
                } else if (!arguments.empty() && !same_json(arguments, call->streamed)) {
                    detail::malformed("tool call arguments contradict the terminal output", out);
                }
            }
        }
        finish(out);
        if (const auto* u = json::object_at(*response, "usage")) {
            out.on_event(UsageEvent{usage_of(*u)});
        }
        StopReason stop = calls_.empty() ? StopReason::end_turn : StopReason::tool_use;
        if (!refusal_.empty()) {
            stop = StopReason::refusal;
        }
        std::string_view category{};
        if (incomplete) {
            const auto* details = json::object_at(*response, "incomplete_details");
            const auto reason = details != nullptr ? json::string_at(*details, "reason") : "";
            const bool filtered = reason == "content_filter";
            stop = filtered ? StopReason::refusal : StopReason::max_tokens;
            category = filtered ? reason : category;
        }
        out.on_event(Stop{.reason = stop, .category = category, .said = refusal_});
    }

    std::vector<Call> calls_{}; // in order, for finish()
    std::unordered_map<std::string, std::size_t, IdHash, std::equal_to<>> by_item_{};
    std::string phase_{};   // of the message item that is streaming
    std::string refusal_{}; // the model's own words for no
    Cuts text_{};
    Cuts refusing_{};
    Cuts thinking_{};
    std::string spare_{}; // join_halves()'s
    bool done_ = false;
    bool reasoning_open_ = false; // the summary of a reasoning item is streaming
};

} // namespace

std::unique_ptr<Decoder> detail::make_openai_responses_decoder() {
    return std::make_unique<ResponsesDecoder>();
}

} // namespace lol::provider
