// Anthropic Messages: POST {base}/v1/messages, x-api-key + anthropic-version: 2023-06-01.
// Prompt caching: cache_control {type: ephemeral} on the system block, the last tool definition,
// the last user turn and the one before it, where the previous request wrote its entry (the 4
// allowed breakpoints), unless Request::cache is off; an hour long when Request::cache_hour says
// so (Claude models only).
// Thinking: a budget or adaptive + effort, per model (thinking_form).

#include "lol/provider/call_ids.hpp"
#include "lol/provider/dialect.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/estimate.hpp"
#include "lol/provider/json_util.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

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

// The conversation as this wire's turns: consecutive messages of one wire role are merged, so tool
// results and the next user text share one "user" turn. A turn opens with its first block: a
// message without one (an assistant's that held only another provider's thinking) leaves nothing.
class Turns {
public:
    Turns(json::Writer& out, const Endpoint& endpoint, const Request& request)
        : out_(out)
        , endpoint_(endpoint)
        , asked_(request.model)
        , model_(detail::true_name(endpoint, request)) {}

    void add(const Message& m) {
        const std::string_view role = m.role == Role::assistant ? "assistant" : "user";
        const bool keep_thinking = replays_thinking(m, endpoint_);
        // A model that is no Claude gets its own ids back untouched: Kimi goes on counting from
        // `functions.read:3`, and stopped calling tools when a gateway had renamed them
        // (github.com/BerriAI/litellm/issues/34522).
        const bool own_ids = keep_thinking && m.model == asked_ && !detail::is_claude(model_);
        for (const auto& part : m.parts) {
            if (const auto* t = std::get_if<Text>(&part)) {
                if (!t->text.empty()) { // the API rejects empty text blocks
                    begin_block(role);
                    out_.member("type", "text").member("text", t->text).end_object();
                }
            } else if (const auto* th = std::get_if<Thinking>(&part)) {
                if (keep_thinking && goes_back(*th, model_)) {
                    begin_block(role);
                    thinking(*th);
                }
            } else if (const auto* img = std::get_if<Image>(&part)) {
                // An image returned by a tool (read on a .png) belongs inside that tool_result.
                if (m.role == Role::tool && result_ != nullptr && role_ == role) {
                    images_.push_back(img);
                } else {
                    begin_block(role);
                    image(*img);
                }
            } else if (const auto* call = std::get_if<ToolCall>(&part)) {
                begin_block(role);
                out_.member("type", "tool_use")
                    .member("id", ids_.call(*call, own_ids))
                    .member("name", detail::tool_name(call->name, spare_))
                    .member("input", call->args)
                    .end_object();
            } else if (const auto* result = std::get_if<ToolResult>(&part)) {
                begin_block(role);
                result_ = result;
            }
        }
    }

    // After the last message. `mark`: what goes into the last block of the newest user turn, and
    // of the one the request before this one ended with: its entry is found there even when this
    // step added more than the 20 blocks looked back from a mark (only Anthropic's own API counts
    // a run of tool calls or results as one).
    void finish(std::string_view mark) {
        end_turn();
        for (const auto end : {newest_, before_}) { // the later one first: the other stays put
            if (end != 0 && !mark.empty()) {
                out_.insert(end, mark);
            }
        }
    }

private:
    void begin_block(std::string_view role) {
        if (role_ != role) {
            end_turn();
            role_ = role;
            if (role == "assistant") {
                ids_.next_turn();
            }
            out_.begin_object().member("role", role).key("content").begin_array();
        }
        end_result();
        out_.begin_object();
    }

    void end_turn() {
        if (role_.empty()) {
            return;
        }
        end_result();
        if (role_ == "user") {
            before_ = std::exchange(newest_, out_.size() - 1); // where its last block ends
        }
        out_.end_array().end_object();
    }

    // A result is written when what follows it is known: the images it came with are inside it.
    void end_result() {
        const auto* result = std::exchange(result_, nullptr);
        if (result == nullptr) {
            return;
        }
        out_.member("type", "tool_result")
            .member("tool_use_id", ids_.result(result->call_id).sent)
            .key("content");
        if (images_.empty()) {
            out_.string(result->content);
        } else {
            out_.begin_array();
            if (!result->content.empty()) {
                out_.begin_object()
                    .member("type", "text")
                    .member("text", result->content)
                    .end_object();
            }
            for (const auto* img : images_) {
                out_.begin_object();
                image(*img);
            }
            out_.end_array();
            images_.clear();
        }
        out_.member("is_error", result->is_error).end_object();
    }

    void thinking(const Thinking& thinking) {
        if (thinking.redacted) {
            out_.member("type", "redacted_thinking").member("data", thinking.signature);
        } else {
            out_.member("type", "thinking")
                .member("thinking", thinking.text)
                .member("signature", thinking.signature);
        }
        out_.end_object();
    }

    void image(const Image& image) {
        out_.member("type", "image")
            .key("source")
            .begin_object()
            .member("type", "base64")
            .member("media_type", image.media_type)
            .member("data", image.base64)
            .end_object()
            .end_object();
    }

    json::Writer& out_;
    const Endpoint& endpoint_;
    std::string_view asked_; // Request::model
    std::string_view model_; // what that is
    detail::CallIds ids_{};
    std::string spare_{};                // detail::tool_name()'s
    std::string_view role_{};            // of the turn that is open
    const ToolResult* result_ = nullptr; // its last block, begun
    std::vector<const Image*> images_{}; // of that result
    std::size_t newest_ = 0;             // of the user turns, where the last block ends
    std::size_t before_ = 0;             // the same of the one before
};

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
    case Reasoning::xhigh: // of 32k or more: over `high`, with room for a long edit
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
    // A mark is the last member of a block, never its first: hence the comma.
    const std::string_view mark = !request.cache ? ""
                                  : hour ? R"(,"cache_control":{"type":"ephemeral","ttl":"1h"})"
                                         : R"(,"cache_control":{"type":"ephemeral"})";
    json::Writer body{body_bytes(request)};
    body.begin_object()
        .member("model", request.model)
        .member("max_tokens", request.keep_warm ? 0 : request.max_tokens);
    if (!request.keep_warm) { // no stream without a reply: a 400
        body.member("stream", true);
    }
    if (!request.system.empty() || !request.system_tail.empty()) {
        body.key("system").begin_array();
        if (!request.system.empty()) {
            body.begin_object().member("type", "text").member("text", request.system);
            body.insert(body.size(), mark);
            body.end_object();
        }
        if (!request.system_tail.empty()) {
            body.begin_object()
                .member("type", "text")
                .member("text", request.system_tail)
                .end_object();
        }
        body.end_array();
    }

    body.key("messages").begin_array();
    Turns turns{body, endpoint, request};
    for (const auto& m : request.messages) {
        turns.add(m);
    }
    turns.finish(mark);
    body.end_array();

    if (!request.tools.empty()) {
        body.key("tools").begin_array();
        for (const auto& t : request.tools) {
            body.begin_object()
                .member("name", t.name)
                .member("description", t.description)
                .member("input_schema", t.schema)
                .end_object();
        }
        body.insert(body.size() - 1, mark); // in the last one
        body.end_array();
    }
    // Off is no `thinking` for Claude: "disabled" is refused by its models that always think. Any
    // other model thinks at its own level unless told one, so it is told the least.
    const bool least =
        request.reasoning == Reasoning::off && request.reasons && !detail::is_claude(model);
    const auto most = endpoint.quirks.over_high ? Reasoning::max : Reasoning::high;
    const auto reasoning = least ? Reasoning::low : std::min(request.reasoning, most);
    if (thinking_form(endpoint, request) == ThinkingForm::adaptive) {
        if (const auto level = detail::effort(reasoning); !level.empty()) {
            body.key("thinking").begin_object().member("type", "adaptive").end_object();
            body.key("output_config").begin_object().member("effort", level).end_object();
        } else if (request.reasons) {
            // Claude 5 and later think when nothing is said, at their medium or high.
            body.key("output_config").begin_object().member("effort", "low").end_object();
        }
    } else if (const auto budget = thinking_budget(reasoning, request.max_tokens); budget > 0) {
        body.key("thinking")
            .begin_object()
            .member("type", "enabled")
            .member("budget_tokens", budget)
            .end_object();
    }

    detail::add_routing(body, endpoint, request);
    body.end_object();
    return detail::json_post(api_url(endpoint.base_url, "/messages"),
                             std::move(body),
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

} // namespace

std::optional<Usage> usage_of_warming(std::string_view body) {
    const detail::EventJson reply{body};
    const auto* o = reply.object();
    const auto* usage = o != nullptr ? json::object_at(*o, "usage") : nullptr;
    return usage != nullptr ? std::optional{usage_of(*usage)} : std::nullopt;
}

namespace {

class AnthropicDecoder final : public Decoder {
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
                out.on_event(ToolCallEnd{tool->id});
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
            text_ = {};
            out.on_event(TextDelta{whole(text_, *block, "text", index)});
        } else if (kind == "thinking") {
            thinking_ = {};
            out.on_event(ThinkingDelta{.text = whole(thinking_, *block, "thinking", index),
                                       .signature = json::string_at(*block, "signature"),
                                       .block_start = true});
        } else if (kind == "redacted_thinking") {
            out.on_event(ThinkingDelta{.signature = json::string_at(*block, "data"),
                                       .redacted = true,
                                       .block_start = true});
        } else if (kind == "tool_use") {
            const auto id = json::string_at(*block, "id");
            const bool own = !id.empty() && !std::ranges::contains(tools_, id, &OpenTool::id);
            tools_.push_back({index, own ? std::string{id} : detail::synthetic_call_id(), {}});
            out.on_event(ToolCallStart{tools_.back().id, json::string_at(*block, "name")});
        }
    }

    void block_delta(const boost::json::object& o, EventSink& out) {
        const auto* d = json::object_at(o, "delta");
        if (d == nullptr) {
            return;
        }
        const auto kind = json::string_at(*d, "type");
        const auto index = json::int_at(o, "index").value_or(-1);
        if (kind == "text_delta") {
            out.on_event(TextDelta{whole(text_, *d, "text", index)});
        } else if (kind == "thinking_delta") {
            out.on_event(ThinkingDelta{.text = whole(thinking_, *d, "thinking", index)});
        } else if (kind == "signature_delta") {
            out.on_event(ThinkingDelta{.signature = json::string_at(*d, "signature")});
        } else if (kind == "input_json_delta") {
            if (auto* tool = tool_at(index)) {
                out.on_event(
                    ToolCallArgsDelta{tool->id, whole(tool->cut, *d, "partial_json", index)});
            }
        }
    }

    // A piece of block `index`.
    std::string_view whole(detail::Cut& cut,
                           const boost::json::object& o,
                           std::string_view key,
                           std::int64_t index) {
        return detail::join_halves(
            cut, json::string_at(o, key), spare_, static_cast<std::uint64_t>(index));
    }

    struct OpenTool {
        std::int64_t index{};
        std::string id{};
        detail::Cut cut{};
    };

    OpenTool* tool_at(std::int64_t index) {
        const auto it = std::ranges::find(tools_, index, &OpenTool::index);
        return it != tools_.end() ? &*it : nullptr;
    }

    std::vector<OpenTool> tools_{};
    detail::Cut text_{};
    detail::Cut thinking_{};
    std::string spare_{}; // join_halves()'s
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
