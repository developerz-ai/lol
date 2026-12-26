// Anthropic Messages: POST {base}/v1/messages, x-api-key + anthropic-version: 2023-06-01.
// Prompt caching: cache_control {type: ephemeral} on the system block, the last tool definition,
// the last user turn and the one before it, where the previous request wrote its entry (the 4
// allowed breakpoints), unless Request::cache is off; an hour long when Request::cache_hour says
// so (Claude models only).
// Thinking: a budget or adaptive + effort, per model (thinking_form).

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

const boost::json::object& ephemeral(bool hour) {
    static const boost::json::object kEphemeral{{"type", "ephemeral"}};
    static const boost::json::object kHour{{"type", "ephemeral"}, {"ttl", "1h"}};
    return hour ? kHour : kEphemeral;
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

// Whether this wire can take the thinking back. What another format's model behind the same
// provider signed is no Anthropic signature, and Claude signs all of its own: a refused block
// costs a round trip and every other block with it (refuses_thinking).
bool goes_back(const Thinking& thinking, std::string_view model) {
    switch (detail::signature_of(thinking)) {
    case detail::Signature::anthropic:
        return true;
    case detail::Signature::none:
        return !detail::is_claude(model);
    case detail::Signature::details:
    case detail::Signature::item:
        break;
    }
    return false;
}

void append_message(std::vector<WireTurn>& turns,
                    const Message& m,
                    const Endpoint& endpoint,
                    std::string_view model) {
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
            if (!keep_thinking || !goes_back(*th, model)) {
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
    constexpr std::int64_t kHigh = 24576;
    std::int64_t budget = 0;
    switch (reasoning) {
    case Reasoning::low:
        budget = 2048;
        break;
    case Reasoning::medium:
        budget = 8192;
        break;
    case Reasoning::high:
        budget = kHigh;
        break;
    case Reasoning::xhigh: // of 32k: more than `high`, with room for a long edit
        budget =
            std::max(kHigh, max_tokens / 6 * 5); // never less than `high`, of a short reply too
        break;
    case Reasoning::max:
        budget = std::max(kHigh, max_tokens / 8 * 7);
        break;
    case Reasoning::off:
        return 0;
    }
    budget = std::min(budget, max_tokens - kMinBudget); // leave room for the answer
    return budget >= kMinBudget ? budget : 0;
}

} // namespace

ThinkingForm thinking_form(const Endpoint& endpoint, const Request& request) {
    if (endpoint.thinking) {
        return *endpoint.thinking;
    }
    return request.thinking_form.value_or(thinking_form_for(detail::true_name(endpoint, request)));
}

net::Request encode_anthropic(const Endpoint& endpoint, const Request& request) {
    // An agent that waits longer than five minutes between calls (for subagents, CI, the user)
    // would write its whole context again after each wait: a Claude model's marks then last an
    // hour, unless the host refused the ttl.
    const auto model = detail::true_name(endpoint, request);
    const bool hour = request.cache_hour && endpoint.quirks.cache_ttl && detail::is_claude(model);
    boost::json::object body{
        {"model", request.model}, {"max_tokens", request.max_tokens}, {"stream", true}};
    boost::json::array system{};
    if (!request.system.empty()) {
        boost::json::object stable{{"type", "text"}, {"text", request.system}};
        if (request.cache) {
            stable["cache_control"] = ephemeral(hour);
        }
        system.push_back(std::move(stable));
    }
    if (!request.system_tail.empty()) {
        system.push_back({{"type", "text"}, {"text", request.system_tail}});
    }
    if (!system.empty()) {
        body["system"] = std::move(system);
    }

    std::vector<WireTurn> turns{};
    for (const auto& m : request.messages) {
        append_message(turns, m, endpoint, model);
    }
    if (request.cache) {
        // The newest user turn, and the one the request before this one ended with: its entry is
        // found there even when this step added more than the 20 blocks looked back from a mark
        // (only Anthropic's own API counts a run of tool calls or results as one).
        for (auto& turn : turns | std::views::reverse | std::views::filter([](const WireTurn& t) {
                              return t.role == "user" && !t.content.empty();
                          }) | std::views::take(2)) {
            turn.content.back().as_object()["cache_control"] = ephemeral(hour);
        }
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
        if (request.cache) {
            tools.back().as_object()["cache_control"] = ephemeral(hour);
        }
        body["tools"] = std::move(tools);
    }
    // Off is no `thinking` for Claude: "disabled" is refused by its models that always think. Any
    // other model thinks at its own level unless told one, so it is told the least.
    const bool least =
        request.reasoning == Reasoning::off && request.reasons && !detail::is_claude(model);
    const auto most = endpoint.quirks.over_high ? Reasoning::max : Reasoning::high;
    const auto reasoning = least ? Reasoning::low : std::min(request.reasoning, most);
    if (thinking_form(endpoint, request) == ThinkingForm::adaptive) {
        if (const auto level = detail::effort(reasoning); !level.empty()) {
            body["thinking"] = {{"type", "adaptive"}};
            body["output_config"] = {{"effort", level}};
        } else if (request.reasons) {
            // Claude 5 and later think when nothing is said, at their medium or high.
            body["output_config"] = {{"effort", "low"}};
        }
    } else if (const auto budget = thinking_budget(reasoning, request.max_tokens); budget > 0) {
        body["thinking"] = {{"type", "enabled"}, {"budget_tokens", budget}};
    }

    detail::add_routing(body, endpoint, request.model);
    detail::add_data_policy(body, endpoint, request);
    return detail::json_post(api_url(endpoint.base_url, "/messages"),
                             body,
                             auth_headers(Dialect::anthropic, endpoint.key, endpoint.bearer),
                             detail::session_of(endpoint, request));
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
    const auto* creation = json::object_at(u, "cache_creation");
    return Usage{.in = detail::count_at(u, "input_tokens"),
                 .out = detail::count_at(u, "output_tokens"),
                 .cache_read = detail::count_at(u, "cache_read_input_tokens"),
                 .cache_write = detail::count_at(u, "cache_creation_input_tokens"),
                 .cache_write_hour = creation != nullptr
                                         ? detail::count_at(*creation, "ephemeral_1h_input_tokens")
                                         : 0,
                 .cost_usd = detail::billed_usd(u)};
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
                    auto usage = usage_of(*u);
                    usage.cost_usd.reset(); // nothing is billed yet
                    out.on_event(UsageEvent{usage});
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
                if (const auto* why = json::object_at(*d, "stop_details")) { // of a refusal
                    category_ = json::string_at(*why, "category");
                    said_ = json::string_at(*why, "explanation");
                }
            }
        } else if (type == "message_stop") {
            done_ = true;
            if (stop_) {
                out.on_event(Stop{.reason = *stop_, .category = category_, .said = said_});
            }
        } else if (type == "error") {
            const auto* e = json::object_at(*o, "error");
            out.on_event(ProviderError{e != nullptr ? detail::status_of_error(*e) : 400, data});
        }
        // ping: nothing to map.
    }

    void finish(EventSink& /*out*/) override {}

    [[nodiscard]] bool done() const override { return done_; }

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
    std::string category_{}; // Stop::category
    std::string said_{};     // Stop::said
    bool done_ = false;
};

} // namespace

std::unique_ptr<Decoder> detail::make_anthropic_decoder() {
    return std::make_unique<AnthropicDecoder>();
}

} // namespace lol::provider
