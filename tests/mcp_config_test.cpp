#include "lol/tools/mcp/config.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <thread>

using namespace lol::tools::mcp;

namespace {

EnvLookup env_of(std::map<std::string, std::string, std::less<>> vars) {
    return [vars = std::move(vars)](std::string_view name) -> std::optional<std::string> {
        const auto it = vars.find(name);
        if (it == vars.end()) {
            return std::nullopt;
        }
        return it->second;
    };
}

} // namespace

TEST_CASE("mcp config: an unset plain ${VAR} names the variable", "[tools][mcp]") {
    const auto r = expand("Bearer ${TOKEN}", env_of({}));
    REQUIRE_FALSE(r);
    CHECK(r.error() == "TOKEN");
}

TEST_CASE("mcp config: ${VAR} and ${VAR:-default} expand in one pass", "[tools][mcp]") {
    const auto env = env_of({{"A", "1"}, {"EMPTY", ""}});
    CHECK(expand("x${A}y", env).value() == "x1y");
    CHECK(expand("${B:-dflt}", env).value() == "dflt");
    CHECK(expand("${EMPTY:-used}", env).value() == "used");
    CHECK(expand("$A ${", env).value() == "$A ${"); // no braces / unterminated: literal
    // A nested default is taken literally up to the first brace: linear, never quadratic.
    CHECK(expand("${B:-${A}}", env).value() == "${A}");
}

TEST_CASE("mcp config: malformed entries are reported, good ones kept", "[tools][mcp]") {
    const auto r = parse(R"({"mcpServers": {
        "nocmd": {"args": []},
        "badtype": {"type": "carrier-pigeon"},
        "legacy": {"type": "sse", "url": "http://x"},
        "ok": {"command": "srv", "args": ["--a"], "env": {"K": "v"}}
    }})",
                         "/p/.mcp.json",
                         env_of({}));
    REQUIRE(r.servers.size() == 1);
    CHECK(r.servers[0].name == "ok");
    CHECK(r.servers[0].args == std::vector<std::string>{"--a"});
    CHECK(r.errors.size() == 3);
    CHECK(parse("not json", "/p/.mcp.json", env_of({})).errors.size() == 1);
}

TEST_CASE("mcp config: a file that is no JSON is named with its line and column", "[tools][mcp]") {
    const auto r = parse("{\n  \"mcpServers\": {\n    \"x\": { \"command\": \"echo\", }\n  }\n}\n",
                         "/p/.mcp.json",
                         env_of({}));
    REQUIRE(r.errors.size() == 1);
    CAPTURE(r.errors[0]);
    CHECK(r.errors[0].starts_with("/p/.mcp.json:3:31: not JSON: "));
    CHECK_FALSE(r.errors[0].contains('\n'));
    const auto cut = parse("{\"mcpServers\": {", "/p/.mcp.json", env_of({}));
    REQUIRE(cut.errors.size() == 1);
    CHECK(cut.errors[0].starts_with("/p/.mcp.json:1:17: not JSON: "));
}

TEST_CASE("mcp config: a missing env var marks the server down with the fix", "[tools][mcp]") {
    const auto r = parse(
        R"({"mcpServers": {"gh": {"command": "gh-mcp", "env": {"GITHUB_TOKEN": "${GH_TOKEN}"}}}})",
        "/p/.mcp.json",
        env_of({}));
    REQUIRE(r.servers.size() == 1);
    CHECK(r.servers[0].skip_reason == "missing env GH_TOKEN (fix: export GH_TOKEN=…)");
}

TEST_CASE("mcp config: an unset ${VAR} as the command keeps the server, down, ahead of a "
          "global one",
          "[tools][mcp]") {
    const lol::test::TempDir dir;
    const auto project =
        put(dir, "repo/.mcp.json", R"({"mcpServers": {"db": {"command": "${MCP_COMMAND}"}}})");
    const auto global =
        put(dir, "home/.lol/mcp.json", R"({"mcpServers": {"db": {"command": "global-db"}}})");
    const std::vector<std::filesystem::path> files{project, global};
    const auto r = load(files, env_of({}));
    CHECK(r.errors.empty());
    REQUIRE(r.servers.size() == 1);
    CHECK(r.servers[0].source == project);
    CHECK(r.servers[0].skip_reason == "missing env MCP_COMMAND (fix: export MCP_COMMAND=…)");
    CHECK(parse(R"({"mcpServers": {"x": {"command": ""}}})", "/p/.mcp.json", env_of({}))
              .errors.size() == 1);
}

TEST_CASE("mcp config: http servers by type or by url", "[tools][mcp]") {
    const auto r = parse(R"({"mcpServers": {
        "a": {"type": "http", "url": "https://a/mcp", "headers": {"Authorization": "Bearer ${T}"}},
        "b": {"url": "https://b/mcp"}
    }})",
                         "/p/.mcp.json",
                         env_of({{"T", "tok"}}));
    REQUIRE(r.servers.size() == 2);
    CHECK(r.servers[0].kind == Kind::http);
    CHECK(r.servers[0].headers.front().second == "Bearer tok");
    CHECK(r.servers[1].kind == Kind::http);
}

TEST_CASE("mcp config: project beats global; the first file wins per name", "[tools][mcp]") {
    const lol::test::TempDir dir;
    const auto project =
        put(dir, "repo/.mcp.json", R"({"mcpServers": {"db": {"command": "project-db"}}})");
    const auto global =
        put(dir,
            "home/.lol/mcp.json",
            R"({"mcpServers": {"db": {"command": "global-db"}, "web": {"command": "w"}}})");
    const auto claude =
        put(dir,
            "home/.claude.json",
            R"({"mcpServers": {"web": {"command": "claude-w"}, "z": {"command": "z"}}})");
    const auto files = default_files(dir / "repo", dir / "home");
    REQUIRE(files == std::vector<std::filesystem::path>{project, global, claude});
    const auto r = load(files, env_of({}));
    CHECK(r.errors.empty());
    REQUIRE(r.servers.size() == 3);
    CHECK(r.servers[0].command == "project-db");
    CHECK(r.servers[1].command == "w");
    CHECK(r.servers[2].name == "z");
}

TEST_CASE("mcp config: the cache hash ignores env values; the fingerprint does not",
          "[tools][mcp]") {
    ServerConfig a;
    a.name = "s";
    a.command = "srv";
    a.env = {{"TOKEN", "one"}};
    auto b = a;
    b.env = {{"TOKEN", "two"}};
    CHECK(config_hash(a) == config_hash(b));
    CHECK(fingerprint(a) != fingerprint(b));
    auto c = a;
    c.args = {"--other"};
    CHECK(config_hash(a) != config_hash(c));
}

TEST_CASE("mcp config: an argument and an env key with the same text hash differently",
          "[tools][mcp]") {
    ServerConfig arg;
    arg.name = "s";
    arg.command = "srv";
    arg.args = {"MODE"};
    ServerConfig env = arg;
    env.args.clear();
    env.env = {{"MODE", "prod"}};
    CHECK(config_hash(arg) != config_hash(env));
}

TEST_CASE("mcp config: ConfigWatch sees create, edit and delete", "[tools][mcp]") {
    const lol::test::TempDir dir;
    const auto f = dir / ".mcp.json";
    ConfigWatch w({f});
    CHECK(w.changed()); // the first call always reports
    CHECK_FALSE(w.changed());
    put(dir, ".mcp.json", R"({"mcpServers": {}})");
    CHECK(w.changed());
    CHECK_FALSE(w.changed());
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    put(dir, ".mcp.json", R"({"mcpServers": {"a": {"command": "x"}}})");
    CHECK(w.changed());
    std::filesystem::remove(f);
    CHECK(w.changed());
}
