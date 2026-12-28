#include "lol/tools/mcp/config.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/mcp/formats.hpp"
#include "lol/tools/state.hpp"

#include <boost/json/value.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <ranges>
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
        return std::string(v.get_string()); // as written: no value equals it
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
        // An unset ${VAR} is not malformed: the server is kept and shown down with the variable to
        // export, so a same-named global server cannot take its place.
        if (!command || command->empty()) {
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

constexpr std::string_view kUlsp = "ulsp";

// `ulsp` as a word of its own: no part of a longer name, nor of a directory's or a package's.
bool has_word(std::string_view text) {
    const auto in_name = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view("_-./@").contains(c);
    };
    for (auto at = text.find(kUlsp); at != std::string_view::npos; at = text.find(kUlsp, at + 1)) {
        const auto end = at + kUlsp.size();
        if ((at == 0 || !in_name(text[at - 1])) && (end == text.size() || !in_name(text[end]))) {
            return true;
        }
    }
    return false;
}

// `[command -v ulsp >/dev/null &&] [exec] ulsp <words>`: the shell starts it first, with arguments
// that expand to themselves. What follows an `exec` runs only where there is no ulsp.
bool runs_ulsp_first(std::string_view line) {
    std::vector<std::string_view> words;
    for (const auto word : std::views::split(line, ' ')) {
        if (!word.empty()) {
            words.emplace_back(word);
        }
    }
    const auto is = [&words](std::size_t i, std::string_view word) {
        return i < words.size() && words[i] == word;
    };
    std::size_t i = 0;
    if (is(0, "command") && is(1, "-v") && is(2, kUlsp)) {
        i = 3;
        while (is(i, ">/dev/null") || is(i, "2>/dev/null") || is(i, "2>&1") ||
               is(i, "&>/dev/null")) {
            ++i;
        }
        if (!is(i++, "&&")) {
            return false;
        }
    }
    const bool exec = is(i, "exec");
    i += exec ? 1 : 0;
    if (!is(i++, kUlsp)) {
        return false;
    }
    for (; i < words.size(); ++i) {
        auto word = words[i];
        const bool last = word.ends_with(';') || word == "&&" || word == "||";
        word.remove_suffix(word.ends_with(';') ? 1 : 0);
        if (!last || word != words[i]) {
            const bool plain = std::ranges::all_of(word, [](char c) {
                return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                       std::string_view("-_=./:,").contains(c);
            });
            if (!plain) {
                return false;
            }
        }
        if (last) {
            return exec;
        }
    }
    return true;
}

// What the user calls ulsp, or what is it: an entry that only switches one off has no command.
bool is_ulsp(std::string_view name, const std::expected<ServerConfig, std::string>& server) {
    return name == kUlsp || (server && looks_like_ulsp(*server));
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

// nullopt: no config as a whole.
std::optional<ConfigFile> read_config(std::string_view text,
                                      const std::filesystem::path& source,
                                      const EnvLookup& env,
                                      const std::filesystem::path& root,
                                      std::vector<std::string>& problems) {
    auto entries = entries_of(text, format_of(source), source, root, env);
    if (!entries) {
        problems.push_back(std::move(entries.error()));
        return std::nullopt;
    }
    ConfigFile out;
    const auto names = with_editor_names(env, root);
    for (auto& entry : *entries) {
        if (entry.turned_down) {
            out.turned_down.push_back(std::move(entry.name));
            continue;
        }
        if (entry.disabled) {
            out.disabled.push_back(std::move(entry.name));
            continue;
        }
        auto server = parse_server(entry.name, entry.server, source, names);
        if (entry.off) {
            out.ulsp_off = out.ulsp_off || is_ulsp(entry.name, server);
            out.off.push_back(std::move(entry.name));
            continue;
        }
        if (!server) {
            problems.push_back(
                std::format("{}: server {}: {}", source.string(), entry.name, server.error()));
            continue;
        }
        server->local = entry.local;
        out.servers.push_back(std::move(*server));
    }
    return out;
}

// Whether two agents' entries are one server, whatever they call it: every byte that says where it
// is. Nothing looser, not `/mcp/` for `/mcp` nor `.` for no directory: the one may get the other's
// credentials, and a key sent to the wrong place costs more than a server listed twice.
bool same_server(const ServerConfig& a, const ServerConfig& b) {
    using Pair = KeyValues::value_type;
    return a.kind == b.kind && a.url == b.url && a.command == b.command && a.args == b.args &&
           a.cwd.native() == b.cwd.native() &&
           std::ranges::equal(a.env, b.env, {}, &Pair::first, &Pair::first);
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

bool starts_ulsp(const ServerConfig& c, const std::filesystem::path& ulsp) {
    // An environment of its own can put another program in its place (PATH, BASH_ENV, LD_PRELOAD).
    if (ulsp.empty() || c.kind != Kind::stdio || !c.env.empty()) {
        return false;
    }
    const std::filesystem::path command(c.command);
    if (!command.has_parent_path()) {
        constexpr std::array<std::string_view, 4> kShells{"sh", "bash", "dash", "zsh"};
        return c.command == kUlsp ||
               (std::ranges::contains(kShells, std::string_view(c.command)) && c.args.size() == 2 &&
                c.args[0] == "-c" && runs_ulsp_first(c.args[1]));
    }
    std::error_code ec;
    return command.is_absolute() &&
           (command == ulsp || std::filesystem::equivalent(command, ulsp, ec));
}

bool looks_like_ulsp(const ServerConfig& c) {
    const auto names_it = [](std::string_view arg) {
        return has_word(arg) || arg.ends_with("/ulsp") || arg.contains("developerz.ai/ulsp");
    };
    return c.kind == Kind::stdio && (std::filesystem::path(c.command).filename() == kUlsp ||
                                     std::ranges::any_of(c.args, names_it));
}

ParseResult parse(std::string_view text,
                  const std::filesystem::path& source,
                  const EnvLookup& env,
                  const std::filesystem::path& root) {
    ParseResult out;
    if (auto file =
            read_config(text, source, env, root, lols_own(source) ? out.errors : out.notes)) {
        out.servers = std::move(file->servers);
    }
    return out;
}

ParseResult load(std::span<const std::filesystem::path> files,
                 const EnvLookup& env,
                 const std::filesystem::path& root,
                 const ConfigFiles& last) {
    ParseResult out;
    std::vector<ServerConfig> found;
    std::set<std::pair<Format, std::string>> off;
    for (const auto& file : files) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec)) {
            continue;
        }
        auto& problems = lols_own(file) ? out.errors : out.notes;
        const auto format = format_of(file);
        auto text =
            read_file_upto(file, format == Format::claude_state ? kMaxClaudeState : kMaxFile);
        const auto body = text ? std::move(*text) : std::nullopt;
        std::optional<ConfigFile> content;
        if (body) {
            content = read_config(*body, file, env, root, problems);
        } else {
            problems.push_back(text
                                   ? std::format("{}: too large to be an MCP config", file.string())
                                   : std::move(text.error()));
        }
        if (!content) {
            const auto before = last.find(file);
            if (before == last.end()) {
                continue;
            }
            content = before->second;
        }
        out.files.emplace(file, *content);
        out.ulsp_off = out.ulsp_off || content->ulsp_off;
        for (auto& server : content->servers) {
            if (!off.contains({format, server.name})) {
                found.push_back(std::move(server));
            } else {
                out.ulsp_off = out.ulsp_off || looks_like_ulsp(server);
            }
        }
        for (auto& name : content->off) {
            off.emplace(format, std::move(name));
        }
        const auto drop = [&](const std::string& name, std::string_view how, bool its_own) {
            out.ulsp_off = out.ulsp_off || name == kUlsp;
            std::erase_if(found, [&](const ServerConfig& server) {
                if (server.name != name || (server.source.filename() != ".mcp.json" &&
                                            !(its_own && server.source == file))) {
                    return false;
                }
                out.ulsp_off = out.ulsp_off || looks_like_ulsp(server);
                out.notes.push_back(std::format("{}: server {}: {} in Claude Code ({})",
                                                server.source.string(),
                                                name,
                                                how,
                                                file.string()));
                return true;
            });
        };
        for (const auto& name : content->turned_down) {
            drop(name, "turned down", false);
        }
        for (const auto& name : content->disabled) {
            drop(name, "switched off", true);
        }
    }
    std::ranges::stable_partition(found, &ServerConfig::local);
    for (auto& server : found) {
        bool same = false;
        for (auto& have : out.servers) {
            // Two entries of one file are two on purpose.
            same = same || (have.source != server.source && same_server(have, server) &&
                            merge(have, server));
        }
        if (same || std::ranges::contains(out.servers, server.name, &ServerConfig::name)) {
            continue;
        }
        out.servers.push_back(std::move(server));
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
    if (c.found) { // so that one a config names from now on is that config's
        mix(acc, "found");
    }
    return std::format("{:016x}", hash_bytes(acc));
}

} // namespace lol::tools::mcp
