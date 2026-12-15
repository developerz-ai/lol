#include "lol/tools/mcp/ids.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace lol::tools::mcp;

namespace {

const std::vector<ServerRef> kServers{
    {.id = "docs_api", .label = "Docs API"},
    {.id = "docs_web", .label = "docs-web"},
    {.id = "github", .label = "GitHub"},
};

} // namespace

TEST_CASE("mcp ids: unknown and ambiguous servers are refused with the candidates",
          "[tools][mcp]") {
    const auto unknown = resolve_server("jira", kServers);
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error() ==
          "no MCP server `jira`; servers: docs_api, docs_web, github (mcp_list_tools lists them)");
    const auto ambiguous = resolve_server("docs", kServers);
    REQUIRE_FALSE(ambiguous);
    CHECK(ambiguous.error().find("ambiguous") != std::string::npos);
    CHECK(ambiguous.error().find("docs_api, docs_web") != std::string::npos);
    const auto none = resolve_server("x", {});
    REQUIRE_FALSE(none);
    CHECK(none.error().find("none configured") != std::string::npos);
}

TEST_CASE("mcp ids: placeholders are refused with what to copy", "[tools][mcp]") {
    for (const auto* bad : {"", "<server>", "?", "..."}) {
        INFO(bad);
        const auto r = resolve_server(bad, kServers);
        REQUIRE_FALSE(r);
        CHECK(r.error().find("copy one from mcp_list_tools") != std::string::npos);
    }
    for (const auto* bad : {"", "<tool_name>", "?", "list issues", "tool_name"}) {
        INFO(bad);
        const auto r = check_tool_name(bad);
        REQUIRE_FALSE(r);
        CHECK(r.error().find("copy a name from mcp_list_tools") != std::string::npos);
    }
}

TEST_CASE("mcp ids: lol's own tools are called directly", "[tools][mcp]") {
    for (const auto* own : {"read", "bash", "web", "pr_write", "mcp_call"}) {
        INFO(own);
        const auto r = check_tool_name(own);
        REQUIRE_FALSE(r);
        CHECK(r.error() == std::string("`") + own + "` is a lol tool: call it directly");
    }
    CHECK(check_tool_name("list_issues"));
    CHECK(check_tool_name("files.read")); // a dot is legal in an MCP tool name
}

TEST_CASE("mcp ids: a not-found server.tool name gets the split hint", "[tools][mcp]") {
    CHECK(split_hint("github.list_issues").find("put the server in `server`") != std::string::npos);
    CHECK(split_hint("github__list_issues").find("put the server in `server`") !=
          std::string::npos);
    CHECK(split_hint("list_issues").empty());
}

TEST_CASE("mcp ids: exact id, slug, label, then a unique token subset", "[tools][mcp]") {
    CHECK(slug("My-Server.v2") == "my_server_v2");
    CHECK(slug("") == "server");
    CHECK(resolve_server("github", kServers) == "github");
    CHECK(resolve_server("docs-api", kServers) == "docs_api"); // `-` is `_`
    CHECK(resolve_server("GITHUB", kServers) == "github");     // slug of the input
    CHECK(resolve_server("Docs API", kServers) == "docs_api"); // the label
    CHECK(resolve_server("web", kServers) == "docs_web");      // unique token
    CHECK(resolve_server("api docs", kServers) == "docs_api");
}
