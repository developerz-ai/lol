// web (contracts § 3 + § 3a + § 3c): one read-only tool for `urls` or `queries`,
// every refusal saying exactly what to send.

#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/web/search.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_web_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace lol;
namespace json = boost::json;

namespace {

bool has(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

// Answers every query with one hit named after it.
class EchoBackend final : public tools::web::SearchBackend {
public:
    std::vector<std::string> asked;

    [[nodiscard]] std::string_view name() const noexcept override { return "echo"; }

    boost::asio::awaitable<std::expected<tools::web::SearchAnswer, std::string>>
    search(std::string query, int /*max*/) override {
        asked.push_back(query);
        co_return tools::web::SearchAnswer{
            .hits = {{.title = "hit " + query, .url = "https://r.example/" + query, .snippet = {}}},
            .by = "echo"};
    }
};

struct Fixture {
    test::ToolHarness h;
    test::ScriptedHttp http;
    EchoBackend search;
    tools::Tool tool = tools::web_tool();

    Fixture() {
        h.services.http = &http;
        h.services.search = &search;
        http.on("https://a.example/",
                test::response(200,
                               "<html><head><title>A</title></head>"
                               "<body><article><p>page a text</p>"
                               "</article></body></html>"));
    }

    tools::ToolResult call(std::string_view args) {
        return h.call(tool, json::parse(args).as_object());
    }
};

} // namespace

TEST_CASE("web with nothing to do says what to pass", "[tools][web]") {
    Fixture f;
    const auto r = f.call("{}");
    CHECK(r.is_error);
    CHECK(has(r.content, "pass `urls`"));
    CHECK(has(r.content, "`queries`"));
    CHECK(f.http.requests.empty());
    CHECK(f.search.asked.empty());
}

TEST_CASE("web refuses both urls and queries, and an empty list", "[tools][web]") {
    Fixture f;
    const auto both = f.call(R"({"urls":["https://a.example/"],"queries":["q"]})");
    CHECK(both.is_error);
    CHECK(has(both.content, "make two calls"));
    const auto shape = f.call(R"({"urls":[]})");
    CHECK(shape.is_error);
    CHECK(has(shape.content, "`urls` must be a list of 1–20"));
    CHECK(f.http.requests.empty());
    CHECK(f.search.asked.empty());
}

TEST_CASE("web fetches urls and searches queries", "[tools][web]") {
    Fixture f;
    const auto page = f.call(R"({"urls":["https://a.example/"]})");
    INFO(page.content);
    CHECK_FALSE(page.is_error);
    CHECK(has(page.content, "page a text"));
    const auto found = f.call(R"({"queries":["lol"]})");
    INFO(found.content);
    CHECK_FALSE(found.is_error);
    CHECK(has(found.content, "hit lol · https://r.example/lol"));
    CHECK(f.search.asked == std::vector<std::string>{"lol"});
    CHECK_FALSE(f.call(R"({"queries":["x"],"max":3})").is_error);
}

TEST_CASE("web reads null as absent, through the executor too", "[tools][web]") {
    Fixture f;
    const auto direct = f.call(R"({"urls":["https://a.example/"],"queries":null,"question":null,)"
                               R"("raw":null,"max":null})");
    INFO(direct.content);
    CHECK_FALSE(direct.is_error);
    CHECK(has(direct.content, "page a text"));

    tools::Registry registry;
    REQUIRE(registry.add(tools::web_tool()));
    tools::LocalExecutor exec(registry);
    const auto via = f.h.call(
        exec, "web", json::parse(R"({"urls":["https://a.example/"],"question":null,"raw":null})"));
    INFO(via.content);
    CHECK_FALSE(via.is_error);
    CHECK(has(via.content, "page a text"));
}

TEST_CASE("web is one flat schema with nothing required", "[tools][web]") {
    const auto t = tools::web_tool();
    CHECK(t.name == "web");
    const auto text = json::serialize(t.schema);
    CHECK_FALSE(has(text, "oneOf"));
    CHECK_FALSE(has(text, "anyOf"));
    CHECK_FALSE(t.schema.contains("required"));
    const auto& props = t.schema.at("properties").as_object();
    CHECK(props.at("urls").at("maxItems").as_int64() == 20);
    CHECK(props.at("queries").at("maxItems").as_int64() == 10);
}
