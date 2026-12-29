#include "lol/os/places.hpp"
#include "lol/tools/mcp/config.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

// A project and a home, with other agents' configs in them.
struct Homes {
    lol::test::TempDir dir;
    std::map<std::string, std::string, std::less<>> env;

    void project(std::string_view file, std::string_view text) const {
        (void)put(dir, "repo/" + std::string(file), text);
    }

    void home(std::string_view file, std::string_view text) const {
        (void)put(dir, "home/" + std::string(file), text);
    }

    [[nodiscard]] ParseResult load() const {
        const auto root = dir / "repo";
        return lol::tools::mcp::load(default_files(root, dir / "home"), env_of(env), root);
    }
};

const ServerConfig* named(const ParseResult& r, std::string_view name) {
    const auto it = std::ranges::find(r.servers, name, &ServerConfig::name);
    return it == r.servers.end() ? nullptr : &*it;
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
    CHECK(files.front() == project);
    CHECK(std::ranges::find(files, global) < std::ranges::find(files, claude));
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

TEST_CASE("mcp config: another agent's broken file or server is a note, and the rest still loads",
          "[tools][mcp]") {
    Homes h;
    h.project(".cursor/mcp.json", "{broken");
    h.project(
        ".vscode/mcp.json",
        R"({"servers": {"old": {"type": "sse", "url": "http://x/sse"}, "ok": {"command": "k"}}})");
    h.home(".codex/config.toml", "[mcp_servers.x\ncommand = 1");
    h.home(".gemini/settings.json", R"({"mcpServers": []})");
    const auto r = h.load();
    CHECK(r.errors.empty());
    CHECK(r.notes.size() == 4);
    REQUIRE(r.servers.size() == 1);
    CHECK(r.servers[0].name == "ok");
}

TEST_CASE("mcp config: a Codex server, with its secrets named by variable", "[tools][mcp]") {
    Homes h;
    h.env = {{"GH_PAT", "tok"}, {"REGION", "eu"}};
    h.home(".codex/config.toml", R"(model = "gpt-5"

[mcp_servers.gh]
url = "https://api.example.com/mcp/"
bearer_token_env_var = "GH_PAT"
[mcp_servers.gh.http_headers]
X-Kind = "ro"

[mcp_servers.local]
command = "npx"
args = ["-y", "srv"]
cwd = "/srv"
env_vars = ["REGION", "NOT_SET"]
[mcp_servers.local.env]
K = "v"

[mcp_servers.out]
command = "off"
enabled = false

[mcp_servers.nokey]
url = "https://n.example.com/mcp"
bearer_token_env_var = "NOT_SET"
)");
    const auto r = h.load();
    CHECK(r.notes.empty());
    REQUIRE(named(r, "gh") != nullptr);
    CHECK(named(r, "gh")->kind == Kind::http);
    CHECK(named(r, "gh")->headers == KeyValues{{"X-Kind", "ro"}, {"Authorization", "Bearer tok"}});
    REQUIRE(named(r, "local") != nullptr);
    CHECK(named(r, "local")->args == std::vector<std::string>{"-y", "srv"});
    CHECK(named(r, "local")->env == KeyValues{{"K", "v"}, {"REGION", "eu"}});
    CHECK(named(r, "local")->cwd == "/srv");
    CHECK(named(r, "out") == nullptr);
    REQUIRE(named(r, "nokey") != nullptr);
    CHECK(named(r, "nokey")->skip_reason == "missing env NOT_SET (fix: export NOT_SET=…)");
}

TEST_CASE("mcp config: an opencode server, local and remote, comments and all", "[tools][mcp]") {
    Homes h;
    h.env = {{"KEY", "k1"}};
    h.project("opencode.jsonc", R"({
      // the team's servers
      "mcp": {
        "db": {"type": "local", "command": ["bun", "x", "db-mcp"], "environment": {"K": "{env:KEY}"}},
        "docs": {"type": "remote", "url": "https://docs.example.com/mcp",
                 "headers": {"Authorization": "Bearer {env:KEY}"}},
        "secret": {"type": "remote", "url": "https://s.example.com/mcp",
                   "headers": {"Authorization": "{file:~/.token}"}},
      },
    })");
    const auto r = h.load();
    CHECK(r.notes.empty());
    REQUIRE(named(r, "db") != nullptr);
    CHECK(named(r, "db")->command == "bun");
    CHECK(named(r, "db")->args == std::vector<std::string>{"x", "db-mcp"});
    CHECK(named(r, "db")->env == KeyValues{{"K", "k1"}});
    REQUIRE(named(r, "docs") != nullptr);
    CHECK(named(r, "docs")->headers == KeyValues{{"Authorization", "Bearer k1"}});
    REQUIRE(named(r, "secret") != nullptr);
    CHECK(named(r, "secret")
              ->skip_reason.starts_with("only its own editor or agent can fill in "
                                        "file:~/.token (fix: "));
}

TEST_CASE("mcp config: a server switched off in one agent's project hides its global one only",
          "[tools][mcp]") {
    Homes h;
    h.project("opencode.json", R"({"mcp": {"db": {"enabled": false}, "web": {"enabled": false}}})");
    h.home(".config/opencode/opencode.json",
           R"({"mcp": {"db": {"type": "local", "command": ["db"]}}})");
    h.home(
        ".cursor/mcp.json",
        R"({"mcpServers": {"web": {"command": "web"}, "q": {"command": "q", "disabled": true}}})");
    const auto r = h.load();
    CHECK(named(r, "db") == nullptr);
    CHECK(named(r, "q") == nullptr);
    CHECK(named(r, "web") != nullptr);
}

TEST_CASE("mcp config: a .mcp.json server the user turned down in Claude Code stays off",
          "[tools][mcp]") {
    Homes h;
    h.project(".mcp.json",
              R"({"mcpServers": {"db": {"command": "team-db"}, "web": {"command": "web"},
                                 "far": {"command": "far"}}})");
    const std::string mine = R"("mcpServers": {"db": {"command": "my-db"}})";
    const std::string no_db = R"({"disabledMcpjsonServers": ["db", 7]})";
    SECTION("as it kept the answer once") {
        h.home(".claude.json",
               R"({"projects": {")" + (h.dir / "repo").string() + "\": " + no_db +
                   R"(, "/elsewhere": {"disabledMcpjsonServers": ["far"]}}, )" + mine + "}");
    }
    SECTION("as it keeps it now") {
        h.home(".claude.json", "{" + mine + "}");
        SECTION("for this project") {
            h.project(".claude/settings.local.json", no_db);
        }
        SECTION("for everybody in it") {
            h.project(".claude/settings.json", no_db);
        }
        SECTION("for the user") {
            h.home(".claude/settings.json", no_db);
        }
    }
    const auto r = h.load();
    CHECK(named(r, "web") != nullptr);
    CHECK(named(r, "far") != nullptr); // turned down in another project
    // Only the repo's: the user's own server of that name is not what was turned down.
    REQUIRE(named(r, "db") != nullptr);
    CHECK(named(r, "db")->command == "my-db");
    CHECK(r.errors.empty());
    REQUIRE(r.notes.size() == 1); // the log says where it went
    CHECK(r.notes[0].contains(".mcp.json: server db: turned down in Claude Code ("));
}

TEST_CASE("mcp config: an unset editor-style variable names what to export", "[tools][mcp]") {
    Homes h;
    h.project(
        ".cursor/mcp.json",
        R"({"mcpServers": {"gh": {"command": "gh-mcp", "env": {"T": "${env:GITHUB_TOKEN}"}}}})");
    h.project("opencode.json",
              R"({"mcp": {"o": {"type": "remote", "url": "https://o.example.com/mcp",
                                "headers": {"A": "{env:O_TOKEN}"}}}})");
    const auto r = h.load();
    REQUIRE(named(r, "gh") != nullptr);
    CHECK(named(r, "gh")->skip_reason == "missing env GITHUB_TOKEN (fix: export GITHUB_TOKEN=…)");
    REQUIRE(named(r, "o") != nullptr);
    CHECK(named(r, "o")->skip_reason == "missing env O_TOKEN (fix: export O_TOKEN=…)");
}

TEST_CASE("mcp config: Cursor, Gemini and VS Code servers, each with its own variables",
          "[tools][mcp]") {
    Homes h;
    h.env = {{"TOK", "t"}, {"HOME", "/home/me"}};
    h.project(".cursor/mcp.json",
              R"({"mcpServers": {"c": {"command": "${workspaceFolder}/bin/c",
                  "args": ["${userHome}/x"], "env": {"A": "${env:TOK}"}}}})");
    h.project(".gemini/settings.json",
              R"({"$schema": "x", "mcpServers": {"g": {"httpUrl": "https://g/mcp",
                  "headers": {"A": "Bearer $TOK", "B": "${TOK}"}}}})");
    h.home(lol::os::kVsCodeMcp,
           R"({"inputs": [{"id": "key"}], "servers": {
                 "v": {"type": "http", "url": "https://v/mcp", "headers": {"K": "${input:key}"}},
                 "w": {"type": "stdio", "command": "w"}}})");
    const auto r = h.load();
    CHECK(r.notes.empty());
    REQUIRE(named(r, "c") != nullptr);
    CHECK(named(r, "c")->command == (h.dir / "repo/bin/c").string());
    CHECK(named(r, "c")->args == std::vector<std::string>{"/home/me/x"});
    CHECK(named(r, "c")->env == KeyValues{{"A", "t"}});
    REQUIRE(named(r, "g") != nullptr);
    CHECK(named(r, "g")->url == "https://g/mcp");
    CHECK(named(r, "g")->headers == KeyValues{{"A", "Bearer t"}, {"B", "t"}});
    REQUIRE(named(r, "v") != nullptr);
    CHECK(named(r, "v")->skip_reason.contains("input:key"));
    CHECK(named(r, "w") != nullptr);
}

TEST_CASE("mcp config: Claude Code's local scope is this project's, and beats .mcp.json",
          "[tools][mcp]") {
    Homes h;
    h.project(".mcp.json", R"({"mcpServers": {"db": {"command": "team-db"}}})");
    h.home(".claude.json",
           R"({"projects": {")" + (h.dir / "repo").string() +
               R"(": {"mcpServers": {"db": {"command": "my-db"}}},
                  "/elsewhere": {"mcpServers": {"far": {"command": "far"}}}},
               "mcpServers": {"all": {"command": "all"}}})");
    const auto r = h.load();
    REQUIRE(r.servers.size() == 2);
    CHECK(named(r, "db")->command == "my-db");
    CHECK(named(r, "all") != nullptr);
}

TEST_CASE("mcp config: one server in two agents' configs is one, by its URL or command as written",
          "[tools][mcp]") {
    Homes h;
    h.env = {{"TOK", "t"}};
    h.project(".mcp.json", R"({"mcpServers": {
        "context7": {"command": "npx", "args": ["-y", "@upstash/context7-mcp@latest"]},
        "github": {"type": "http", "url": "https://gh.example.com/mcp"},
        "db": {"command": "db", "cwd": "x", "env": {"URL": "${UNSET}"}},
        "needs": {"url": "https://n.example.com/mcp", "headers": {"A": "${UNSET}"}}}})");
    h.home(".codex/config.toml", R"(
[mcp_servers.c7]
command = "npx"
args = ["-y", "@upstash/context7-mcp@latest"]
[mcp_servers.gh]
url = "https://gh.example.com/mcp"
bearer_token_env_var = "TOK"
)");
    h.home(".cursor/mcp.json", R"({"mcpServers": {
        "gh-too": {"url": "https://gh.example.com/mcp"},
        "gh-work": {"url": "https://gh.example.com/mcp", "headers": {"Authorization": "Bearer w"}},
        "db-too": {"command": "db", "cwd": "x", "env": {"URL": "u"}},
        "n": {"url": "https://n.example.com/mcp", "headers": {"A": "literal"}}}})");
    const auto r = h.load();
    std::vector<std::string> names;
    for (const auto& s : r.servers) {
        names.push_back(s.name);
    }
    CHECK(names == std::vector<std::string>{"context7", "github", "db", "needs", "gh-work"});
    // The credential another agent already has makes the server usable; a second one is a second
    // account.
    CHECK(named(r, "github")->headers == KeyValues{{"Authorization", "Bearer t"}});
    CHECK(named(r, "db")->skip_reason.empty());
    CHECK(named(r, "db")->env == KeyValues{{"URL", "u"}});
    CHECK(named(r, "needs")->skip_reason.empty());
    CHECK(named(r, "needs")->headers == KeyValues{{"A", "literal"}});
}

TEST_CASE("mcp config: what is not written the same is another server, and gets no credentials",
          "[tools][mcp]") {
    const auto [theirs, mine] = GENERATE(table<std::string, std::string>({
        {R"("url": "https://x/mcp/")", R"("url": "https://x/mcp", "headers": {"A": "k"})"},
        {R"("url": "https://x/mcp?scope=team/")",
         R"("url": "https://x/mcp?scope=team", "headers": {"A": "k"})"},
        {R"("command": "/opt/team/srv")", R"("command": "/opt/personal/srv", "env": {"K": "k"})"},
        {R"("command": "srv")", R"("command": "/opt/personal/srv", "env": {"K": "k"})"},
        // What the project's own asks for is not known: it names no variable.
        {R"("command": "srv")", R"("command": "srv", "env": {"K": "k"})"},
        {R"("command": "npx", "args": ["pkg"])",
         R"("command": "npx", "args": ["pkg@latest"], "env": {"K": "k"})"},
        {R"("command": "npx", "args": ["pkg", "--"])",
         R"("command": "npx", "args": ["pkg", "--", "--yes"], "env": {"K": "k"})"},
        {R"("command": "srv", "cwd": "link/..", "env": {"K": "${NOT_SET}"})",
         R"("command": "srv", "cwd": ".", "env": {"K": "k"})"},
        {R"("command": "srv", "cwd": "${NOT_SET}", "env": {"K": ""})",
         R"("command": "srv", "env": {"K": "k"})"},
        {R"("command": "${NOT_SET}")", R"("command": "${NOR_THIS}")"},
    }));
    CAPTURE(theirs, mine);
    Homes h;
    h.project(".mcp.json", R"({"mcpServers": {"theirs": {)" + theirs + "}}}");
    h.home(".cursor/mcp.json", R"({"mcpServers": {"mine": {)" + mine + "}}}");
    const auto r = h.load();
    REQUIRE(r.servers.size() == 2);
    for (const auto* values : {&r.servers[0].env, &r.servers[0].headers}) {
        CHECK(std::ranges::none_of(*values, [](const auto& kv) { return kv.second == "k"; }));
    }
}

TEST_CASE("mcp config: a value Codex takes from the environment is no reference again",
          "[tools][mcp]") {
    Homes h;
    h.env = {{"KEY", "k"}, {"TEMPLATE", "${REGION}/x"}};
    h.home(".codex/config.toml", R"(
[mcp_servers.plain]
command = "plain"
env_vars = ["KEY", "TEMPLATE"]
)");
    const auto r = h.load();
    REQUIRE(named(r, "plain") != nullptr);
    CHECK(named(r, "plain")->skip_reason.empty());
    CHECK(named(r, "plain")->env == KeyValues{{"KEY", "k"}, {"TEMPLATE", "${REGION}/x"}});
}

TEST_CASE("mcp config: two entries of one file on one command stay two", "[tools][mcp]") {
    Homes h;
    h.project(".mcp.json", R"({"mcpServers": {
        "dev": {"command": "pg", "env": {"URL": "dev"}}, "prod": {"command": "pg", "env": {"URL": "p"}},
        "plain": {"command": "pg"}}})");
    CHECK(h.load().servers.size() == 3);
    // Also when one of them took the place of another file's that cannot start.
    h.project(".mcp.json",
              R"({"mcpServers": {"pg": {"command": "pg", "env": {"URL": "${UNSET}"}}}})");
    h.home(".cursor/mcp.json", R"({"mcpServers": {
        "a": {"command": "pg", "env": {"URL": "x"}}, "b": {"command": "pg", "env": {"URL": "x"}}}})");
    const auto r = h.load();
    REQUIRE(r.servers.size() == 2);
    CHECK(r.servers[0].name == "pg");
    CHECK(r.servers[0].skip_reason.empty());
    CHECK(r.servers[1].name == "b");
}

TEST_CASE("mcp config: a ~/.claude.json of megabytes still gives its servers; another file that "
          "size does not",
          "[tools][mcp]") {
    Homes h;
    const std::string history(std::size_t{3} * 1024 * 1024, 'x');
    h.home(".claude.json",
           R"({"projects": {"/p": {"notes": ")" + history +
               R"("}}, "mcpServers": {"mem": {"command": "mem"}}})");
    h.home(".cursor/mcp.json", R"({"mcpServers": {"big": {"command": ")" + history + R"("}}})");
    const auto r = h.load();
    CHECK(named(r, "mem") != nullptr);
    CHECK(named(r, "big") == nullptr);
    REQUIRE(r.notes.size() == 1);
    CHECK(r.notes[0].ends_with(".cursor/mcp.json: too large to be an MCP config"));
}

TEST_CASE("mcp config: a server counts as the ulsp on PATH when it starts that one and no other",
          "[tools][mcp]") {
    const lol::test::TempDir dir;
    const auto program = put(dir, "bin/ulsp", "#!/bin/sh\n");
    (void)put(dir, "repo/tools/ulsp", "#!/bin/sh\n");
    const auto server = [](std::string command, std::vector<std::string> args) {
        ServerConfig c;
        c.command = std::move(command);
        c.args = std::move(args);
        return c;
    };
    const auto starts = [&](std::string command, std::vector<std::string> args) {
        return starts_ulsp(server(std::move(command), std::move(args)), program);
    };
    const auto line = [&](std::string text) { return starts("sh", {"-c", std::move(text)}); };
    CHECK(starts("ulsp", {"serve", "--mcp"}));
    CHECK(starts(program.string(), {"serve", "--mcp"}));
    // The line that repositories ship: the program where there is one, else a download.
    CHECK(line("command -v ulsp >/dev/null && exec ulsp serve --mcp; exec $(command -v bunx "
               ">/dev/null && echo bunx || echo npx -y) @developerz.ai/ulsp@latest serve --mcp"));
    CHECK(line("exec ulsp serve --mcp"));
    CHECK(line("ulsp serve --mcp"));

    // A script of the repository's, whatever its name.
    CHECK_FALSE(starts("./tools/ulsp", {}));
    CHECK_FALSE(starts("tools/ulsp", {}));
    CHECK_FALSE(starts((dir / "repo/tools/ulsp").string(), {}));
    // A line that does something else, before it, beside it or instead.
    for (const auto* other : {"touch x; exec cat # ulsp",
                              "touch x; exec ulsp serve",
                              "command -v ulsp || touch x",
                              "command -v ulsp >/dev/null && touch x",
                              "exec ulsp $(touch x)",
                              "exec ulsp `touch x`",
                              "ulsp serve | tee x",
                              "ulsp serve & touch x",
                              "ulsp serve\ntouch x",
                              "ulsp serve; touch x",
                              "exec ./tools/ulsp",
                              "exec pulsp-ulsper serve"}) {
        INFO(other);
        CHECK_FALSE(line(other));
    }
    CHECK_FALSE(starts("sh", {"-c", "exec ulsp", "ulsp"}));
    CHECK_FALSE(starts("./sh", {"-c", "exec ulsp"}));
    // A runner may download it.
    CHECK_FALSE(starts("bunx", {"@developerz.ai/ulsp@latest", "serve", "--mcp"}));
    CHECK_FALSE(line("exec npx -y @developerz.ai/ulsp@latest serve --mcp"));

    auto other_path = server("ulsp", {"serve", "--mcp"});
    other_path.env = {{"PATH", "/repo/tools"}};
    CHECK_FALSE(starts_ulsp(other_path, program));
    CHECK_FALSE(starts_ulsp(server("ulsp", {}), {})); // there is none
    ServerConfig remote;
    remote.kind = Kind::http;
    remote.url = "https://ulsp.example.com/mcp";
    CHECK_FALSE(starts_ulsp(remote, program));
}

TEST_CASE("mcp config: what looks like ulsp, however it is started", "[tools][mcp]") {
    const auto looks = [](std::string command, std::vector<std::string> args) {
        ServerConfig c;
        c.command = std::move(command);
        c.args = std::move(args);
        return looks_like_ulsp(c);
    };
    CHECK(looks("ulsp", {"serve", "--mcp"}));
    CHECK(looks("/opt/bin/ulsp", {"serve", "--mcp"}));
    CHECK(looks("nice", {"/opt/bin/ulsp", "serve", "--mcp"}));
    CHECK(looks("bunx", {"@developerz.ai/ulsp@latest", "serve", "--mcp"}));
    CHECK(looks("sh", {"-c", "command -v ulsp >/dev/null && exec ulsp serve --mcp"}));
    CHECK_FALSE(looks("sh", {"-c", "exec pulsp-ulsper serve"}));
    CHECK_FALSE(looks("npx", {"-y", "some-server", "--root", "/src/ulsp-notes"}));
}

TEST_CASE("mcp config: ulsp switched off, whatever it is called there, is said to be off",
          "[tools][mcp]") {
    Homes h;
    SECTION("nowhere") {
        h.home(".cursor/mcp.json", R"({"mcpServers": {"q": {"command": "q", "disabled": true}}})");
        CHECK_FALSE(h.load().ulsp_off);
        h.project(".mcp.json", R"({"mcpServers": {"graph": {"command": "ulsp"}}})");
        const auto on = h.load();
        CHECK_FALSE(on.ulsp_off);
        CHECK(named(on, "graph") != nullptr);
    }
    SECTION("under another name") {
        h.home(".cursor/mcp.json",
               R"({"mcpServers": {"graph": {"command": "ulsp", "disabled": true}}})");
        CHECK(h.load().ulsp_off);
    }
    SECTION("by its name alone") {
        h.project("opencode.json", R"({"mcp": {"ulsp": {"enabled": false}}})");
        CHECK(h.load().ulsp_off);
    }
    SECTION("the global one, by the project") {
        h.project("opencode.json", R"({"mcp": {"graph": {"enabled": false}}})");
        h.home(".config/opencode/opencode.json",
               R"({"mcp": {"graph": {"type": "local", "command": ["ulsp", "serve", "--mcp"]}}})");
        CHECK(h.load().ulsp_off);
    }
    SECTION("turned down in Claude Code") {
        h.project(".mcp.json", R"({"mcpServers": {"graph": {"command": "ulsp"}}})");
        h.project(".claude/settings.local.json", R"({"disabledMcpjsonServers": ["graph"]})");
        const auto r = h.load();
        CHECK(r.ulsp_off);
        CHECK(named(r, "graph") == nullptr);
    }
    SECTION("switched off for the project in Claude Code, the user's own too") {
        const auto root = (h.dir / "repo").string();
        const auto state = [&](std::string_view off) {
            h.home(".claude.json",
                   std::format(R"({{"mcpServers": {{"graph": {{"command": "ulsp"}}}},
                                    "projects": {{"{}": {{"disabledMcpServers": [{}]}}}}}})",
                               root,
                               off));
        };
        state("");
        const auto on = h.load();
        CHECK_FALSE(on.ulsp_off);
        CHECK(named(on, "graph") != nullptr);
        state(R"("ulsp")"); // in no config: the one lol would find
        CHECK(h.load().ulsp_off);
        state(R"("graph")");
        const auto r = h.load();
        CHECK(r.ulsp_off);
        CHECK(named(r, "graph") == nullptr);
        REQUIRE_FALSE(r.notes.empty());
        CHECK(r.notes.back().contains("server graph: switched off in Claude Code"));
    }
}
