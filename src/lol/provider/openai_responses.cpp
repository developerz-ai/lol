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

std::string_view system_role(const Endpoint& endpoint) {
    return endpoint.quirks.developer_role ? "developer" : "system";
}

void append_system(boost::json::array& input, std::string_view role, std::string_view text) {
    if (!text.empty()) {
        input.push_back(
            {{"role", role},
             {"content", boost::json::array{{{"type", "input_text"}, {"text", text}}}}});
    }
}

// The turn's output items in the order they came: reasoning belongs before what it led to.
void append_assistant(boost::json::array& input, const Message& m, const Endpoint& endpoint) {
    const bool replays = replays_thinking(m, endpoint);
    boost::json::array reasoning{}; // held until the item it led to: alone it is a 400
    const auto led_to = [&](boost::json::object item) {
        input.insert(input.end(), reasoning.begin(), reasoning.end());
        reasoning.clear();
        input.push_back(std::move(item));
    };
    for (const auto& part : m.parts) {
        if (const auto* thinking = std::get_if<Thinking>(&part)) {
            if (replays && detail::signature_of(*thinking) == detail::Signature::item) {
                boost::system::error_code ec{};
                if (auto item = boost::json::parse(thinking->signature, ec); !ec) {
                    reasoning.push_back(std::move(item));
                }
            }
        } else if (const auto* text = std::get_if<Text>(&part)) {
            if (!text->text.empty()) {
                // Plain string content: an output_text item would also need its annotations.
                boost::json::object said{{"role", "assistant"}, {"content", text->text}};
                if (replays && !text->phase.empty()) {
                    said["phase"] = text->phase;
                }
                led_to(std::move(said));
            }
        } else if (const auto* call = std::get_if<ToolCall>(&part)) {
            led_to({{"type", "function_call"},
                    {"call_id", call->id},
                    {"name", call->name},
                    {"arguments", detail::args_text(*call)}});
        }
    }
}

void append_input(boost::json::array& input, const Message& m, const Endpoint& endpoint) {
    switch (m.role) {
    case Role::system:
    case Role::user: {
        auto content = input_content(m);
        if (!content.empty()) {
            input.push_back(
                {{"role",
                  m.role == Role::system ? system_role(endpoint) : std::string_view{"user"}},
                 {"content", std::move(content)}});
        }
        return;
    }
    case Role::assistant:
        append_assistant(input, m, endpoint);
        return;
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
    boost::json::array input{};
    append_system(input, system_role(endpoint), request.system);
    if (!input.empty()) {
        detail::mark_shared(input[0].at("content").at(0).as_object(), endpoint, request);
    }
    append_system(input, system_role(endpoint), request.system_tail);
    for (const auto& m : request.messages) {
        append_input(input, m, endpoint);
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
    if (const auto level = detail::effort(request, endpoint.quirks);
        !level.empty() && endpoint.quirks.thinking != ThinkingFormat::none) {
        body["reasoning"] = {{"effort", level}, {"summary", "auto"}};
    }
    const auto session = detail::session_of(endpoint, request);
    detail::add_cache_words(body, endpoint, request, session);
    detail::add_routing(body, endpoint, request.model);
    detail::add_data_policy(body, endpoint, request);
    return detail::json_post(api_url(endpoint.base_url, "/responses"),
                             body,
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
    void on_event(std::string_view /*event*/, std::string_view data, EventSink& out) override {
        const detail::EventJson parsed(data);
        const auto* o = parsed.object();
        if (o == nullptr) {
            detail::malformed(data, out);
            return;
        }
        const auto type = json::string_at(*o, "type");
        if (type == "response.output_text.delta" || type == "response.refusal.delta") {
            const auto delta = json::string_at(*o, "delta");
            if (type == "response.refusal.delta") {
                refusal_ += delta;
            }
            out.on_event(TextDelta{.text = delta, .phase = phase_});
        } else if (type == "response.reasoning_summary_text.delta" ||
                   type == "response.reasoning_text.delta") {
            out.on_event(ThinkingDelta{.text = json::string_at(*o, "delta"),
                                       .block_start = !std::exchange(reasoning_open_, true)});
        } else if (type == "response.output_item.added") {
            const auto* item = json::object_at(*o, "item");
            const auto kind = item != nullptr ? json::string_at(*item, "type") : "";
            if (kind == "function_call") {
                start_call(*item, out);
            } else if (kind == "message") {
                phase_ = json::string_at(*item, "phase");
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
            const auto* item = json::object_at(*o, "item");
            if (item != nullptr && json::string_at(*item, "type") == "reasoning") {
                keep_reasoning(*item, out);
            }
            // Some servers put the arguments only in the finished item.
            if (item != nullptr && json::string_at(*item, "type") == "function_call") {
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
            out.on_event(ProviderError{
                error != nullptr ? detail::status_of_error(*error, response) : 400, data});
        } else if (type == "error") {
            const auto* error = json::object_at(*o, "error"); // wrapped as in an HTTP body, or bare
            out.on_event(
                ProviderError{detail::status_of_error(error != nullptr ? *error : *o), data});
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
        const auto text = boost::json::serialize(kept);
        out.on_event(ThinkingDelta{.signature = text, .block_start = !streamed});
    }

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
    bool done_ = false;
    bool reasoning_open_ = false; // the summary of a reasoning item is streaming
};

} // namespace

std::unique_ptr<Decoder> detail::make_openai_responses_decoder() {
    return std::make_unique<ResponsesDecoder>();
}

} // namespace lol::provider
