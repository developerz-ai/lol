#pragma once

#include "lol/app/error.hpp"
#include "lol/app/provider_fix.hpp"
#include "lol/config/config.hpp"

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// `lol init` (01-cli.md § Install and first run): the one interactive moment. Add, replace or
// remove providers (url + key), each key checked live against /v1/models before it is saved,
// then pick the default model. Writes ~/.lol/config.toml 0600.

struct Preset {
    std::string_view name; // default provider name
    std::string_view label;
    std::string_view url;      // empty: asked ("other")
    std::string_view key_hint; // the env var people usually have, offered as `$VAR`
};

[[nodiscard]] std::span<const Preset> presets();

// The terminal, injected so the flow is testable without one.
struct InitIo {
    // One line of input after `prompt`; nullopt at end of input (Ctrl-D): init stops, unsaved.
    std::function<std::optional<std::string>(std::string_view prompt)> ask;
    // Same, with echo off (keys).
    std::function<std::optional<std::string>(std::string_view prompt)> ask_secret;
    std::function<void(std::string_view line)> say;
};

// The live check: the provider's model ids (resolving its key spec), or why not.
using ListModels =
    std::function<std::expected<std::vector<std::string>, NoList>(const config::Provider&)>;

// Persists the default model ref (`provider/model`) where /model keeps it (lol.db); empty
// forgets it.
using SaveDefault = std::function<std::expected<void, std::string>(std::string_view ref)>;

// The model offered as the default: the newest of the strongest coding family listed, never a small
// or special-purpose one (mini, embedding, audio, `:free`) while there is another; else the first.
[[nodiscard]] std::string suggest_default(std::span<const std::string> models);

// Runs the flow against `config_file`. On success the config is saved and the default stored.
// `current_default` is forgotten when the flow removed its provider and no new one was picked.
// `from_env`: the providers whose key is already in the environment. With one that answers and no
// config yet there is nothing left to type but Enter, and no config is written.
[[nodiscard]] std::expected<void, Error> run_init(const std::filesystem::path& config_file,
                                                  const InitIo& io,
                                                  const ListModels& list_models,
                                                  const SaveDefault& save_default,
                                                  std::string_view current_default = {},
                                                  std::span<const config::Provider> from_env = {});

// The real terminal: prompts on stderr, input from stdin, echo off for secrets.
[[nodiscard]] InitIo terminal_io();

} // namespace lol::app
