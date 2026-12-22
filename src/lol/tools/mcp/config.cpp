#include "lol/tools/mcp/config.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/mcp/formats.hpp"
#include "lol/tools/state.hpp"

#include <boost/json/value.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <set>
#include <utility>

namespace lol::tools::mcp {

namespace json = boost::json;

EnvLookup process_env() {
    return [](std::string_view name) -> std::optional<std::string> {
        const std::string key(name);
        const char* v =
            std::getenv(key.c_str()); // NOLINT(concurrency-mt-unsafe): read-only after start
        if (v == nullptr) {
            return std::nullopt;
        }
        return std::string(v);
    };
}

std::expected<std::string, std::string> expand(std::string_view text, const EnvLookup& env) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] != '$' || i + 1 >= text.size() || text[i + 1] != '{') {
            out.push_back(text[i++]);
            continue;
        }
        const auto close = text.find('}', i + 2);
        if (close == std::string_view::npos) {
            out.append(text.substr(i)); // no closing brace: literal text
            break;
        }
        const auto body = text.substr(i + 2, close - i - 2);
        const auto sep = body.find(":-");
        const auto name = body.substr(0, sep);
        const auto value = env(name);
        if (sep != std::string_view::npos) {
            out += (value && !value->empty()) ? *value : std::string(body.substr(sep + 2));
        } else if (value) {
            out += *value;
        } else {
            return std::unexpected(std::string(name));
        }
        i = close + 1;
    }
    return out;
}

namespace {

std::expected<std::string, std::string>
expand_field(const json::value& v, const EnvLookup& env, std::string& missing) {
    if (!v.is_string()) {
        return std::unexpected(std::string("must be a string"));
    }
    auto r = expand(v.get_string(), env);
    if (!r) {
        if (missing.empty()) {
            missing = r.error();
        }
        return std::string();
    }
    return *r;
}

std::expected<KeyValues, std::string> expand_map(const json::value* v,
                                                 const EnvLookup& env,
                                                 std::string& missing,
                                                 std::string_view what) {
    KeyValues out;
    if (v == nullptr) {
        return out;
    }
    if (!v->is_object()) {
        return std::unexpected(std::format("{} must be an object", what));
    }
    for (const auto& [k, val] : v->get_object()) {
        auto s = expand_field(val, env, missing);
        if (!s) {
            return std::unexpected(std::format("{}.{} {}", what, std::string_view(k), s.error()));
        }
        out.emplace_back(std::string(k), std::move(*s));
    }
    return out;
}

std::expected<ServerConfig, std::string> parse_server(std::string_view name,
                                                      const json::value& v,
                                                      const std::filesystem::path& source,
                                                      const EnvLookup& env) {
    if (!v.is_object()) {
        return std::unexpected(std::string("must be an object"));
    }
    const auto& o = v.get_object();
    ServerConfig c;
    c.name = std::string(name);
    c.source = source;
    std::string missing;
    std::string type;
    if (const auto* t = o.if_contains("type"); t != nullptr && t->is_string()) {
        type = std::string(t->get_string());
    }
    const auto* url = o.if_contains("url");
    if (type == "http" || type == "streamable-http" || type == "streamableHttp" ||
        (type.empty() && url != nullptr && o.if_contains("command") == nullptr)) {
        if (url == nullptr) {
            return std::unexpected(std::string("http server needs \"url\""));
        }
        c.kind = Kind::http;
        auto u = expand_field(*url, env, missing);
        if (!u) {
            return std::unexpected("url " + u.error());
        }
        c.url = std::move(*u);
        auto h = expand_map(o.if_contains("headers"), env, missing, "headers");
        if (!h) {
            return std::unexpected(h.error());
        }
        c.headers = std::move(*h);
    } else if (type == "sse") {
        return std::unexpected(
            std::string("the legacy SSE transport is not supported; use streamable http"));
    } else if (type.empty() || type == "stdio") {
        const auto* cmd = o.if_contains("command");
        if (cmd == nullptr) {
            return std::unexpected(std::string(R"(needs "command" (stdio) or "url" (http))"));
        }
        auto command = expand_field(*cmd, env, missing);
        // An unset ${VAR} empties the command but is not malformed: the server is kept and shown
        // down with the variable to export, so a same-named global server cannot take its place.
        if (!command || (command->empty() && missing.empty())) {
            return std::unexpected(std::string("command must be a non-empty string"));
        }
        c.command = std::move(*command);
        if (const auto* args = o.if_contains("args"); args != nullptr) {
            if (!args->is_array()) {
                return std::unexpected(std::string("args must be an array"));
            }
            for (const auto& a : args->get_array()) {
                auto s = expand_field(a, env, missing);
                if (!s) {
                    return std::unexpected("args " + s.error());
                }
                c.args.push_back(std::move(*s));
            }
        }
        auto e = expand_map(o.if_contains("env"), env, missing, "env");
        if (!e) {
            return std::unexpected(e.error());
        }
        c.env = std::move(*e);
        if (const auto* cwd = o.if_contains("cwd"); cwd != nullptr) {
            auto dir = expand_field(*cwd, env, missing);
            if (!dir) {
                return std::unexpected("cwd " + dir.error());
            }
            c.cwd = std::move(*dir);
        }
    } else {
        return std::unexpected(std::format("unknown type \"{}\"", type));
    }
    if (missing.starts_with("env:")) { // ${env:TOKEN}
        missing.erase(0, std::string_view("env:").size());
    }
    if (missing.contains(':')) { // ${input:token}, ${command:x}, {file:p}
        c.skip_reason = std::format("only its own editor or agent can fill in {} (fix: put the "
                                    "server in .mcp.json, with an env variable there)",
                                    missing);
    } else if (!missing.empty()) {
        c.skip_reason = std::format("missing env {} (fix: export {}=…)", missing, missing);
    }
    return c;
}

// A config file is a few KB; ~/.claude.json also holds every project's history.
constexpr std::size_t kMaxFile = 1024UZ * 1024;
constexpr std::size_t kMaxClaudeState = 64UZ * 1024 * 1024;

bool lols_own(const std::filesystem::path& file) {
    return file.filename() == ".mcp.json" ||
           (file.filename() == "mcp.json" && file.parent_path().filename() == ".lol");
}

// `env` with the names Cursor and VS Code put in `${…}`.
EnvLookup with_editor_names(const EnvLookup& env, const std::filesystem::path& root) {
    return [&env, &root](std::string_view name) -> std::optional<std::string> {
        if (name.starts_with("env:")) {
            return env(name.substr(4));
        }
        if (name == "workspaceFolder" && !root.empty()) {
            return root.string();
        }
        if (name == "workspaceFolderBasename" && !root.empty()) {
            return root.filename().string();
        }
        if (name == "userHome") {
            return env("HOME");
        }
        if (name == "pathSeparator" || name == "/") {
            return "/";
        }
        return env(name);
    };
}

struct Read {
    ServerConfig server;
    std::size_t file = 0;
};

struct FileContent {
    std::vector<Read> servers;
    std::vector<std::string> off;         // names switched off
    std::vector<std::string> turned_down; // names of .mcp.json servers, in Claude Code
    std::vector<std::string> problems;
    bool broken = false; // the file as a whole
};

FileContent read_config(std::string_view text,
                        const std::filesystem::path& source,
                        const EnvLookup& env,
                        const std::filesystem::path& root) {
    FileContent out;
    auto entries = entries_of(text, format_of(source), source, root, env);
    if (!entries) {
        out.problems.push_back(std::move(entries.error()));
        out.broken = true;
        return out;
    }
    const auto names = with_editor_names(env, root);
    for (auto& entry : *entries) {
        if (entry.turned_down) {
            out.turned_down.push_back(std::move(entry.name));
            continue;
        }
        if (entry.off) {
            out.off.push_back(std::move(entry.name));
            continue;
        }
        auto server = parse_server(entry.name, entry.server, source, names);
        if (!server) {
            out.problems.push_back(
                std::format("{}: server {}: {}", source.string(), entry.name, server.error()));
            continue;
        }
        server->local = entry.local;
        out.servers.push_back(Read{.server = std::move(*server)});
    }
    return out;
}

// What a server is, however two agents write it down: the URL, or the directory and the command
// line without npx's `-y` and an `@latest`. Empty: unknown, an unset ${VAR}.
std::string endpoint(const ServerConfig& c, const std::filesystem::path& root) {
    if (c.kind == Kind::http) {
        const auto end = c.url.find_last_not_of('/');
        return c.url.substr(0, end == std::string::npos ? 0 : end + 1);
    }
    if (c.command.empty()) {
        return {};
    }
    auto out = (root / c.cwd / "").lexically_normal().string() + '\0' +
               std::filesystem::path(c.command).filename().string();
    for (std::string_view arg : c.args) {
        if (arg == "-y" || arg == "--yes") {
            continue;
        }
        if (arg.ends_with("@latest")) {
            arg.remove_suffix(std::string_view("@latest").size());
        }
        out.push_back('\0');
        out += arg;
    }
    return out;
}

// `npx` is `/usr/bin/npx`, but two paths are two programs: one must not get the other's key.
bool same_program(const ServerConfig& a, const ServerConfig& b) {
    return a.command == b.command || !a.command.contains('/') || !b.command.contains('/');
}

KeyValues& credentials(ServerConfig& c) {
    return c.kind == Kind::http ? c.headers : c.env;
}

// `later` is the server `have` already is. true: merged; false: a second account on it.
bool merge(ServerConfig& have, ServerConfig& later) {
    auto& mine = credentials(have);
    auto& theirs = credentials(later);
    if (later.skip_reason.empty() && !have.skip_reason.empty()) { // it lacks something: the whole
        later.name = std::move(have.name);
        have = std::move(later);
        return true;
    }
    if (later.skip_reason.empty() && mine.empty()) {
        mine = std::move(theirs);
        return true;
    }
    return !later.skip_reason.empty() || theirs.empty() || theirs == mine;
}

} // namespace

ParseResult parse(std::string_view text,
                  const std::filesystem::path& source,
                  const EnvLookup& env,
                  const std::filesystem::path& root) {
    ParseResult out;
    auto content = read_config(text, source, env, root);
    (lols_own(source) ? out.errors : out.notes) = std::move(content.problems);
    for (auto& read : content.servers) {
        out.servers.push_back(std::move(read.server));
    }
    return out;
}

ParseResult load(std::span<const std::filesystem::path> files,
                 const EnvLookup& env,
                 const std::filesystem::path& root,
                 std::span<const ServerConfig> had) {
    ParseResult out;
    std::vector<Read> found;
    std::set<std::pair<Format, std::string>> off;
    for (std::size_t i = 0; i < files.size(); ++i) {
        const auto& file = files[i];
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec)) {
            continue;
        }
        auto& problems = lols_own(file) ? out.errors : out.notes;
        const auto format = format_of(file);
        auto text =
            read_file_upto(file, format == Format::claude_state ? kMaxClaudeState : kMaxFile);
        const auto body = text ? std::move(*text) : std::nullopt;
        FileContent content;
        if (body) {
            content = read_config(*body, file, env, root);
        } else {
            content.broken = true;
            problems.push_back(text
                                   ? std::format("{}: too large to be an MCP config", file.string())
                                   : std::move(text.error()));
        }
        std::ranges::move(content.problems, std::back_inserter(problems));
        for (const auto& server : had) {
            if (content.broken && server.source == file) {
                content.servers.push_back(Read{.server = server});
            }
        }
        for (auto& read : content.servers) {
            if (!off.contains({format, read.server.name})) {
                read.file = i;
                found.push_back(std::move(read));
            }
        }
        for (auto& name : content.off) {
            off.emplace(format, std::move(name));
        }
        for (const auto& name : content.turned_down) {
            const auto theirs = [&](const Read& read) {
                return read.server.name == name && read.server.source.filename() == ".mcp.json";
            };
            if (std::erase_if(found, theirs) > 0) {
                out.notes.push_back(std::format("{}: server {}: turned down in Claude Code ({})",
                                                (root / ".mcp.json").string(),
                                                name,
                                                file.string()));
            }
        }
    }
    std::ranges::stable_partition(found, [](const Read& read) { return read.server.local; });
    std::vector<std::pair<std::string, std::size_t>> endpoints; // of out.servers: what, which file
    for (auto& read : found) {
        auto what = endpoint(read.server, root);
        bool same = false;
        for (std::size_t i = 0; i < endpoints.size() && !same; ++i) {
            // Two entries of one file are two on purpose.
            same = !what.empty() && endpoints[i].first == what &&
                   endpoints[i].second != read.file && same_program(out.servers[i], read.server) &&
                   merge(out.servers[i], read.server);
        }
        if (same || std::ranges::contains(out.servers, read.server.name, &ServerConfig::name)) {
            continue;
        }
        endpoints.emplace_back(std::move(what), read.file);
        out.servers.push_back(std::move(read.server));
    }
    return out;
}

std::vector<std::filesystem::path> default_files(const std::filesystem::path& project_root,
                                                 const std::filesystem::path& home) {
    std::vector<std::filesystem::path> out;
    const auto add = [&out](const std::filesystem::path& dir, const std::vector<Place>& places) {
        for (const auto& place : places) {
            // Once, when home is the project.
            if (auto file = dir / place.path; !dir.empty() && !std::ranges::contains(out, file)) {
                out.push_back(std::move(file));
            }
        }
    };
    add(project_root, project_places());
    add(home, home_places());
    return out;
}

namespace {

void mix(std::string& acc, std::string_view field) {
    acc.append(field);
    acc.push_back('\0');
}

} // namespace

std::string config_hash(const ServerConfig& c) {
    std::string acc;
    mix(acc, c.name); // two accounts on one URL differ only in credentials, which are not hashed
    mix(acc, c.kind == Kind::stdio ? "stdio" : "http");
    mix(acc, c.command);
    // Each list is tagged and counted, so `args: ["MODE"]` and an env key MODE never collide.
    mix(acc, std::format("args:{}", c.args.size()));
    for (const auto& a : c.args) {
        mix(acc, a);
    }
    mix(acc, std::format("env:{}", c.env.size()));
    for (const auto& [k, v] : c.env) {
        mix(acc, k);
    }
    mix(acc, c.url);
    if (!c.cwd.empty()) {
        mix(acc, "cwd:" + c.cwd.string());
    }
    return std::format("{:016x}", hash_bytes(acc));
}

std::string fingerprint(const ServerConfig& c) {
    std::string acc = config_hash(c);
    for (const auto& [k, v] : c.env) {
        mix(acc, k);
        mix(acc, v);
    }
    for (const auto& [k, v] : c.headers) {
        mix(acc, k);
        mix(acc, v);
    }
    mix(acc, c.skip_reason);
    return std::format("{:016x}", hash_bytes(acc));
}

} // namespace lol::tools::mcp
