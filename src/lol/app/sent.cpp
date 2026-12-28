#include "lol/app/sent.hpp"

#include "lol/agent/context.hpp"
#include "lol/agent/files.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <optional>
#include <ranges>
#include <system_error>
#include <utility>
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

bool Sent::warm(std::string_view for_model, std::int64_t now) const {
    constexpr std::int64_t kLongest = std::chrono::nanoseconds{std::chrono::hours{1}}.count();
    return !model.empty() && model == for_model && at <= now && now - at < kLongest;
}

Sent Sent::uncached() const {
    Sent out;
    out.model = model;
    out.known = known;
    return out;
}

void MainKnows::took(bool drained) {
    if (drained && !queued.empty()) {
        known = std::exchange(queued, {});
    }
}

json::object to_json(const Sent& sent) {
    // The hashes as text: a JSON number holds 53 bits for sure.
    json::object out{{"model", sent.model},
                     {"stable", std::to_string(sent.stable)},
                     {"tail", sent.tail},
                     {"told", sent.told},
                     {"prefix", std::to_string(sent.prefix)},
                     {"at", sent.at}};
    if (!sent.known.empty()) {
        out["prompt"] = sent.prompt;
        out["known"] = sent.known;
    }
    return out;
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
                .at = at->get_int64(),
                .prompt = text_of(*o, "prompt"),
                .known = text_of(*o, "known")};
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

GoOn go_on(const Sent& sent, std::string_view now, bool warm, std::int64_t cached) {
    const bool same = sent.stable == agent::fnv1a(now);
    const bool told = !sent.known.empty();
    if (!told && (same || sent.prompt.empty())) {
        return {.behind = same && warm, .news = {}};
    }
    auto changes = agent::prompt_news(told ? sent.known : sent.prompt, now);
    // In tokens of input: a new prompt has what is cached behind the old one written (1.25) where
    // it would be read (0.1), so it costs 1.15 times that. The news is written once and read by
    // each request until the next summary: 11.25 times its length in a hundred of them. So it is
    // the better buy up to a tenth of what is cached; where a write is dearer (Claude's marks for
    // an hour, 2.0) even further. Of a request, 20k may be tools (before the prompt: cached either
    // way) and the prompt: below that there is no conversation worth a prompt that is out of date.
    constexpr std::int64_t kNoConversation = 20'000;
    constexpr std::int64_t kTimesNews = 10;
    const auto news = static_cast<std::int64_t>(changes.text.size() / 4);
    const bool worth = cached >= kNoConversation + kTimesNews * news;
    const bool behind = same ? warm : warm && worth && !changes.untold && !sent.prompt.empty();
    // A new prompt says it all, but what main was told before stands in the conversation behind
    // it, and would win.
    return {.behind = behind, .news = behind || told ? std::move(changes.text) : std::string{}};
}

} // namespace lol::app
