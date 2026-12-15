#include "lol/provider/events.hpp"

#include <boost/json/parse.hpp>

#include <algorithm>
#include <utility>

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
}

} // namespace

bool is_output(const StreamEvent& event) {
    return std::holds_alternative<TextDelta>(event) ||
           std::holds_alternative<ThinkingDelta>(event) ||
           std::holds_alternative<ToolCallStart>(event) ||
           std::holds_alternative<ToolCallArgsDelta>(event);
}

ToolCall* Assembler::find_call(std::string_view id) {
    for (auto& part : message_.parts) {
        if (auto* call = std::get_if<ToolCall>(&part); call != nullptr && call->id == id) {
            return call;
        }
    }
    return nullptr;
}

void Assembler::close_call(ToolCall& call, std::string& raw) {
    if (raw.empty()) {
        call.args = {};
        return;
    }
    boost::system::error_code ec{};
    auto parsed = boost::json::parse(raw, ec);
    if (!ec && parsed.is_object()) {
        call.args = std::move(parsed.get_object());
    } else {
        call.raw_args = std::move(raw);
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
                if (auto* last = parts.empty() ? nullptr : std::get_if<Text>(&parts.back())) {
                    last->text += e.text;
                } else {
                    parts.emplace_back(Text{std::string{e.text}});
                }
            },
            [&](const ThinkingDelta& e) {
                auto* last = parts.empty() ? nullptr : std::get_if<Thinking>(&parts.back());
                if (last == nullptr || last->redacted != e.redacted) {
                    parts.emplace_back(Thinking{.redacted = e.redacted});
                    last = &std::get<Thinking>(parts.back());
                }
                last->text += e.text;
                last->signature += e.signature;
            },
            [&](const ToolCallStart& e) {
                if (find_call(e.id) != nullptr) {
                    return;
                }
                parts.emplace_back(ToolCall{.id = std::string{e.id}, .name = std::string{e.name}});
                open_ids_.emplace_back(e.id);
                pending_args_.emplace_back();
            },
            [&](const ToolCallArgsDelta& e) {
                const auto it = std::ranges::find(open_ids_, e.id);
                if (it != open_ids_.end()) {
                    pending_args_[static_cast<std::size_t>(it - open_ids_.begin())] +=
                        e.json_fragment;
                }
            },
            [&](const ToolCallEnd& e) {
                const auto it = std::ranges::find(open_ids_, e.id);
                if (it == open_ids_.end()) {
                    return;
                }
                const auto i = static_cast<std::size_t>(it - open_ids_.begin());
                if (auto* call = find_call(e.id)) {
                    close_call(*call, pending_args_[i]);
                }
                open_ids_.erase(it);
                pending_args_.erase(pending_args_.begin() + static_cast<std::ptrdiff_t>(i));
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
    while (!open_ids_.empty()) {
        const std::string id = open_ids_.front();
        on_event(ToolCallEnd{id});
    }
    Message out = std::exchange(message_, Message{.role = Role::assistant});
    stopped_ = false;
    failed_ = false;
    return out;
}

} // namespace lol::provider
