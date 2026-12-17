#include "lol/tools/mcp/config.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/state.hpp"

#include <sys/stat.h>

#include <boost/json/error.hpp>
#include <boost/json/parser.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <cstdlib>
#include <format>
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
    } else {
        return std::unexpected(std::format("unknown type \"{}\"", type));
    }
    if (!missing.empty()) {
        c.skip_reason = std::format("missing env {} (fix: export {}=…)", missing, missing);
    }
    return c;
}

} // namespace

ParseResult
parse(std::string_view json_text, const std::filesystem::path& source, const EnvLookup& env) {
    ParseResult out;
    boost::system::error_code ec;
    json::parser parser;
    const auto read = parser.write_some(json_text.data(), json_text.size(), ec);
    if (!ec && read < json_text.size()) {
        ec = json::error::extra_data;
    }
    if (ec) {
        // file:line:column, as compilers name a place: an editor opens it there.
        const auto before = json_text.substr(0, std::min(read, json_text.size()));
        const auto line = std::ranges::count(before, '\n') + 1;
        const auto column = before.size() - (before.rfind('\n') + 1) + 1; // npos + 1 is 0
        out.errors.push_back(
            std::format("{}:{}:{}: not JSON: {}", source.string(), line, column, ec.message()));
        return out;
    }
    const auto doc = parser.release();
    if (!doc.is_object()) {
        out.errors.push_back(std::format("{}: must be a JSON object", source.string()));
        return out;
    }
    const auto* servers = doc.get_object().if_contains("mcpServers");
    if (servers == nullptr) {
        return out;
    }
    if (!servers->is_object()) {
        out.errors.push_back(std::format("{}: mcpServers must be an object", source.string()));
        return out;
    }
    for (const auto& [name, v] : servers->get_object()) {
        auto c = parse_server(name, v, source, env);
        if (!c) {
            out.errors.push_back(std::format(
                "{}: server {}: {}", source.string(), std::string_view(name), c.error()));
            continue;
        }
        out.servers.push_back(std::move(*c));
    }
    return out;
}

ParseResult load(std::span<const std::filesystem::path> files, const EnvLookup& env) {
    ParseResult out;
    for (const auto& f : files) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(f, ec)) {
            continue;
        }
        auto text = read_file(f);
        if (!text) {
            out.errors.push_back(text.error());
            continue;
        }
        auto one = parse(*text, f, env);
        out.errors.insert(out.errors.end(), one.errors.begin(), one.errors.end());
        for (auto& s : one.servers) {
            const bool shadowed = std::ranges::any_of(
                out.servers, [&s](const ServerConfig& have) { return have.name == s.name; });
            if (!shadowed) {
                out.servers.push_back(std::move(s));
            }
        }
    }
    return out;
}

std::vector<std::filesystem::path> default_files(const std::filesystem::path& project_root,
                                                 const std::filesystem::path& home) {
    std::vector<std::filesystem::path> out;
    if (!project_root.empty()) {
        out.push_back(project_root / ".mcp.json");
    }
    if (!home.empty()) {
        out.push_back(home / ".lol" / "mcp.json");
        out.push_back(home / ".claude.json");
    }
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

ConfigWatch::ConfigWatch(std::vector<std::filesystem::path> files)
    : files_(std::move(files)), stamps_(files_.size()) {
}

bool ConfigWatch::changed() {
    bool any = std::exchange(first_, false);
    for (std::size_t i = 0; i < files_.size(); ++i) {
        Stamp now;
        struct stat st{};
        if (::stat(files_[i].c_str(), &st) == 0) {
            now = Stamp{.exists = true,
                        .mtime_ns = (static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1'000'000'000) +
                                    st.st_mtim.tv_nsec,
                        .size = static_cast<std::uintmax_t>(st.st_size),
                        .inode = static_cast<std::uint64_t>(st.st_ino)};
        }
        if (now != stamps_[i]) {
            stamps_[i] = now;
            any = true;
        }
    }
    return any;
}

} // namespace lol::tools::mcp
