#pragma once

#include "lol/config/error.hpp"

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
};

struct CatalogProvider {
    std::string name;    // "mar", "personal.zai", "env.anthropic"
    std::string profile; // "" = the unnamed profile
    std::string url;     // its host narrows "from <words>"
    std::vector<CatalogModel> models;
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
//   3. fuzzy: every word of the name is a token of the id or its vendor (`opus` →
//      `claude-opus-5-5`, `glm/zai` → `z-ai/glm-5.4`), the numbers of a version in a row, then the
//      name's letters and digits as a run of the id's (`opus5`).
// "<name> from <words>" keeps the best-matching candidates: a word naming the provider (name
// segment, host label, domain) counts 2, one naming the id's prefix counts 1 ("from z.ai" →
// provider `zai`, else a router's `zai/…` ids). Ties → `default_profile`,
// then the newest (created, then version numbers in the id), then the shorter id, then catalog
// order. Pure: no I/O.
[[nodiscard]] std::expected<Resolution, Error> resolve(std::string_view name,
                                                       std::span<const CatalogProvider> catalog,
                                                       std::string_view default_profile);

// The one line shown after a resolution: `opus → mar/claude-opus-5-5`.
[[nodiscard]] std::string describe(std::string_view name, const Resolution& resolution);

} // namespace lol::config
