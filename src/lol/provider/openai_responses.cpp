// OpenAI Responses: POST {base}/responses, Bearer auth, stateless (store: false).
// Reasoning is not replayed: the Responses API needs its own encrypted reasoning items for that,
// which a stateless client would have to round-trip; a fresh turn reasons again instead.

#include "lol/provider/dialect.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/json_util.hpp"

#include <algorithm>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

boost::json::array input_content(const Message& m) {
    boost::json::array content{};
    for (const auto& part : m.parts) {
        if (const auto* t = std::get_if<Text>(&part); t != nullptr && !t->text.empty()) {
            content.push_back({{"type", "input_text"}, {"text", t->text}});
        } else if (const auto* img = std::get_if<Image>(&part)) {
            content.push_back({{"type", "input_image"}, {"image_url", detail::data_url(*img)}});
        }
    }
    return content;
}

void append_input(boost::json::array& input, const Message& m, bool developer_role) {
    switch (m.role) {
    case Role::system:
    case Role::user: {
        auto content = input_content(m);
        if (!content.empty()) {
            const auto* system_role = developer_role ? "developer" : "system";
            input.push_back({{"role", m.role == Role::system ? system_role : "user"},
                             {"content", std::move(content)}});
        }
        return;
    }
    case Role::assistant: {
        if (const auto text = text_of(m); !text.empty()) {
            // Plain string content: an output_text item would also need its annotations.
            input.push_back({{"role", "assistant"}, {"content", text}});
        }
        for (const auto& part : m.parts) {
            if (const auto* call = std::get_if<ToolCall>(&part)) {
                input.push_back({{"type", "function_call"},
                                 {"call_id", call->id},
                                 {"name", call->name},
                                 {"arguments", detail::args_text(*call)}});
            }
        }
        return;
    }
    case Role::tool: {
        boost::json::array images{};
        for (const auto& part : m.parts) {
            if (const auto* r = std::get_if<ToolResult>(&part)) {
                input.push_back({{"type", "function_call_output"},
                                 {"call_id", r->call_id},
                                 {"output", r->content}});
            } else if (const auto* img = std::get_if<Image>(&part)) {
                images.push_back({{"type", "input_image"}, {"image_url", detail::data_url(*img)}});
            }
        }
        if (!images.empty()) { // function_call_output carries text only
            input.push_back({{"role", "user"}, {"content", std::move(images)}});
        }
        return;
    }
    }
}

} // namespace

net::Request encode_openai_responses(const Endpoint& endpoint, const Request& request) {
    boost::json::object body{{"model", request.model},
                             {"stream", true},
                             {"store", false},
                             {"max_output_tokens", request.max_tokens}};
    if (!request.system.empty() || !request.system_tail.empty()) {
        body["instructions"] = detail::whole_system(request);
    }
    boost::json::array input{};
    for (const auto& m : request.messages) {
        append_input(input, m, endpoint.quirks.developer_role);
    }
    body["input"] = std::move(input);
    if (!request.tools.empty()) {
        boost::json::array tools{};
        for (const auto& t : request.tools) {
            // strict: false keeps the caller's schema as written; strict mode would make every
            // optional property required.
            tools.push_back({{"type", "function"},
                             {"name", t.name},
                             {"description", t.description},
                             {"parameters", t.schema},
                             {"strict", false}});
        }
        body["tools"] = std::move(tools);
    }
    if (const auto level = detail::effort(request.reasoning);
        !level.empty() && endpoint.quirks.thinking != ThinkingFormat::none) {
        body["reasoning"] = {{"effort", level}, {"summary", "auto"}};
    }
    const auto session = detail::session_of(endpoint, request);
    if (endpoint.quirks.prompt_cache_key && !session.empty()) {
        body["prompt_cache_key"] = session;
    }
    detail::add_routing(body, endpoint);
    detail::add_data_policy(body, endpoint, request);
    return detail::json_post(api_url(endpoint.base_url, "/responses"),
                             body,
                             auth_headers(Dialect::openai_responses, endpoint.key),
                             session);
}

namespace {

// Token counts are untrusted: negative ones count as zero, so the subtraction cannot overflow.
std::int64_t count_at(const boost::json::object& o, std::string_view key) {
    return std::max<std::int64_t>(0, json::int_at(o, key).value_or(0));
}

Usage usage_of(const boost::json::object& u) {
    const auto input = count_at(u, "input_tokens");
    std::int64_t cached = 0;
    if (const auto* details = json::object_at(u, "input_tokens_details")) {
        cached = std::min(input, count_at(*details, "cached_tokens"));
    }
    return Usage{.in = input - cached, .out = count_at(u, "output_tokens"), .cache_read = cached};
}

class ResponsesDecoder final : public Decoder {
public:
    void on_event(std::string_view /*event*/, std::string_view data, EventSink& out) override {
        const detail::EventJson parsed(data);
        const auto* o = parsed.object();
        if (o == nullptr) {
            detail::malformed(data, out);
            return;
        }
        const auto type = json::string_at(*o, "type");
        if (type == "response.output_text.delta" || type == "response.refusal.delta") {
            refused_ = refused_ || type == "response.refusal.delta";
            out.on_event(TextDelta{json::string_at(*o, "delta")});
        } else if (type == "response.reasoning_summary_text.delta" ||
                   type == "response.reasoning_text.delta") {
            out.on_event(ThinkingDelta{.text = json::string_at(*o, "delta")});
        } else if (type == "response.output_item.added") {
            if (const auto* item = json::object_at(*o, "item");
                item != nullptr && json::string_at(*item, "type") == "function_call") {
                start_call(*item, out);
            }
        } else if (type == "response.function_call_arguments.delta") {
            if (auto* call = find(json::string_at(*o, "item_id"))) {
                const auto delta = json::string_at(*o, "delta");
                call->streamed += delta;
                out.on_event(ToolCallArgsDelta{call->call_id, delta});
            }
        } else if (type == "response.function_call_arguments.done") {
            // Without a final value, wait: output_item.done may still carry it, and finish()
            // closes the call otherwise.
            if (auto* call = find(json::string_at(*o, "item_id"));
                call != nullptr && !call->closed && !json::string_at(*o, "arguments").empty()) {
                close_with(*call, json::string_at(*o, "arguments"), out);
            }
        } else if (type == "response.output_item.done") {
            // Some servers put the arguments only in the finished item.
            if (const auto* item = json::object_at(*o, "item");
                item != nullptr && json::string_at(*item, "type") == "function_call") {
                if (auto* call = find(json::string_at(*item, "id")); call != nullptr) {
                    const auto arguments = json::string_at(*item, "arguments");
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
            out.on_event(ProviderError{detail::status_for_error_type(
                                           error != nullptr ? json::string_at(*error, "code") : ""),
                                       data});
        } else if (type == "error") {
            out.on_event(
                ProviderError{detail::status_for_error_type(json::string_at(*o, "code")), data});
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
    struct Call {
        std::string item_id{};
        std::string call_id{};
        std::string streamed{}; // the argument deltas so far; once closed, the accepted value
        bool closed = false;
    };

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
                const auto arguments = json::string_at(*item, "arguments");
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
        if (refused_) {
            stop = StopReason::refusal;
        }
        if (incomplete) {
            const auto* details = json::object_at(*response, "incomplete_details");
            const auto reason = details != nullptr ? json::string_at(*details, "reason") : "";
            stop = reason == "content_filter" ? StopReason::refusal : StopReason::max_tokens;
        }
        out.on_event(Stop{stop});
    }

    std::vector<Call> calls_{}; // in order, for finish()
    std::unordered_map<std::string, std::size_t, IdHash, std::equal_to<>> by_item_{};
    bool refused_ = false;
    bool done_ = false;
};

} // namespace

std::unique_ptr<Decoder> detail::make_openai_responses_decoder() {
    return std::make_unique<ResponsesDecoder>();
}

} // namespace lol::provider
