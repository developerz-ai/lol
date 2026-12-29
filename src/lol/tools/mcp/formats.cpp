#include "lol/tools/mcp/formats.hpp"

#include "lol/os/places.hpp"

#include <boost/json/array.hpp>
#include <boost/json/error.hpp>
#include <boost/json/parse_options.hpp>
#include <boost/json/parser.hpp>
#include <toml++/toml.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <span>
#include <utility>

namespace lol::tools::mcp {

namespace json = boost::json;

namespace {

constexpr std::array kProject{
    Place{".mcp.json", Format::mcp_servers},
    Place{".claude/settings.local.json", Format::claude_settings},
    Place{".claude/settings.json", Format::claude_settings},
    Place{".codex/config.toml", Format::codex},
    Place{"opencode.json", Format::opencode},
    Place{"opencode.jsonc", Format::opencode},
    Place{".cursor/mcp.json", Format::cursor},
    Place{".gemini/settings.json", Format::gemini},
    Place{".vscode/mcp.json", Format::vscode},
};

constexpr std::array kHome{
    Place{".lol/mcp.json", Format::mcp_servers},
    Place{".claude.json", Format::claude_state},
    Place{".claude/settings.json", Format::claude_settings},
    Place{".codex/config.toml", Format::codex},
    Place{".config/opencode/opencode.json", Format::opencode},
    Place{".config/opencode/opencode.jsonc", Format::opencode},
    Place{".cursor/mcp.json", Format::cursor},
    Place{".gemini/settings.json", Format::gemini},
    Place{os::kVsCodeMcp, Format::vscode},
};

// Every string below `v` through `f`.
template <typename F>
void each_string(json::value& v, const F& f) {
    if (v.is_string()) {
        v = f(std::string_view(v.get_string()));
    } else if (v.is_array()) {
        for (auto& item : v.get_array()) {
            each_string(item, f);
        }
    } else if (v.is_object()) {
        for (auto& [key, item] : v.get_object()) {
            each_string(item, f);
        }
    }
}

// `$NAME` → `${NAME}` (Gemini takes both).
std::string braced(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (std::size_t i = 0; i < text.size(); ++i) {
        out.push_back(text[i]);
        if (text[i] != '$') {
            continue;
        }
        auto end = i + 1;
        while (end < text.size() && (word(text[end]) || text[end] == '_')) {
            ++end;
        }
        if (end > i + 1) {
            out += std::format("{{{}}}", text.substr(i + 1, end - i - 1));
            i = end - 1;
        }
    }
    return out;
}

// opencode's `{env:X}` and `{file:p}` → `${env:X}`, `${file:p}`.
std::string dollared(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto rest = text.substr(i);
        if (rest.starts_with("{env:") || rest.starts_with("{file:")) {
            out.push_back('$');
        }
        out.push_back(text[i]);
    }
    return out;
}

void rename(json::object& o, std::string_view from, std::string_view to) {
    if (auto it = o.find(from); it != o.end()) {
        auto value = std::move(it->value());
        o.erase(it);
        o[to] = std::move(value);
    }
}

// The entry in `.mcp.json`'s words.
json::value translated(json::value server, Format format) {
    if (!server.is_object()) {
        return server;
    }
    auto& o = server.get_object();
    if (format == Format::gemini) {
        rename(o, "httpUrl", "url");
        each_string(server, braced);
    } else if (format == Format::opencode) {
        each_string(server, dollared);
        const auto* type = o.if_contains("type");
        const bool remote = type != nullptr && type->is_string() && type->get_string() == "remote";
        o["type"] = remote ? "http" : "stdio";
        rename(o, "environment", "env");
        if (auto* command = o.if_contains("command"); command != nullptr && command->is_array()) {
            auto words = std::move(command->get_array());
            o.erase("command");
            if (!words.empty()) {
                auto program = std::move(words.front());
                words.erase(words.begin());
                o["command"] = std::move(program);
                o["args"] = std::move(words);
            }
        }
    }
    return server;
}

std::vector<std::string> names_in(const json::object& from, std::string_view key) {
    std::vector<std::string> out;
    const auto* names = from.if_contains(key);
    if (const auto* list = names != nullptr ? names->if_array() : nullptr) {
        for (const auto& name : *list) {
            if (const auto* text = name.if_string()) {
                out.emplace_back(*text);
            }
        }
    }
    return out;
}

// The servers of the project's .mcp.json the user said no to when Claude Code asked about them.
void add_turned_down(const json::object& from, std::vector<Entry>& out) {
    for (auto& name : names_in(from, "disabledMcpjsonServers")) {
        out.push_back(Entry{.name = std::move(name), .server = {}, .turned_down = true});
    }
}

bool switched_off(const json::value& server) {
    const auto* o = server.if_object();
    if (o == nullptr) {
        return false;
    }
    const auto is = [o](std::string_view key, bool value) {
        const auto* v = o->if_contains(key);
        return v != nullptr && v->is_bool() && v->get_bool() == value;
    };
    return is("enabled", false) || is("disabled", true);
}

std::expected<json::object, std::string>
parse_object(std::string_view text, const std::filesystem::path& source, bool comments) {
    json::parse_options options;
    options.allow_comments = comments;
    options.allow_trailing_commas = comments;
    boost::system::error_code ec;
    json::parser parser({}, options);
    const auto read = parser.write_some(text.data(), text.size(), ec);
    if (!ec && read < text.size()) {
        ec = json::error::extra_data;
    }
    if (ec) {
        // file:line:column, as compilers name a place: an editor opens it there.
        const auto before = text.substr(0, std::min(read, text.size()));
        const auto line = std::ranges::count(before, '\n') + 1;
        const auto column = before.size() - (before.rfind('\n') + 1) + 1; // npos + 1 is 0
        return std::unexpected(
            std::format("{}:{}:{}: not JSON: {}", source.string(), line, column, ec.message()));
    }
    auto doc = parser.release();
    if (!doc.is_object()) {
        return std::unexpected(std::format("{}: must be a JSON object", source.string()));
    }
    return std::move(doc.get_object());
}

json::object strings_of(const toml::table* table) {
    json::object out;
    if (table != nullptr) {
        for (const auto& [key, node] : *table) {
            if (const auto text = node.value<std::string>()) {
                out[key.str()] = std::string_view(*text);
            }
        }
    }
    return out;
}

// Codex passes secrets by the name of a variable: `env_vars`, `bearer_token_env_var`,
// `env_http_headers`. An unset one of `env_vars` is left out, as Codex does; an unset credential
// marks the server down with its name (expand() in config.cpp).
json::object codex_server(const toml::table& t, const config::EnvLookup& env) {
    json::object o;
    for (const auto* key : {"command", "url", "cwd"}) {
        if (const auto text = t[key].value<std::string>()) {
            o[key] = std::string_view(*text);
        }
    }
    json::array args;
    if (const auto* list = t["args"].as_array()) {
        for (const auto& arg : *list) {
            if (const auto text = arg.value<std::string>()) {
                args.emplace_back(std::string_view(*text));
            }
        }
    }
    if (!args.empty()) {
        o["args"] = std::move(args);
    }
    auto vars = strings_of(t["env"].as_table());
    if (const auto* names = t["env_vars"].as_array()) {
        for (const auto& name : *names) {
            if (const auto text = name.value<std::string>()) {
                if (env(*text) && !vars.contains(*text)) {
                    vars[*text] = std::format("${{{}}}", *text); // expand() puts the value in, once
                }
            }
        }
    }
    auto headers = strings_of(t["http_headers"].as_table());
    if (const auto token = t["bearer_token_env_var"].value<std::string>()) {
        headers["Authorization"] = std::format("Bearer ${{{}}}", *token);
    }
    for (const auto& [name, var] : strings_of(t["env_http_headers"].as_table())) {
        headers[name] = std::format("${{{}}}", std::string_view(var.get_string()));
    }
    if (!vars.empty()) {
        o["env"] = std::move(vars);
    }
    if (!headers.empty()) {
        o["headers"] = std::move(headers);
    }
    if (const auto on = t["enabled"].value<bool>()) {
        o["enabled"] = *on;
    }
    return o;
}

std::expected<std::vector<Entry>, std::string> codex_entries(std::string_view text,
                                                             const std::filesystem::path& source,
                                                             const config::EnvLookup& env) {
    const auto broken = [&source](const toml::parse_error& e) {
        return std::unexpected(std::format("{}:{}:{}: not TOML: {}",
                                           source.string(),
                                           e.source().begin.line,
                                           e.source().begin.column,
                                           e.description()));
    };
#if TOML_EXCEPTIONS
    toml::table doc;
    try {
        doc = toml::parse(text);
    } catch (const toml::parse_error& e) {
        return broken(e);
    }
#else
    auto parsed = toml::parse(text);
    if (!parsed) {
        return broken(parsed.error());
    }
    const auto doc = std::move(parsed).table();
#endif
    std::vector<Entry> out;
    if (const auto* servers = doc["mcp_servers"].as_table()) {
        for (const auto& [name, node] : *servers) {
            if (const auto* table = node.as_table()) {
                out.push_back(
                    Entry{.name = std::string(name.str()), .server = codex_server(*table, env)});
            }
        }
    }
    return out;
}

} // namespace

std::vector<Place> project_places() {
    return {kProject.begin(), kProject.end()};
}

std::vector<Place> home_places() {
    return {kHome.begin(), kHome.end()};
}

Format format_of(const std::filesystem::path& file) {
    const auto path = file.generic_string();
    const auto holds = [&path](const Place& place) {
        return path.ends_with(place.path) && (path.size() == place.path.size() ||
                                              path[path.size() - place.path.size() - 1] == '/');
    };
    // Home first: `.config/opencode/opencode.json` also ends like the project's.
    for (const auto places : {std::span<const Place>(kHome), std::span<const Place>(kProject)}) {
        if (const auto it = std::ranges::find_if(places, holds); it != places.end()) {
            return it->format;
        }
    }
    return Format::mcp_servers;
}

std::expected<std::vector<Entry>, std::string> entries_of(std::string_view text,
                                                          Format format,
                                                          const std::filesystem::path& source,
                                                          const std::filesystem::path& root,
                                                          const config::EnvLookup& env) {
    std::vector<Entry> out;
    if (format == Format::codex) {
        auto codex = codex_entries(text, source, env);
        if (!codex) {
            return codex;
        }
        out = std::move(*codex);
    } else {
        const bool strict = format == Format::mcp_servers || format == Format::claude_state;
        auto doc = parse_object(text, source, !strict);
        if (!doc) {
            return std::unexpected(std::move(doc.error()));
        }
        if (format == Format::claude_settings) {
            add_turned_down(*doc, out);
            return out;
        }
        const std::string_view key = format == Format::opencode ? "mcp"
                                     : format == Format::vscode ? "servers"
                                                                : "mcpServers";
        const auto take = [&](json::object& from, bool local) -> std::expected<void, std::string> {
            auto* servers = from.if_contains(key);
            if (servers == nullptr) {
                return {};
            }
            if (!servers->is_object()) {
                return std::unexpected(
                    std::format("{}: {} must be an object", source.string(), key));
            }
            for (auto& [name, server] : servers->get_object()) {
                out.push_back(Entry{.name = std::string(name),
                                    .server = translated(std::move(server), format),
                                    .local = local});
            }
            return {};
        };
        if (format == Format::claude_state && !root.empty()) {
            auto* projects = doc->if_contains("projects");
            auto* all = projects != nullptr ? projects->if_object() : nullptr;
            auto* here = all != nullptr ? all->if_contains(root.string()) : nullptr;
            if (here != nullptr && here->is_object()) {
                if (auto ok = take(here->get_object(), true); !ok) {
                    return std::unexpected(std::move(ok.error()));
                }
                add_turned_down(here->get_object(), out);
                for (auto& name : names_in(here->get_object(), "disabledMcpServers")) {
                    out.push_back(Entry{.name = std::move(name), .server = {}, .disabled = true});
                }
            }
        }
        if (auto ok = take(*doc, false); !ok) {
            return std::unexpected(std::move(ok.error()));
        }
    }
    for (auto& entry : out) {
        entry.off = switched_off(entry.server);
    }
    return out;
}

} // namespace lol::tools::mcp
