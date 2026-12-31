#include "lol/agent/judge.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/redact.hpp"
#include "lol/ui/text.hpp"

#include "support/agent_fakes.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <vector>

using namespace lol;
using namespace lol::app;

namespace {

constexpr std::string_view kKey = "plain-looking-configured-key";

config::Scrubber scrubber() {
    const std::array<std::string, 1> keys{std::string{kKey}};
    return config::Scrubber{keys};
}

struct Seen final : agent::Observer {
    std::string text;
    std::string rest;

    void on_text(std::string_view /*agent*/, std::string_view delta) override { text += delta; }

    void on_tool(std::string_view /*agent*/, const provider::ToolCall& call) override {
        rest += boost::json::serialize(call.args) + call.raw_args;
    }

    void on_tool_result(std::string_view /*agent*/, const provider::ToolResult& result) override {
        rest += result.content;
    }

    void on_mail(std::string_view /*from*/, std::string_view /*to*/, std::string_view t) override {
        rest += t;
    }

    void on_park(const provider::Park& park) override {
        rest += park.model + park.stand_in + park.accounts;
    }
};

} // namespace

TEST_CASE("app: a stored message holds no configured key and still parses", "[app]") {
    const auto secrets = scrubber();
    const std::string key{kKey};
    provider::Message m;
    m.role = provider::Role::assistant;
    m.parts.emplace_back(provider::Thinking{.text = "use " + key, .signature = "sig"});
    m.parts.emplace_back(provider::Thinking{.text = "plan", .signature = "kept"});
    m.parts.emplace_back(provider::Text{"the key is " + key});
    m.parts.emplace_back(provider::ToolCall{.id = "t1",
                                            .name = "bash",
                                            .args = {{"command", "curl -H " + key}, {key, 1}},
                                            .raw_args = "{" + key});
    m.parts.emplace_back(provider::ToolResult{.call_id = "t1", .content = "env: " + key});

    const auto stored = boost::json::serialize(provider::to_json(scrub_message(m, secrets)));
    CHECK_FALSE(stored.contains(key));
    const auto back = provider::parse_message(stored);
    REQUIRE(back.has_value());
    REQUIRE(back->parts.size() == 4); // the thinking that held the key is gone, the other stays
    CHECK(std::get<provider::Thinking>(back->parts[0]).signature == "kept");
    CHECK(std::get<provider::ToolCall>(back->parts[2]).id == "t1");
    CHECK(std::get<provider::ToolResult>(back->parts[3]).content == "env: «redacted»");
}

TEST_CASE("app: a key of digits alone goes where a call has it as a number, too", "[app]") {
    // Failure first: only strings were looked at.
    const config::Scrubber secrets{std::vector<std::string>{"4929123412341234"}};
    provider::Message m;
    m.role = provider::Role::assistant;
    m.parts.emplace_back(
        provider::ToolCall{.id = "t1",
                           .name = "web",
                           .args = {{"pin", 4929123412341234}, {"list", {4929123412341234U, 7}}},
                           .raw_args = R"({"pin":4929123412341234,"list":[4929123412341234,7]})"});
    const auto stored = boost::json::serialize(provider::to_json(scrub_message(m, secrets)));
    CHECK_FALSE(stored.contains("4929"));
    const auto back = provider::parse_message(stored);
    REQUIRE(back.has_value());
    CHECK(std::get<provider::ToolCall>(back->parts.at(0)).args.at("list").at(1) == 7);
}

TEST_CASE("app: no observer sees a key, not even one split across text deltas", "[app]") {
    const auto secrets = scrubber();
    const std::string key{kKey};
    Seen seen;
    Fanout fanout;
    fanout.scrub_with(secrets);
    fanout.add(seen);
    for (const char c : "say " + key + " twice") {
        fanout.on_text("main", std::string(1, c));
    }
    fanout.on_text("main", " " + key.substr(0, 10));
    fanout.on_text("worker", "other "); // another agent's stream does not join main's
    fanout.on_text("main", key.substr(10) + " end");
    fanout.on_tool("main",
                   provider::ToolCall{.id = "t", .name = "bash", .args = {{"command", key}}});
    fanout.on_tool_result("main", provider::ToolResult{.call_id = "t", .content = key});
    fanout.on_mail("a", "b", key);
    fanout.on_park({.model = "p/" + key, .stand_in = "q/" + key, .accounts = "plan " + key});
    // A colour code inside it: the screen drops the code, and would show the key.
    fanout.on_tool_result(
        "main",
        provider::ToolResult{.call_id = "t",
                             .content = key.substr(0, 10) + "\x1b[31m" + key.substr(10)});
    fanout.finish_text("main");
    fanout.finish_text("worker");
    CHECK_FALSE(seen.text.contains(key.substr(0, 10)));
    CHECK(seen.text.contains("say «redacted» twice «redacted» end"));
    CHECK(seen.text.contains("other "));
    CHECK_FALSE(seen.rest.contains(key));
    CHECK_FALSE(ui::text::sanitize(seen.rest).contains(key));
}

TEST_CASE("app: a key with a tab or a line break in it is found between colour codes", "[app]") {
    // Failure first: the codes were dropped together with the tab and the return.
    const config::Scrubber secrets{
        std::vector<std::string>{"tab\tkey-1234-5678", "two-12\nend-34"}};
    CHECK(scrub_text(secrets, "a tab\tkey-\x1b[31m1234-5678") == "a «redacted»");
    CHECK(scrub_text(secrets, "a \x1b[31mtwo-12\x1b[0m\r\n\x1b[31mend-34\x1b[0m") ==
          "a «redacted»");
}

TEST_CASE("app: what is shown has no key that one of two knows, nor one that a step makes",
          "[app]") {
    // Failure first: they looked one after the other, so the mark of a key that is a part of
    // another left the rest of that; and nobody looked again at what sanitize() had made.
    const std::string whole = "outer-key-1234-5678-tail";
    const config::Scrubber file{std::vector<std::string>{"key-1234-5678"}};
    const config::Scrubber session{std::vector<std::string>{whole, "with    blanks-9"}};
    CHECK(shown_text({&file, &session}, "a " + whole + " z") == "a «redacted» z");
    CHECK(shown_text({&session, &file}, "a " + whole + " z") == "a «redacted» z");
    CHECK(shown_text({&file, nullptr}, "a key-1234-5678 z") == "a «redacted» z");
    // A tab goes to the next of every four or eight columns: one of them makes the key.
    const auto blanks = [](std::string_view s) { return ui::text::sanitize(s); };
    const auto split = std::string("key-12\x1b[31m34-5678\x1b[0m");
    for (std::size_t in_front = 0; in_front < 8; ++in_front) {
        const auto text = split + "\n" + std::string(in_front, '.') + "with\tblanks-9";
        CAPTURE(in_front, blanks(text));
        const auto shown = shown_text({&file, &session}, text);
        CHECK_FALSE(shown.contains("with    blanks-9"));
        CHECK_FALSE(shown.contains("5678"));
        const auto stored = scrub_text(session, "\x1b[1m" + text);
        CHECK_FALSE(ui::text::sanitize(stored).contains("with    blanks-9"));
    }
}

TEST_CASE("app: a colour code behind a part of a key that is one itself hides none of it",
          "[app]") {
    // Failure first: the shorter one had its mark before the codes were gone, and then nobody knew
    // the longer one.
    const std::string whole = "outer-key-1234-5678-tail";
    const config::Scrubber file{std::vector<std::string>{"key-1234-5678"}};
    const config::Scrubber session{std::vector<std::string>{whole}};
    const config::Scrubber both{std::vector<std::string>{whole, "outer-key-12"}};
    for (std::size_t at = 1; at < whole.size(); ++at) {
        const auto text =
            "\ta " + whole.substr(0, at) + "\x1b[31m" + whole.substr(at) + "\x1b[0m z";
        CAPTURE(at);
        CHECK(shown_text({&file, &session}, text) == "    a «redacted» z");
        CHECK(shown_text({&session, &file}, text) == "    a «redacted» z");
        CHECK(shown_text({&both}, text) == "    a «redacted» z");
        CHECK(scrub_text(both, text) == "    a «redacted» z");
    }
    // Within an escape sequence, which is not shown, and between two.
    CHECK(shown_text(
              {&file},
              "\x1b]8;;https://x.y/key-1234-5678\ahere\x1b]8;;\a \x1b[1mkey-1234-5678\x1b[0m\t.") ==
          "here «redacted»    .");
    // Nothing more is known without the codes: they stay.
    CHECK(scrub_text(file, "\x1b[31mred\x1b[0m\tkey-1234-5678") ==
          "\x1b[31mred\x1b[0m\t«redacted»");
}

TEST_CASE("app: a key with a tab in it is hidden whole in every column", "[app]") {
    // The marks are moved to where the key is once each tab is four blanks, which it is in every
    // column: were it as wide as a terminal's, the key's last letters would show.
    const config::Scrubber known{std::vector<std::string>{"abcdef\tSECRET"}};
    for (std::size_t column = 0; column <= 16; ++column) {
        const std::string before(column, 'x');
        CAPTURE(column);
        CHECK(shown_text({&known}, before + " abcdef\tSECRET") == before + " «redacted»");
        CHECK(shown_text({&known}, before + "\t\x1b[1mabcdef\tSEC\x1b[0mRET\tz\nabcdef\tSECRET.") ==
              before + "    «redacted»    z\n«redacted».");
    }
}

TEST_CASE("app: a key split by colour codes is found in a stream and in what is stored", "[app]") {
    const auto secrets = scrubber();
    const std::string key{kKey};
    const auto split = key.substr(0, 10) + "\x1b[31m" + key.substr(10);
    Seen seen;
    Fanout fanout;
    fanout.scrub_with(secrets);
    fanout.add(seen);
    for (const char c : "say " + split + " and \x1b[1mbold\x1b[0m end") { // codes split too
        fanout.on_text("main", std::string(1, c));
    }
    fanout.finish_text("main");
    CHECK(seen.text == "say «redacted» and bold end");

    provider::Message m;
    m.role = provider::Role::tool;
    m.parts.emplace_back(provider::ToolResult{.call_id = "t", .content = "out: " + split});
    m.parts.emplace_back(provider::ToolResult{.call_id = "u", .content = "\x1b[31mred\x1b[0m"});
    provider::ToolCall call{.id = "v", .name = "bash", .args = {{"command", split}}};
    call.raw_args = boost::json::serialize(call.args);
    m.parts.emplace_back(std::move(call));
    const auto kept = scrub_message(m, secrets);
    CHECK(std::get<provider::ToolCall>(kept.parts[2]).raw_args == R"({"command":"«redacted»"})");
    m.parts = {provider::ToolCall{.id = "v", .name = "bash", .args = {{"command", split}}}};
    // Contracts § 1: only arguments that were no JSON object have a raw text.
    CHECK(std::get<provider::ToolCall>(scrub_message(m, secrets).parts[0]).raw_args.empty());
    CHECK(std::get<provider::ToolResult>(kept.parts[0]).content == "out: «redacted»");
    CHECK(std::get<provider::ToolResult>(kept.parts[1]).content == "\x1b[31mred\x1b[0m");
}

TEST_CASE("app: a key in a tool call id goes, and the result still names its call", "[app]") {
    const auto secrets = scrubber();
    const std::string id = "call-" + std::string{kKey};
    provider::Message asked;
    asked.role = provider::Role::assistant;
    asked.parts.emplace_back(provider::ToolCall{.id = id, .name = "bash"});
    asked.parts.emplace_back(provider::ToolCall{.id = "toolu_1", .name = "bash"});
    provider::Message answered;
    answered.role = provider::Role::tool;
    answered.parts.emplace_back(provider::ToolResult{.call_id = id, .content = "ok"});

    const auto call = std::get<provider::ToolCall>(scrub_message(asked, secrets).parts[0]).id;
    CHECK_FALSE(call.contains(kKey));
    CHECK(std::get<provider::ToolResult>(scrub_message(answered, secrets).parts[0]).call_id ==
          call);
    CHECK(std::get<provider::ToolCall>(scrub_message(asked, secrets).parts[1]).id == "toolu_1");
}

TEST_CASE("app: a judge verdict does not let a worker's split key through", "[app]") {
    const auto secrets = scrubber();
    const std::string key{kKey};
    Seen seen;
    Fanout fanout;
    fanout.scrub_with(secrets);
    fanout.add(seen);
    fanout.on_text("worker", "w " + key.substr(0, 12));
    fanout.on_judge(agent::Verdict{});
    fanout.on_text("worker", key.substr(12) + " done");
    fanout.on_agent("worker", "worker", agent::AgentPhase::done, "m", {});
    CHECK(seen.text == "w «redacted» done");
}
