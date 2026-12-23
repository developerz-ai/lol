#include "lol/provider/events.hpp"

#include <boost/json/parse.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

template <typename... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

void merge_usage(Usage& into, const Usage& reading) {
    const auto keep = [](std::int64_t& field, std::int64_t value) {
        if (value != 0) {
            field = value;
        }
    };
    keep(into.in, reading.in);
    keep(into.out, reading.out);
    keep(into.cache_read, reading.cache_read);
    keep(into.cache_write, reading.cache_write);
    keep(into.cache_write_hour, reading.cache_write_hour);
    if (reading.cost_usd) {
        into.cost_usd = reading.cost_usd;
    }
}

// The newest thinking that has no signature yet; nullptr when there is none.
Thinking* unsigned_thinking(std::vector<Part>& parts) {
    for (auto& part : parts | std::views::reverse) {
        if (auto* thinking = std::get_if<Thinking>(&part)) {
            return thinking->signature.empty() ? thinking : nullptr;
        }
    }
    return nullptr;
}

} // namespace

bool is_output(const StreamEvent& event) {
    return std::visit(
        Overloaded{
            [](const TextDelta& e) { return !e.text.empty(); },
            [](const ThinkingDelta& e) { return !e.text.empty() || !e.signature.empty(); },
            [](const ToolCallStart& /*e*/) { return true; },
            [](const ToolCallArgsDelta& e) { return !e.json_fragment.empty(); },
            [](const auto& /*other*/) { return false; },
        },
        event);
}

void Assembler::close_call(Call& call) {
    call.open = false;
    auto& tool = std::get<ToolCall>(message_.parts.at(call.part));
    std::string raw = std::exchange(call.args, std::string{});
    if (raw.empty()) {
        tool.args = {};
        return;
    }
    boost::json::parse_options options{};
    options.max_depth = kMaxArgsDepth;
    boost::system::error_code ec{};
    auto parsed = boost::json::parse(raw, ec, {}, options);
    if (!ec && parsed.is_object()) {
        tool.args = std::move(parsed.get_object());
    } else {
        // Blanks at the end say nothing, and a model that ran on in them left kilobytes, which
        // every later request would carry. One stays where there is nothing else: without
        // raw_args the call would be one that asks for no arguments, and run.
        raw.erase(std::max(raw.find_last_not_of(" \t\r\n") + 1, std::size_t{1}));
        tool.raw_args = std::move(raw);
    }
}

void Assembler::on_event(const StreamEvent& event) {
    auto& parts = message_.parts;
    std::visit(
        Overloaded{
            [&](const TextDelta& e) {
                if (e.text.empty()) {
                    return;
                }
                auto* last = parts.empty() ? nullptr : std::get_if<Text>(&parts.back());
                if (last != nullptr && last->phase == e.phase) {
                    last->text += e.text;
                } else {
                    parts.emplace_back(
                        Text{.text = std::string{e.text}, .phase = std::string{e.phase}});
                }
            },
            [&](const ThinkingDelta& e) {
                auto* last = parts.empty() ? nullptr : std::get_if<Thinking>(&parts.back());
                if (last == nullptr && e.text.empty() && !e.block_start && !e.redacted) {
                    last = unsigned_thinking(parts); // signed after the answer began
                }
                if (last == nullptr || last->redacted != e.redacted || e.block_start) {
                    parts.emplace_back(Thinking{.redacted = e.redacted});
                    last = &std::get<Thinking>(parts.back());
                }
                last->text += e.text;
                last->signature += e.signature;
            },
            [&](const ToolCallStart& e) {
                if (calls_.contains(e.id)) {
                    return;
                }
                calls_.emplace(std::string{e.id}, Call{.part = parts.size()});
                parts.emplace_back(ToolCall{.id = std::string{e.id}, .name = std::string{e.name}});
            },
            [&](const ToolCallArgsDelta& e) {
                if (const auto it = calls_.find(e.id); it != calls_.end() && it->second.open) {
                    it->second.args += e.json_fragment;
                }
            },
            [&](const ToolCallEnd& e) {
                if (const auto it = calls_.find(e.id); it != calls_.end() && it->second.open) {
                    close_call(it->second);
                }
            },
            [&](const Stop& e) {
                message_.stop = e.reason;
                stopped_ = true;
            },
            [&](const UsageEvent& e) { merge_usage(message_.usage, e.usage); },
            [&](const ProviderError& /*e*/) {
                message_.stop = StopReason::error;
                failed_ = true;
            },
        },
        event);
}

Message Assembler::take() {
    for (auto& [id, call] : calls_) {
        if (call.open) {
            close_call(call);
        }
    }
    calls_.clear();
    Message out = std::exchange(message_, Message{.role = Role::assistant});
    stopped_ = false;
    failed_ = false;
    return out;
}

} // namespace lol::provider
