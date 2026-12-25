#pragma once

#include <string>
#include <string_view>

// Which of OpenRouter's hosts for a model answers (decision 031). It is asked for in three places:
// `sort` in the provider's table, a word beside a model's name ("glm, fastest"), and the end of an
// id ("z-ai/glm-5.4:nitro"), which is what a word becomes.
namespace lol::config {

// "https://API.z.ai:443/v4" → "API.z.ai", without a user and password that stand before it.
[[nodiscard]] std::string_view host_of(std::string_view url);

// openrouter.ai, or a region of it (eu.openrouter.ai).
[[nodiscard]] bool at_openrouter(std::string_view url);

// What a provider's `sort` may say: `price`, `throughput`, `latency`, `balanced`.
[[nodiscard]] bool is_sort(std::string_view word);

// The `provider.sort` of a request to the provider at `url` whose table says `sort` (empty: it says
// nothing, which is `price`). Empty for `balanced`, OpenRouter's own spread, and at any other url.
[[nodiscard]] std::string_view sort_at(std::string_view url, std::string_view sort);

// `id` as a list has it. OpenRouter takes `:floor`, `:nitro`, `:exacto` and `:online` at the end of
// any id and lists none of them; `:free` is a model of its own and stays.
[[nodiscard]] std::string listed_id(std::string_view id);

// `id` ends in an order of its own, which a provider's `sort` must not contradict.
[[nodiscard]] bool has_own_order(std::string_view id);

// "cheapest" or "fastest", whatever the case.
[[nodiscard]] bool is_host_word(std::string_view word);

// What `text`, a model as people name it, says of the hosts.
struct HostWish {
    std::string name;   // `text` without it: "glm, fastest from work" → "glm from work"
    std::string ending; // ":nitro" for "fastest", ":floor" for "cheapest", or as typed; empty: none
    std::string word;   // "fastest", when a word said it
};

[[nodiscard]] HostWish host_wish(std::string_view text);

} // namespace lol::config
