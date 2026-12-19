// Anthropic Messages: POST {base}/v1/messages, x-api-key + anthropic-version: 2023-06-01.
// Prompt caching: cache_control {type: ephemeral} on the system block, the last tool definition
// and the last user turn (3 of the 4 allowed breakpoints).

#include "lol/provider/dialect.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/json_util.hpp"

#include <algorithm>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

const boost::json::object& ephemeral() {
    static const boost::json::object kEphemeral{{"type", "ephemeral"}};
    return kEphemeral;
}

boost::json::object image_block(const Image& image) {
    return {
        {"type", "image"},
        {"source", {{"type", "base64"}, {"media_type", image.media_type}, {"data", image.base64}}}};
}

// One wire turn: consecutive internal messages that map to the same wire role are merged, so
// tool results and the next user text share one "user" turn.
struct WireTurn {
    std::string_view role{};
    boost::json::array content{};
};

void append_message(std::vector<WireTurn>& turns, const Message& m, const Endpoint& endpoint) {
    const std::string_view role = m.role == Role::assistant ? "assistant" : "user";
    if (turns.empty() || turns.back().role != role) {
        turns.push_back({role, {}});
    }
    auto& content = turns.back().content;
    const bool keep_thinking = replays_thinking(m, endpoint);

    for (const auto& part : m.parts) {
        if (const auto* t = std::get_if<Text>(&part)) {
            if (!t->text.empty()) { // the API rejects empty text blocks
                content.push_back({{"type", "text"}, {"text", t->text}});
            }
        } else if (const auto* th = std::get_if<Thinking>(&part)) {
            if (!keep_thinking) {
                continue;
            }
            if (th->redacted) {
                content.push_back({{"type", "redacted_thinking"}, {"data", th->signature}});
            } else {
                content.push_back(
                    {{"type", "thinking"}, {"thinking", th->text}, {"signature", th->signature}});
            }
        } else if (const auto* img = std::get_if<Image>(&part)) {
            // An image returned by a tool (read on a .png) belongs inside that tool_result.
            if (m.role == Role::tool && !content.empty() &&
                json::string_at(content.back().as_object(), "type") == "tool_result") {
                auto& result = content.back().as_object();
                auto& inner = result["content"];
                if (inner.is_string()) {
                    boost::json::array blocks;
                    if (!inner.as_string().empty()) {
                        blocks.push_back({{"type", "text"}, {"text", inner.as_string()}});
                    }
                    inner = std::move(blocks);
                }
                inner.as_array().push_back(image_block(*img));
            } else {
                content.push_back(image_block(*img));
            }
        } else if (const auto* call = std::get_if<ToolCall>(&part)) {
            content.push_back({{"type", "tool_use"},
                               {"id", call->id},
                               {"name", call->name},
                               {"input", call->args}});
        } else if (const auto* result = std::get_if<ToolResult>(&part)) {
            content.push_back({{"type", "tool_result"},
                               {"tool_use_id", result->call_id},
                               {"content", result->content},
                               {"is_error", result->is_error}});
        }
    }
    if (content.empty()) { // e.g. an assistant turn that held only another provider's thinking
        turns.pop_back();
    }
}

std::int64_t thinking_budget(Reasoning reasoning, std::int64_t max_tokens) {
    constexpr std::int64_t kMinBudget = 1024;
    std::int64_t budget = 0;
    switch (reasoning) {
    case Reasoning::low:
        budget = 2048;
        break;
    case Reasoning::medium:
        budget = 8192;
        break;
    case Reasoning::high:
        budget = 24576;
        break;
    case Reasoning::off:
        return 0;
    }
    budget = std::min(budget, max_tokens - kMinBudget); // leave room for the answer
    return budget >= kMinBudget ? budget : 0;
}

} // namespace

net::Request encode_anthropic(const Endpoint& endpoint, const Request& request) {
    boost::json::object body{
        {"model", request.model}, {"max_tokens", request.max_tokens}, {"stream", true}};
    if (!request.system.empty()) {
        body["system"] = boost::json::array{
            {{"type", "text"}, {"text", request.system}, {"cache_control", ephemeral()}}};
    }

    std::vector<WireTurn> turns{};
    for (const auto& m : request.messages) {
        append_message(turns, m, endpoint);
    }
    const auto last_user = std::ranges::find(turns | std::views::reverse, "user", &WireTurn::role);
    if (last_user != turns.rend() && !last_user->content.empty()) {
        last_user->content.back().as_object()["cache_control"] = ephemeral();
    }
    boost::json::array messages{};
    messages.reserve(turns.size());
    for (auto& turn : turns) {
        messages.push_back({{"role", turn.role}, {"content", std::move(turn.content)}});
    }
    body["messages"] = std::move(messages);

    if (!request.tools.empty()) {
        boost::json::array tools{};
        for (const auto& t : request.tools) {
            tools.push_back(
                {{"name", t.name}, {"description", t.description}, {"input_schema", t.schema}});
        }
        tools.back().as_object()["cache_control"] = ephemeral();
        body["tools"] = std::move(tools);
    }
    if (const auto budget = thinking_budget(request.reasoning, request.max_tokens); budget > 0) {
        body["thinking"] = {{"type", "enabled"}, {"budget_tokens", budget}};
    }

    detail::add_routing(body, endpoint);
    detail::add_data_policy(body, endpoint, request);
    return detail::json_post(api_url(endpoint.base_url, "/messages"),
                             body,
                             auth_headers(Dialect::anthropic, endpoint.key, endpoint.bearer));
}

namespace {

StopReason map_stop(std::string_view reason) {
    if (reason == "tool_use") {
        return StopReason::tool_use;
    }
    if (reason == "max_tokens" || reason == "model_context_window_exceeded") {
        return StopReason::max_tokens;
    }
    if (reason == "refusal") {
        return StopReason::refusal;
    }
    return StopReason::end_turn; // end_turn, stop_sequence, pause_turn
}

Usage usage_of(const boost::json::object& u) {
    return Usage{.in = json::int_at(u, "input_tokens").value_or(0),
                 .out = json::int_at(u, "output_tokens").value_or(0),
                 .cache_read = json::int_at(u, "cache_read_input_tokens").value_or(0),
                 .cache_write = json::int_at(u, "cache_creation_input_tokens").value_or(0)};
}

class AnthropicDecoder final : public Decoder {
public:
    void on_event(std::string_view /*event*/, std::string_view data, EventSink& out) override {
        const detail::EventJson parsed(data);
        const auto* o = parsed.object();
        if (o == nullptr) {
            detail::malformed(data, out);
            return;
        }
        const auto type = json::string_at(*o, "type");
        if (type == "message_start") {
            if (const auto* msg = json::object_at(*o, "message")) {
                if (const auto* u = json::object_at(*msg, "usage")) {
                    out.on_event(UsageEvent{usage_of(*u)});
                }
            }
        } else if (type == "content_block_start") {
            start_block(*o, out);
        } else if (type == "content_block_delta") {
            block_delta(*o, out);
        } else if (type == "content_block_stop") {
            const auto index = json::int_at(*o, "index").value_or(-1);
            if (const auto* tool = tool_at(index)) {
                out.on_event(ToolCallEnd{*tool});
            }
        } else if (type == "message_delta") {
            if (const auto* u = json::object_at(*o, "usage")) {
                out.on_event(UsageEvent{usage_of(*u)});
            }
            if (const auto* d = json::object_at(*o, "delta")) {
                if (const auto reason = json::string_at(*d, "stop_reason"); !reason.empty()) {
                    stop_ = map_stop(reason); // reported at message_stop: the body may end first
                }
            }
        } else if (type == "message_stop") {
            if (stop_) {
                out.on_event(Stop{*stop_});
            }
        } else if (type == "error") {
            const auto* e = json::object_at(*o, "error");
            const auto kind = e != nullptr ? json::string_at(*e, "type") : std::string_view{};
            out.on_event(ProviderError{detail::status_for_error_type(kind), data});
        }
        // ping: nothing to map.
    }

    void finish(EventSink& /*out*/) override {}

private:
    void start_block(const boost::json::object& o, EventSink& out) {
        const auto index = json::int_at(o, "index").value_or(-1);
        const auto* block = json::object_at(o, "content_block");
        if (block == nullptr || index < 0) {
            return;
        }
        const auto kind = json::string_at(*block, "type");
        if (kind == "text") {
            out.on_event(TextDelta{json::string_at(*block, "text")});
        } else if (kind == "thinking") {
            out.on_event(ThinkingDelta{.text = json::string_at(*block, "thinking"),
                                       .signature = json::string_at(*block, "signature"),
                                       .block_start = true});
        } else if (kind == "redacted_thinking") {
            out.on_event(ThinkingDelta{.signature = json::string_at(*block, "data"),
                                       .redacted = true,
                                       .block_start = true});
        } else if (kind == "tool_use") {
            tools_.push_back({index, std::string{json::string_at(*block, "id")}});
            out.on_event(ToolCallStart{tools_.back().id, json::string_at(*block, "name")});
        }
    }

    void block_delta(const boost::json::object& o, EventSink& out) {
        const auto* d = json::object_at(o, "delta");
        if (d == nullptr) {
            return;
        }
        const auto kind = json::string_at(*d, "type");
        if (kind == "text_delta") {
            out.on_event(TextDelta{json::string_at(*d, "text")});
        } else if (kind == "thinking_delta") {
            out.on_event(ThinkingDelta{.text = json::string_at(*d, "thinking")});
        } else if (kind == "signature_delta") {
            out.on_event(ThinkingDelta{.signature = json::string_at(*d, "signature")});
        } else if (kind == "input_json_delta") {
            if (const auto* tool = tool_at(json::int_at(o, "index").value_or(-1))) {
                out.on_event(ToolCallArgsDelta{*tool, json::string_at(*d, "partial_json")});
            }
        }
    }

    const std::string* tool_at(std::int64_t index) const {
        const auto it = std::ranges::find(tools_, index, &OpenTool::index);
        return it != tools_.end() ? &it->id : nullptr;
    }

    struct OpenTool {
        std::int64_t index{};
        std::string id{};
    };

    std::vector<OpenTool> tools_{};
    std::optional<StopReason> stop_{};
};

} // namespace

std::unique_ptr<Decoder> detail::make_anthropic_decoder() {
    return std::make_unique<AnthropicDecoder>();
}

} // namespace lol::provider
