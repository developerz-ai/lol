#include "lol/agent/compact.hpp"

#include "lol/agent/history.hpp"

#include <charconv>
#include <format>
#include <map>

namespace lol::agent {

namespace {

// The summary streams into the history, not the scrollback: nobody watches it type.
class QuietSink final : public provider::EventSink {
public:
    void on_event(const provider::StreamEvent& /*event*/) override {}
};

std::int64_t bytes_to_tokens(std::size_t bytes) {
    return static_cast<std::int64_t>(bytes / 4);
}

} // namespace

std::expected<CompactPolicy, std::string> CompactPolicy::parse(std::string_view arg) {
    if (arg == "auto") {
        return CompactPolicy{};
    }
    if (arg == "off") {
        return CompactPolicy{Mode::off, 0};
    }
    if (arg.ends_with('%')) {
        arg.remove_suffix(1);
    }
    int pct = 0;
    auto [end, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), pct);
    if (ec != std::errc{} || end != arg.data() + arg.size() || pct < 1 || pct > 100) {
        return std::unexpected(
            std::format("/autocompact takes a percentage 1-100, auto or off; got \"{}\"", arg));
    }
    return CompactPolicy{Mode::percent, pct};
}

std::string CompactPolicy::str() const {
    switch (mode) {
    case Mode::automatic:
        return "auto";
    case Mode::off:
        return "off";
    case Mode::percent:
        return std::format("{}%", percent);
    }
    return "auto";
}

std::optional<std::int64_t>
compact_threshold(const CompactPolicy& policy, std::int64_t window, std::int64_t max_output) {
    switch (policy.mode) {
    case CompactPolicy::Mode::off:
        return std::nullopt;
    case CompactPolicy::Mode::percent:
        return window * policy.percent / 100;
    case CompactPolicy::Mode::automatic:
        break;
    }
    if (window > kLongWindow) {
        return window * 70 / 100; // long windows get slow and blurry past 70 %
    }
    // Only at the limit: the next request plus its output plus a 5 % margin would not fit.
    return window - max_output - window * 5 / 100;
}

std::int64_t estimate_tokens(std::span<const provider::Message> history) {
    std::int64_t base = 0;
    std::size_t from = 0;
    for (std::size_t i = history.size(); i-- > 0;) {
        const auto& u = history[i].usage;
        auto reported = u.in + u.cache_read + u.cache_write + u.out;
        if (history[i].role == provider::Role::assistant && reported > 0) {
            base = reported;
            from = i + 1;
            break;
        }
    }
    std::size_t bytes = 0;
    for (auto i = from; i < history.size(); ++i) {
        bytes += wire_bytes(history[i]);
    }
    return base + bytes_to_tokens(bytes);
}

std::size_t elide_old_tool_output(std::vector<provider::Message>& history, std::size_t keep_turns) {
    // Find the index where the last `keep_turns` assistant turns begin.
    std::size_t turns = 0;
    std::size_t cutoff = 0;
    for (std::size_t i = history.size(); i-- > 0;) {
        if (history[i].role == provider::Role::assistant && ++turns == keep_turns) {
            cutoff = i;
            break;
        }
    }
    if (turns < keep_turns) {
        return 0;
    }
    std::map<std::string, std::string, std::less<>> names; // call id → tool name
    std::size_t elided = 0;
    for (std::size_t i = 0; i < cutoff; ++i) {
        for (auto& part : history[i].parts) {
            if (const auto* c = std::get_if<provider::ToolCall>(&part)) {
                names[c->id] = c->name;
            } else if (auto* r = std::get_if<provider::ToolResult>(&part)) {
                if (r->content.starts_with("[elided: ")) {
                    continue;
                }
                auto it = names.find(r->call_id);
                auto tool = it == names.end() ? std::string("tool") : it->second;
                r->content = std::format("[elided: {} {}]", tool, first_line(r->content));
                ++elided;
            }
        }
    }
    return elided;
}

std::string Pins::render() const {
    std::string out = std::format("Goal (still in force after compaction):\n{}\n", goal);
    if (!done_when.empty()) {
        out += "Done-when:\n";
        for (const auto& item : done_when) {
            out += std::format("- {}\n", item);
        }
    }
    if (!gaps.empty()) {
        out += "The judge's last gaps:\n";
        for (const auto& gap : gaps) {
            out += std::format("- {}\n", gap);
        }
    }
    return out;
}

std::size_t verbatim_tail_start(std::span<const provider::Message> history, std::int64_t budget) {
    std::int64_t used = 0;
    std::size_t start = history.size();
    for (std::size_t i = history.size(); i-- > 0;) {
        used += bytes_to_tokens(wire_bytes(history[i]));
        if (used > budget) {
            break;
        }
        if (history[i].role == provider::Role::user && !is_tool_result_turn(history[i])) {
            start = i;
        }
    }
    return start;
}

boost::asio::awaitable<std::expected<void, std::string>> Compactor::summarise(
    std::vector<provider::Message>& history, std::string_view system, const Pins& pins) {
    auto tail = verbatim_tail_start(history);
    // The summary request: the full history (cached prefix) + the compact prompt last.
    std::vector<provider::Message> request_msgs = history;
    if (!request_msgs.empty() && request_msgs.back().role == provider::Role::user) {
        request_msgs.back().parts.emplace_back(provider::Text{"\n\n" + prompt_});
    } else {
        request_msgs.push_back(user_message(prompt_));
    }
    provider::Request req;
    req.model = model_;
    req.system = std::string(system);
    req.messages = request_msgs;
    QuietSink sink;
    auto reply = co_await provider_.stream(req, sink);
    if (!reply) {
        co_return std::unexpected(
            std::format("compaction failed ({}): {}", reply.error().status, reply.error().body));
    }
    auto summary = text_of(*reply);
    if (summary.empty()) {
        co_return std::unexpected("compaction failed: the compact model returned no text");
    }
    std::vector<provider::Message> next;
    std::string head = "Summary of the session so far (compacted):\n\n" + summary;
    if (!pins.empty()) {
        head += "\n\n" + pins.render();
    }
    next.push_back(user_message(std::move(head)));
    provider::Message ack;
    ack.role = provider::Role::assistant;
    ack.parts.emplace_back(provider::Text{"Understood; continuing from the summary."});
    next.push_back(std::move(ack));
    for (auto i = tail; i < history.size(); ++i) {
        next.push_back(std::move(history[i]));
    }
    if (next.back().role == provider::Role::assistant) {
        next.push_back(user_message("Continue from the summary."));
    }
    history = std::move(next);
    co_return std::expected<void, std::string>{};
}

} // namespace lol::agent
