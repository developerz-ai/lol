#include "lol/tools/mcp/ids.hpp"

#include "lol/tools/near.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <vector>

namespace lol::tools::mcp {

namespace {

// lol's own tools: called directly, never through the mcp tool.
constexpr std::array<std::string_view, 16> kLolTools{"bash",
                                                     "read",
                                                     "edit",
                                                     "write",
                                                     "grep",
                                                     "glob",
                                                     "todo",
                                                     "web",
                                                     "skill",
                                                     "done_when",
                                                     "pr",
                                                     "pr_write",
                                                     "task",
                                                     "send",
                                                     "ask",
                                                     "mcp"};

char lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string lowered(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), lower);
    return out;
}

std::vector<std::string> tokens(std::string_view s) {
    std::vector<std::string> out;
    std::string cur;
    for (const char c : s) {
        const char l = lower(c);
        if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) {
            cur.push_back(l);
        } else if (!cur.empty()) {
            out.push_back(std::move(cur));
            cur.clear();
        }
    }
    if (!cur.empty()) {
        out.push_back(std::move(cur));
    }
    return out;
}

std::string ids_of(std::span<const ServerRef> servers) {
    std::string out;
    for (const auto& s : servers) {
        out += out.empty() ? "" : ", ";
        out += s.id;
    }
    return out.empty() ? std::string("none configured") : out;
}

// Prose standing in for a name: `<tool_name>`, `?`, `...`, empty. Tool names never hold spaces;
// a server's config label may, so spaces count only for tools.
bool placeholder(std::string_view name, bool spaces) {
    return name.empty() || name.find_first_of("<>?{}") != std::string_view::npos ||
           (spaces && name.find_first_of(" \t\n") != std::string_view::npos) || name == "..." ||
           name == "tool_name" || name == "server_id";
}

} // namespace

std::string slug(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (const char c : name) {
        const char l = lower(c);
        out.push_back((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || l == '_' ? l : '_');
    }
    return out.empty() ? std::string("server") : out;
}

std::expected<std::string, std::string> resolve_server(std::string_view input,
                                                       std::span<const ServerRef> servers) {
    for (const auto& s : servers) { // first: a real id may look like a placeholder (`server_id`)
        if (s.id == input) {
            return s.id;
        }
    }
    if (auto bad = check_server_name(input); !bad) {
        return std::unexpected(bad.error());
    }
    for (const auto& s : servers) {
        if (s.label == input) {
            return s.id;
        }
    }
    const auto as_label = lowered(input);
    for (const auto& s : servers) {
        if (lowered(s.label) == as_label) {
            return s.id;
        }
    }
    const auto as_slug = slug(input);
    for (const auto& s : servers) {
        if (s.id == as_slug) {
            return s.id;
        }
    }
    const auto want = tokens(input);
    std::vector<std::string> hits;
    if (!want.empty()) {
        for (const auto& s : servers) {
            const auto have = tokens(s.id + " " + s.label);
            if (std::ranges::all_of(want, [&have](const std::string& t) {
                    return std::ranges::contains(have, t);
                })) {
                hits.push_back(s.id);
            }
        }
    }
    if (hits.size() == 1) {
        return hits.front();
    }
    if (hits.size() > 1) {
        std::string names;
        for (const auto& h : hits) {
            names += names.empty() ? "" : ", ";
            names += h;
        }
        return std::unexpected(std::format(
            "server `{}` is ambiguous: it matches {}; pass one of those ids", input, names));
    }
    return std::unexpected(std::format(
        "no MCP server `{}`; servers: {} (`mcp {{}}` lists them)", input, ids_of(servers)));
}

std::expected<void, std::string> check_tool_name(std::string_view tool) {
    if (placeholder(tool, true)) {
        return std::unexpected(
            std::format("`{}` is not a tool name: copy a name from `mcp {{}}`", tool));
    }
    if (std::ranges::contains(kLolTools, tool)) {
        return std::unexpected(std::format("`{0}` is a lol tool: call it directly", tool));
    }
    return {};
}

std::string split_hint(std::string_view tool) {
    if (tool.find("__") != std::string_view::npos || tool.find('.') != std::string_view::npos) {
        return std::format("; if `{}` names a server and a tool, put the server in `server` and "
                           "the tool in `tool`",
                           tool);
    }
    return {};
}

std::expected<void, std::string> check_server_name(std::string_view server) {
    if (placeholder(server, false)) {
        return std::unexpected(
            std::format("`{}` is not a server id: copy one from `mcp {{}}`", server));
    }
    return {};
}

} // namespace lol::tools::mcp

namespace lol::tools::mcp {

std::vector<std::string> near_names(std::string_view want,
                                    std::span<const std::string_view> names) {
    constexpr std::size_t kMost = 3;
    const std::vector<std::string> owned(names.begin(), names.end());
    return nearest(want, owned, kMost); // the one near-miss rule every tool error uses
}

} // namespace lol::tools::mcp
