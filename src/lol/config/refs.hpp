#pragma once

#include "lol/config/error.hpp"
#include "lol/config/host_order.hpp"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {

// A snapshot of one provider's live model list (`GET /v1/models`, cached in lol.db).
struct CatalogModel {
    std::string id;
    std::int64_t created = 0; // unix seconds when the provider reports it; 0 = unknown
    // What people call the account behind a gateway that serves it: `openai-oauth`, `ChatGPT`.
    std::vector<std::string> sold_as{};
    std::string
        billing{}; // `subscription`, `metered`, `free`, a gateway's own word; empty: not said
};

struct CatalogProvider {
    std::string name;    // "mar", "personal.zai", "env.anthropic"
    std::string profile; // "" = the unnamed profile
    std::string url;     // its host narrows "from <words>"
    std::vector<CatalogModel> models;
    std::string sort{}; // Provider::sort
};

struct Resolution {
    std::string provider;
    std::string model;

    [[nodiscard]] std::string ref() const { return provider + "/" + model; }

    friend bool operator==(const Resolution&, const Resolution&) = default;
};

// Resolves a model name the way 02 § Naming describes, in order:
//   1. a full ref `<provider>/<id>` is exact (an unknown id on a known provider is an error), and
//      so is `<profile>/<provider>/<id>` (`personal/zai/glm-5.1`, `default/mar/…`) when the first
//      part names no provider;
//   2. an exact id, then a path suffix (`kimi-k3` → `moonshotai/kimi-k3`), then either in another
//      spelling (`zai/glm-4.6` → `z-ai/glm-4.6`);
//   3. fuzzy: every word of the name is a token of the id, its vendor, or whose account or
//      provider it is (`opus` → `claude-opus-5-5`, `glm/zai` → `z-ai/glm-5.4`, `chatgpt`, `home
//      opus`), the numbers of a version in a row, then the name's letters and digits as a run of
//      the id's (`opus5`).
// `default_profile` answers first, however loose its match: a model of another profile is taken
// when the words name that (`gpt from work`, `work/gpt`), or when only it has one.
// "<name> from <words>" (also `on`, `via`) keeps the best-matching candidates: a word naming the
// provider (name segment, host label, domain) or the account behind it counts 2, one naming the
// id's prefix counts 1 ("from z.ai" → provider `zai`, else a router's `zai/…` ids). One that is a
// profile (`default` the unnamed one), or a provider's whole name, is no preference: nothing from
// elsewhere answers. A model billed by the token gives way to one of a subscription, unless the
// words name its account. Ties → `in_use`, a full ref ("my claude" is the one that was picked),
// then `default_profile`, then the newest (created, then version numbers in the id), then the
// shorter id, then catalog order. Pure: no I/O.
// "glm, fastest" and "glm-5.4:nitro" are the model that the rest of the name means, with
// OpenRouter's ending for that (host_order.hpp). A model that OpenRouter does not serve is then an
// error: the word alone must not move a request from a plan that is paid for to one billed by the
// token.
[[nodiscard]] std::expected<Resolution, Error> resolve(std::string_view name,
                                                       std::span<const CatalogProvider> catalog,
                                                       std::string_view default_profile,
                                                       std::string_view in_use = {});

// Of `ref`, a model that OpenRouter does not serve, somebody said which host is to answer.
[[nodiscard]] Error only_openrouter(const HostWish& wish, std::string_view ref);

// For a name that matches nothing: the models that share a word with it, the nearest first, of the
// profile or provider its words name, else of `default_profile`.
[[nodiscard]] std::vector<Resolution> near(std::string_view name,
                                           std::span<const CatalogProvider> catalog,
                                           std::string_view default_profile,
                                           std::size_t most = 5);

// Whether a file's `model: <name>`, which no user typed, may run on `found`: it is of
// `default_profile`, or the name says where it is.
[[nodiscard]] bool may_run_on(const Resolution& found,
                              std::string_view name,
                              std::span<const CatalogProvider> catalog,
                              std::string_view default_profile);

// The one line shown after a resolution: `opus → mar/claude-opus-5-5`.
[[nodiscard]] std::string describe(std::string_view name, const Resolution& resolution);

} // namespace lol::config
