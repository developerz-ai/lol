#include "lol/tools/mcp/names.hpp"

#include "lol/tools/state.hpp"

#include <format>

namespace lol::tools::mcp {

namespace {

constexpr std::string_view kPrefix = "mcp__";
constexpr std::size_t kHashLen = 6;

bool allowed(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-';
}

// Disallowed chars → '_', runs of '_' collapsed (a segment never holds the "__" delimiter),
// capped, "x" when nothing is left. `changed` is set when the result differs from the input.
std::string clean(std::string_view raw, std::size_t cap, bool& changed) {
    std::string out;
    out.reserve(raw.size());
    for (const char c : raw) {
        const char d = allowed(c) ? c : '_';
        if (d == '_' && !out.empty() && out.back() == '_') {
            continue;
        }
        out.push_back(d);
    }
    if (out.size() > cap) {
        out.resize(cap);
    }
    if (out.empty()) {
        out = "x";
    }
    changed = changed || out != raw;
    return out;
}

std::string hash_suffix(std::string_view server, std::string_view tool) {
    std::string identity(server);
    identity.push_back('\0');
    identity.append(tool);
    return std::format("{:016x}", hash_bytes(identity)).substr(0, kHashLen);
}

} // namespace

std::string server_prefix(std::string_view server) {
    bool changed = false;
    return std::format("{}{}__", kPrefix, clean(server, kMaxServerSegment, changed));
}

std::string wire_name(std::string_view server, std::string_view tool) {
    bool changed = false;
    const auto s = clean(server, kMaxServerSegment, changed);
    auto t = clean(tool, kMaxWireName, changed);
    const auto base = kPrefix.size() + s.size() + 2;
    if (!changed && base + t.size() <= kMaxWireName) {
        return std::format("{}{}__{}", kPrefix, s, t);
    }
    const auto room = kMaxWireName - base - (2 + kHashLen);
    if (t.size() > room) {
        t.resize(room);
    }
    while (!t.empty() && t.back() == '_') {
        t.pop_back(); // "t_" + "__" would make a 3-underscore run
    }
    if (t.empty()) {
        t = "x";
    }
    return std::format("{}{}__{}__{}", kPrefix, s, t, hash_suffix(server, tool));
}

std::string NameTable::assign(std::string_view server, std::string_view tool) {
    const ToolRef ref{.server = std::string(server), .tool = std::string(tool)};
    const auto base = wire_name(server, tool);
    auto name = base;
    for (int n = 2;; ++n) {
        const auto it = by_wire_.find(name);
        if (it == by_wire_.end()) {
            by_wire_.emplace(name, ref);
            return name;
        }
        if (it->second == ref) {
            return name;
        }
        const auto suffix = std::format("_{}", n);
        name = base.substr(0, std::min(base.size(), kMaxWireName - suffix.size())) + suffix;
    }
}

std::optional<ToolRef> NameTable::lookup(std::string_view wire) const {
    const auto it = by_wire_.find(wire);
    if (it == by_wire_.end()) {
        return std::nullopt;
    }
    return it->second;
}

} // namespace lol::tools::mcp
