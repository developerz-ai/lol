#include "lol/app/stored_history.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace lol;
using provider::Message;
using provider::Role;
using provider::Text;
using provider::ToolCall;
using provider::ToolResult;

namespace {

std::vector<store::StoredMessage> rows_of(const std::vector<Message>& messages) {
    std::vector<store::StoredMessage> rows;
    for (const auto& m : messages) {
        store::StoredMessage row;
        row.seq = static_cast<std::int64_t>(rows.size()) + 1;
        row.role = provider::to_string(m.role);
        row.content_json = boost::json::serialize(provider::to_json(m));
        rows.push_back(std::move(row));
    }
    return rows;
}

Message user(std::string text) {
    return {.role = Role::user, .parts = {Text{std::move(text)}}};
}

std::vector<Message> conversation() {
    return {user("do it"),
            {.role = Role::assistant,
             .parts = {provider::Thinking{.text = "hm", .signature = "sig"},
                       ToolCall{.id = "a", .name = "read"},
                       ToolCall{.id = "b", .name = "read"}}},
            {.role = Role::user,
             .parts = {ToolResult{.call_id = "a", .content = "A-TEXT"},
                       ToolResult{.call_id = "b", .content = "B-TEXT"}}},
            {.role = Role::assistant,
             .parts = {provider::Thinking{.text = "so", .signature = "sig"}, Text{"done"}}}};
}

// A provider refuses a call without its result right after it, and a result without its call.
void check_pairs(const std::vector<Message>& messages) {
    std::vector<std::string> open;
    for (const auto& m : messages) {
        std::vector<std::string> answered;
        for (const auto& part : m.parts) {
            if (const auto* r = std::get_if<ToolResult>(&part)) {
                answered.push_back(r->call_id);
            }
        }
        CHECK(answered == open);
        open.clear();
        for (const auto& part : m.parts) {
            if (const auto* c = std::get_if<ToolCall>(&part)) {
                open.push_back(c->id);
            }
        }
    }
    CHECK(open.empty());
}

} // namespace

TEST_CASE("stored history: what was saved comes back as it was", "[app]") {
    const auto said = conversation();
    const auto back = app::read_back(rows_of(said));
    CHECK(back.messages == said);
    CHECK(back.lost == 0);
}

TEST_CASE("stored history: arguments nested as deep as a model may send come back", "[app]") {
    // Seen by reading: lol.db kept them, and every resume stopped on "too deep".
    boost::json::object args{{"x", 1}};
    for (std::size_t i = 2; i < provider::kMaxArgsDepth; ++i) {
        args = boost::json::object{{"x", std::move(args)}};
    }
    std::vector<Message> said{
        user("do it"),
        {.role = Role::assistant, .parts = {ToolCall{.id = "a", .name = "mcp", .args = args}}},
        {.role = Role::user, .parts = {ToolResult{.call_id = "a", .content = "ok"}}}};
    const auto back = app::read_back(rows_of(said));
    CHECK(back.lost == 0);
    CHECK(back.messages == said);
}

TEST_CASE("stored history: a row that cannot be read costs that message, not the session",
          "[app]") {
    const auto said = conversation();
    for (std::size_t broken = 0; broken < said.size(); ++broken) {
        for (const auto* damage :
             {R"({"role":"user","parts":[{"type":"hologram"}]})", "{\"ro", ""}) {
            INFO("row " << broken << ": " << damage);
            auto rows = rows_of(said);
            rows[broken].content_json = damage;
            const auto back = app::read_back(rows);
            CHECK(back.lost == 1);
            CHECK(back.why.starts_with("message " + std::to_string(broken + 1) + ": "));
            check_pairs(back.messages);
            std::string all;
            for (const auto& m : back.messages) {
                for (const auto& part : m.parts) {
                    const auto* text = std::get_if<Text>(&part);
                    const auto* result = std::get_if<ToolResult>(&part);
                    all += text != nullptr ? text->text : result != nullptr ? result->content : "";
                }
            }
            CHECK(all.contains("could not be read back"));
            CHECK(all.contains("A-TEXT") == (broken != 2)); // the rest of it is all there
            CHECK(all.contains("done") == (broken != 3));
        }
    }
}

TEST_CASE("stored history: thinking alone after a lost message leaves no message without a word",
          "[app]") {
    auto rows = rows_of({user("do it"),
                         {.role = Role::assistant,
                          .parts = {provider::Thinking{.text = "hm", .signature = "sig"}}}});
    rows[0].content_json = "{\"ro";
    const auto back = app::read_back(rows);
    REQUIRE(back.messages.size() == 2);
    REQUIRE(back.messages[1].parts.size() == 1);
    CHECK(std::holds_alternative<Text>(back.messages[1].parts[0]));
}
