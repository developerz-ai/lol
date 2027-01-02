#pragma once

#include "lol/config/env.hpp"
#include "lol/config/error.hpp"

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {

// One `[name]` or `[profile.name]` table of ~/.lol/config.toml (02 § Config).
struct Provider {
    std::string name;    // as written: "mar", "personal.zai"; unique, used in refs (`mar/<model>`)
    std::string profile; // the part before the dot; "" = the unnamed profile
    std::string url;
    std::string key; // the key spec: a literal, "$ENV_VAR" or "!command"; resolve with KeyResolver
    // At openrouter.ai: which of a model's hosts it is asked to prefer, as sort_at() reads it.
    std::string sort{};
    // It stands between the marks of lol on the web, whose relay writes it anew with every change
    // on its page: save() leaves it alone.
    bool from_web = false;

    friend bool operator==(const Provider&, const Provider&) = default;
};

// Optional `[search]`: a SearXNG url or a Brave key spec, one of the two (15 § 3a).
struct Search {
    std::string url;
    std::string brave;

    friend bool operator==(const Search&, const Search&) = default;
};

// One row of the optional `[fallback]` table: a full model ref and the refs that stand in for it,
// in order, when its provider is down or refuses it (decision 016).
struct Fallback {
    std::string ref;               // "zai/glm-5.1"
    std::vector<std::string> then; // ["openrouter/z-ai/glm-5.1"]

    friend bool operator==(const Fallback&, const Fallback&) = default;
};

struct Config {
    std::vector<Provider> providers; // file order
    std::optional<Search> search;
    std::vector<Fallback> fallbacks; // file order
};

// Profile name reserved for providers implied by the environment (env_profile.hpp).
inline constexpr std::string_view kEnvProfile = "env";

// Parses config text. `source` names the file in errors: `<source>:4:1: unknown key "dialect" —
// only url and key are read`. Anything but providers, [fallback] and [search] is an error, and so
// is a `sort` where there are no hosts to choose from.
[[nodiscard]] std::expected<Config, Error> parse(std::string_view text, std::string_view source);

// Loads a config file. A missing file is an empty config (no file at all is a valid setup).
[[nodiscard]] std::expected<Config, Error> load(const std::filesystem::path& file);

// Writes the config atomically (temp file + rename), mode 0600, creating the parent dir 0700.
// A `file` that is a symlink (a dotfiles repo) stays one: the file it names is written, and the old
// one kept beside it as <name>.bak (0600). Only what differs from the file is changed in it: its
// comments and the lines of lol on the web stay. New providers come last; for another order, or a
// table written in a way that cannot be changed in place, it is written anew, with those lines and
// the comments that have a line of their own. Refused before the file is touched: a config that
// would not load back as written (a provider named like a profile), and one that changes or drops
// a provider that is from_web (see web_owns).
[[nodiscard]] std::expected<void, Error> save(const std::filesystem::path& file,
                                              const Config& config);

// Why a provider of lol on the web is not changed here, and what helps.
[[nodiscard]] Error web_owns(const Provider& provider);

// ~/.lol (from $HOME), and ~/.lol/config.toml.
[[nodiscard]] std::expected<std::filesystem::path, Error> lol_home(const EnvLookup& env);

[[nodiscard]] std::expected<std::filesystem::path, Error> default_path(const EnvLookup& env);

} // namespace lol::config
