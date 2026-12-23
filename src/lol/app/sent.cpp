#include "lol/app/sent.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <optional>
#include <ranges>
#include <system_error>
#include <vector>

namespace lol::app {

namespace json = boost::json;

namespace {

std::string text_of(const json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr && v->is_string() ? std::string{v->get_string()} : std::string{};
}

std::optional<std::uint64_t> hash_of(const json::object& o, std::string_view key) {
    const auto text = text_of(o, key);
    std::uint64_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    return ec == std::errc{} && end == text.data() + text.size() ? std::optional{value}
                                                                 : std::nullopt;
}

constexpr std::string_view kTree = "- tree";

// The lines up to the tree, which is as long as the repo is wide.
std::vector<std::string_view> facts_of(std::string_view environment) {
    std::vector<std::string_view> lines;
    for (const auto part :
         std::views::split(environment.substr(0, environment.find("\n- tree")), '\n')) {
        const std::string_view line{part};
        if (line.starts_with("- ")) {
            lines.push_back(line);
        }
    }
    return lines;
}

std::string_view tree_of(std::string_view environment) {
    const auto at = environment.find("\n- tree");
    return at == std::string_view::npos ? std::string_view{} : environment.substr(at);
}

} // namespace

bool Sent::warm(std::string_view for_model, std::uint64_t stable_now, std::int64_t now) const {
    constexpr std::int64_t kLongest = std::chrono::nanoseconds{std::chrono::hours{1}}.count();
    return !model.empty() && model == for_model && stable == stable_now && at <= now &&
           now - at < kLongest;
}

json::object to_json(const Sent& sent) {
    // The hashes as text: a JSON number holds 53 bits for sure.
    return {{"model", sent.model},
            {"stable", std::to_string(sent.stable)},
            {"tail", sent.tail},
            {"told", sent.told},
            {"prefix", std::to_string(sent.prefix)},
            {"at", sent.at}};
}

Sent sent_from(const json::value& value) {
    const auto* o = value.if_object();
    if (o == nullptr) {
        return {};
    }
    const auto stable = hash_of(*o, "stable");
    const auto prefix = hash_of(*o, "prefix");
    const auto* at = o->if_contains("at");
    if (!stable || !prefix || at == nullptr || !at->is_int64()) {
        return {};
    }
    return Sent{.model = text_of(*o, "model"),
                .stable = *stable,
                .tail = text_of(*o, "tail"),
                .told = text_of(*o, "told"),
                .prefix = *prefix,
                .at = at->get_int64()};
}

std::string environment_news(std::string_view then, std::string_view now) {
    const auto before = facts_of(then);
    std::string out;
    for (const auto line : facts_of(now)) {
        if (!std::ranges::contains(before, line)) {
            out += std::string{line} + "\n";
        }
    }
    constexpr std::string_view kPad = "\n- scratchpad: ";
    if (then.contains(kPad) && !now.contains(kPad)) {
        out += "- scratchpad: none; the one above is gone\n";
    }
    if (tree_of(then) != tree_of(now)) {
        out += std::string{kTree} + ": files came or went; list it where that matters\n";
    }
    if (out.empty()) {
        return out;
    }
    out.pop_back();
    return "The environment in your system prompt is from before. What is different now:\n" + out;
}

} // namespace lol::app
