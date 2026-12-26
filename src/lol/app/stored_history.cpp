#include "lol/app/stored_history.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/redact.hpp"
#include "lol/tools/walk.hpp"

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <format>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace lol::app {

namespace {

constexpr std::string_view kLost = "[this message could not be read back]";

// The ids of the calls it makes, or of the calls it answers.
template <typename Part>
std::vector<std::string> ids_of(const provider::Message& message) {
    std::vector<std::string> out;
    for (const auto& part : message.parts) {
        if constexpr (std::is_same_v<Part, provider::ToolCall>) {
            if (const auto* call = std::get_if<Part>(&part)) {
                out.push_back(call->id);
            }
        } else if (const auto* result = std::get_if<Part>(&part)) {
            out.push_back(result->call_id);
        }
    }
    return out;
}

// The result of `call` out of `message`, or one that says there is none.
provider::Part answer_from(provider::Message& message, const std::string& call) {
    const auto it = std::ranges::find_if(message.parts, [&call](const provider::Part& part) {
        const auto* result = std::get_if<provider::ToolResult>(&part);
        return result != nullptr && result->call_id == call;
    });
    if (it == message.parts.end()) {
        return provider::ToolResult{
            .call_id = call, .content = "[could not be read back]", .is_error = true};
    }
    auto found = std::move(*it);
    message.parts.erase(it);
    return found;
}

// What a provider takes: the message after a call answers it, a result stands nowhere else, and
// every message says something (a lost one is empty here). What is right already stays as it is.
std::vector<provider::Message> mended(std::vector<provider::Message> messages) {
    std::vector<provider::Message> out;
    out.reserve(messages.size() + 1);
    std::vector<std::string> open; // calls of the last message
    const auto answer_open = [&](provider::Message& from) {
        provider::Message answers{.role = provider::Role::tool};
        for (const auto& call : open) {
            answers.parts.push_back(answer_from(from, call));
        }
        out.push_back(std::move(answers));
    };
    for (auto& message : messages) {
        auto calls = ids_of<provider::ToolCall>(message);
        if (message.parts.empty() || ids_of<provider::ToolResult>(message) != open) {
            const bool answers = !open.empty();
            if (answers) {
                answer_open(message);
            }
            for (auto& part : message.parts) { // their call is gone
                if (const auto* result = std::get_if<provider::ToolResult>(&part)) {
                    part = provider::Text{
                        std::format("[result of a tool call that could not be read back]\n{}",
                                    result->content)};
                }
            }
            if (message.role == provider::Role::tool) {
                message.role = provider::Role::user; // text beside a result is not sent everywhere
            }
            if (message.parts.empty() && !answers) {
                message.parts.emplace_back(provider::Text{std::string{kLost}});
            }
        }
        if (!message.parts.empty()) {
            out.push_back(std::move(message));
        }
        open = std::move(calls);
    }
    if (!open.empty()) {
        provider::Message none;
        answer_open(none);
    }
    return out;
}

} // namespace

StoredHistory read_back(std::span<const store::StoredMessage> rows) {
    StoredHistory out;
    out.messages.reserve(rows.size());
    for (const auto& row : rows) {
        auto message = provider::parse_message(row.content_json);
        out.changed = out.changed || !message || row.repaired;
        if (!message) {
            if (out.lost++ == 0) {
                out.why = std::format("message {}: {}", row.seq, message.error().message);
            }
            message = provider::Message{.role = row.role == to_string(provider::Role::assistant)
                                                    ? provider::Role::assistant
                                                    : provider::Role::user};
        }
        if (out.changed) { // signed thinking holds only behind the exact bytes it came after
            std::erase_if(message->parts, [](const provider::Part& part) {
                return std::holds_alternative<provider::Thinking>(part);
            });
        }
        out.messages.push_back(std::move(*message));
    }
    if (out.changed) {
        out.messages = mended(std::move(out.messages));
    }
    return out;
}

provider::Message stored_form(const provider::Message& message, const config::Scrubber& scrubber) {
    auto m = scrub_message(message, scrubber);
    agent::drop_images(m, "[image not kept in the session: read the file again to see it]");
    return m;
}

std::string typed_to_json(std::span<const ui::Pastes::Piece> line,
                          const config::Scrubber& scrubber) {
    boost::json::array out;
    std::string whole;
    for (const auto& piece : line) {
        const auto text = scrub_text(scrubber, piece.text);
        whole += text;
        out.push_back(boost::json::object{{piece.pasted ? "pasted" : "typed", text}});
    }
    // A key typed up to a paste that holds the rest of it: no piece shows that.
    if (const auto safe = scrub_text(scrubber, whole); safe != whole) {
        out = {boost::json::object{{"pasted", safe}}};
    }
    return boost::json::serialize(out);
}

std::optional<std::vector<ui::Pastes::Piece>> typed_from_json(std::string_view json) {
    boost::system::error_code bad;
    const auto parsed = boost::json::parse(json, bad);
    const auto* pieces = bad ? nullptr : parsed.if_array();
    if (pieces == nullptr || pieces->empty()) {
        return std::nullopt;
    }
    std::vector<ui::Pastes::Piece> out;
    for (const auto& piece : *pieces) {
        const auto* object = piece.if_object();
        const auto* typed = object == nullptr ? nullptr : object->if_contains("typed");
        const auto* pasted = object == nullptr ? nullptr : object->if_contains("pasted");
        const auto* text = typed != nullptr ? typed : pasted;
        if (text == nullptr || !text->is_string()) {
            return std::nullopt;
        }
        out.push_back({.text = std::string{text->get_string()}, .pasted = typed == nullptr});
    }
    return out;
}

std::filesystem::path typed_repo(const std::filesystem::path& checkout) {
    const auto at = checkout.native().find("/.claude/worktrees/");
    if (at == std::string::npos) {
        return checkout;
    }
    std::filesystem::path outer = checkout.native().substr(0, at);
    const auto linked = tools::search::git_dir(checkout).lexically_normal().parent_path();
    return linked == (tools::search::git_dir(outer) / "worktrees").lexically_normal() ? outer
                                                                                      : checkout;
}

store::Tokens tokens_of(const provider::Usage& u) {
    // What went into the cache was sent, too: left out, the rows add up to less than was billed.
    return store::Tokens{.in = u.in + u.cache_write, .out = u.out, .cached = u.cache_read};
}

} // namespace lol::app
