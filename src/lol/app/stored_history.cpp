#include "lol/app/stored_history.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/redact.hpp"

#include <algorithm>
#include <format>
#include <set>
#include <string_view>
#include <utility>
#include <variant>

namespace lol::app {

namespace {

constexpr std::string_view kLost = "[this message could not be read back]";

// Results whose call is not in the message before them become text.
void keep_as_text(provider::Message& message, const std::set<std::string>& calls) {
    for (auto& part : message.parts) {
        if (auto* result = std::get_if<provider::ToolResult>(&part);
            result != nullptr && !calls.contains(result->call_id)) {
            part = provider::Text{std::format(
                "[result of a tool call that could not be read back]\n{}", result->content)};
        }
    }
}

// Every call is answered by the message after it, and every result answers one.
std::vector<provider::Message> mended(std::vector<provider::Message> messages) {
    std::vector<provider::Message> out;
    out.reserve(messages.size());
    std::set<std::string> open; // calls of the last message, not answered yet
    for (auto& message : messages) {
        keep_as_text(message, open);
        for (const auto& part : message.parts) {
            if (const auto* result = std::get_if<provider::ToolResult>(&part)) {
                open.erase(result->call_id);
            }
        }
        std::vector<provider::Part> missing;
        for (const auto& call : open) {
            missing.emplace_back(provider::ToolResult{
                .call_id = call, .content = "[could not be read back]", .is_error = true});
        }
        if (!missing.empty() && message.role == provider::Role::user) {
            // Results come first in the message that answers a tool step.
            message.parts.insert(message.parts.begin(),
                                 std::make_move_iterator(missing.begin()),
                                 std::make_move_iterator(missing.end()));
        } else if (!missing.empty()) {
            out.push_back({.role = provider::Role::user, .parts = std::move(missing)});
        }
        open.clear();
        for (const auto* call : agent::tool_calls_of(message)) {
            open.insert(call->id);
        }
        out.push_back(std::move(message));
    }
    return out;
}

} // namespace

StoredHistory read_back(std::span<const store::StoredMessage> rows) {
    StoredHistory out;
    out.messages.reserve(rows.size());
    std::size_t first_lost = 0;
    for (const auto& row : rows) {
        auto message = provider::parse_message(row.content_json);
        if (message) {
            out.messages.push_back(std::move(*message));
            continue;
        }
        if (out.lost++ == 0) {
            first_lost = out.messages.size();
            out.why = std::format("message {}: {}", row.seq, message.error().message);
        }
        out.messages.push_back({.role = row.role == provider::to_string(provider::Role::assistant)
                                            ? provider::Role::assistant
                                            : provider::Role::user,
                                .parts = {provider::Text{std::string{kLost}}}});
    }
    if (out.lost > 0) {
        out.messages = mended(std::move(out.messages));
        // Signed thinking holds only behind the exact bytes it came after.
        for (auto i = first_lost; i < out.messages.size(); ++i) {
            auto& parts = out.messages[i].parts;
            std::erase_if(parts, [](const provider::Part& part) {
                return std::holds_alternative<provider::Thinking>(part);
            });
            if (parts.empty()) { // a provider refuses a message that says nothing
                parts.emplace_back(provider::Text{std::string{kLost}});
            }
        }
    }
    return out;
}

provider::Message stored_form(const provider::Message& message, const config::Scrubber& scrubber) {
    auto m = scrub_message(message, scrubber);
    agent::drop_images(m, "[image not kept in the session: read the file again to see it]");
    return m;
}

store::Tokens tokens_of(const provider::Usage& u) {
    return store::Tokens{.in = u.in, .out = u.out, .cached = u.cache_read};
}

} // namespace lol::app
