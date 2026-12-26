#include "lol/app/stored_history.hpp"
#include "lol/app/unfinished.hpp"

#include "support/temp_dir.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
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
            {.role = Role::tool,
             .parts = {ToolResult{.call_id = "a", .content = "A-TEXT"},
                       ToolResult{.call_id = "b", .content = "B-TEXT"}}},
            {.role = Role::assistant,
             .parts = {provider::Thinking{.text = "so", .signature = "sig"}, Text{"done"}}}};
}

// A provider refuses a call without its result right after it, and a result without its call. Text
// beside a result does not reach every one, and a compaction may cut in front of a user's message.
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
        CHECK((m.role == Role::tool) == !answered.empty());
        CHECK((answered.empty() || answered.size() == m.parts.size()));
        CHECK_FALSE(m.parts.empty());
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
    CHECK_FALSE(back.changed);
}

TEST_CASE("stored history: a line that was typed comes back as typed, without keys", "[app]") {
    using Line = std::vector<ui::Pastes::Piece>;
    const std::string key = "configured-key-value";
    const config::Scrubber scrubber(std::vector<std::string>{key});
    const auto again = [&](const Line& line) {
        return app::typed_from_json(app::typed_to_json(line, scrubber));
    };
    const Line line{{.text = "why \"this\"?\n\t"}, {.text = "row 1\nrow 2\n", .pasted = true}};
    CHECK(again(line) == line);
    CHECK(again({{.text = "/goal fix it"}}) == Line{{.text = "/goal fix it"}});
    CHECK(again({{.text = "use "}, {.text = "k=" + key + "\n", .pasted = true}}) ==
          Line{{.text = "use "}, {.text = "k=«redacted»\n", .pasted = true}});
    // Begun by hand, and the rest of it pasted: no half of it stays.
    CHECK(again({{.text = "use " + key.substr(0, 9)}, {.text = key.substr(9), .pasted = true}}) ==
          Line{{.text = "use «redacted»", .pasted = true}});
    // Not a line this lol knows.
    for (const auto* bad :
         {"", "[]", "{}", "[1]", "[{\"typed\":1}]", "[{\"drawn\":\"x\"}]", "[{"}) {
        INFO(bad);
        CHECK_FALSE(app::typed_from_json(bad));
    }
}

TEST_CASE("typed lines: only a worktree of the repository shares them", "[app]") {
    namespace fs = std::filesystem;
    const test::TempDir dir;
    const auto repo = dir.path() / "repo";
    const auto write = [](const fs::path& file, const std::string& text) {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << text;
    };
    const auto trees = repo / ".claude" / "worktrees";
    write(repo / ".git" / "HEAD", "ref: refs/heads/main\n");
    CHECK(app::typed_repo(repo) == repo);

    const auto links = [&write](const fs::path& tree, const std::string& to) {
        write(tree / ".git", "gitdir: " + to + "\n");
        return tree;
    };
    const auto git = (repo / ".git").string();
    CHECK(app::typed_repo(links(trees / "fix", git + "/worktrees/fix")) == repo);
    // git's worktree.useRelativePaths, and one made from inside another.
    CHECK(app::typed_repo(links(trees / "near", "../../../.git/worktrees/near")) == repo);
    CHECK(app::typed_repo(links(trees / "fix/.claude/worktrees/b", git + "/worktrees/b")) == repo);

    // Cloned there, or a submodule there: repositories of their own.
    const auto clone = trees / "fix" / "vendor";
    write(clone / ".git" / "HEAD", "ref: refs/heads/main\n");
    CHECK(app::typed_repo(clone) == clone);
    write(trees / "clone" / ".git" / "HEAD", "ref: refs/heads/main\n");
    CHECK(app::typed_repo(trees / "clone") == trees / "clone");
    const auto module = links(trees / "fix" / "sub", git + "/worktrees/fix/modules/sub");
    CHECK(app::typed_repo(module) == module);
    // No repository around it.
    const auto lone = dir.path() / ".claude" / "worktrees" / "x";
    fs::create_directories(lone);
    CHECK(app::typed_repo(lone) == lone);
}

TEST_CASE("stored history: a call that ends it is answered when a row before was lost", "[app]") {
    auto said = conversation();
    said.push_back(user("again"));
    said.push_back({.role = Role::assistant, .parts = {ToolCall{.id = "c", .name = "bash"}}});
    auto rows = rows_of(said);
    rows[0].content_json = "{\"ro";
    const auto back = app::read_back(rows);
    CHECK(back.changed);
    check_pairs(back.messages);
    REQUIRE(back.messages.size() == said.size() + 1);
    const auto* last = std::get_if<ToolResult>(&back.messages.back().parts.at(0));
    REQUIRE(last != nullptr);
    CHECK(last->call_id == "c");
    CHECK(last->is_error);
}

TEST_CASE("stored history: signed thinking goes from the first repaired row on", "[app]") {
    const auto said = conversation();
    const auto signed_at = [](const Message& m) {
        return std::ranges::any_of(m.parts, [](const provider::Part& part) {
            return std::holds_alternative<provider::Thinking>(part);
        });
    };
    auto rows = rows_of(said);
    rows[2].repaired = true; // a byte in a result became U+FFFD, and the row still parses
    const auto back = app::read_back(rows);
    CHECK(back.lost == 0);
    CHECK(back.changed); // so that the next save writes it like this
    REQUIRE(back.messages.size() == said.size());
    CHECK(back.messages[1] == said[1]);
    CHECK_FALSE(signed_at(back.messages[3]));
    check_pairs(back.messages);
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

TEST_CASE("stored history: a goal with a byte that is no UTF-8 is still there after a kill",
          "[app]") {
    // `lol -p $'caf\xe9'`, a path of another encoding in what git said. Failure first: none of the
    // stored state could be read, and the run was gone, its todo list with it.
    app::WorkState state;
    state.run.emplace().goal = "rename caf\xe9.txt";
    state.run->done_when = {"it builds"};
    state.todo = {{.text = "rename it"}};
    const auto back = app::work_state_from(app::to_json(state));
    REQUIRE(back.run.has_value());
    CHECK(back.run.value_or(app::Unfinished{}).goal == "rename caf\xef\xbf\xbd.txt");
    CHECK(back.run.value_or(app::Unfinished{}).done_when == state.run->done_when);
    REQUIRE(back.todo.size() == 1);
    CHECK(back.todo.front().text == "rename it");
}
